#include "CliInteractive.h"

#include <Parity/Cli/Help.h>
#include <Parity/Core/Log.h>

#include "../application/ApplicationSetup.h"
#include "../application/ManagedActions.h"
#include "CliHelp.h"
#include "CliInput.h"
#include "CliInteractiveIo.h"
#include "CliInvocation.h"
#include "CliLines.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <utility>

namespace Parity::Cli::Detail
{
    namespace
    {
        using Work = Result<ApplicationWork>;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        template <typename T> class Queue
        {
        public:
            [[nodiscard]] bool Full() const noexcept
            {
                return size_ == items_.size();
            }
            [[nodiscard]] bool Empty() const noexcept
            {
                return size_ == 0;
            }

            void Push(T value) noexcept
            {
                items_[(first_ + size_) % items_.size()] = std::move(value);
                ++size_;
            }

            T Pop() noexcept
            {
                T value = std::move(items_[first_]);
                first_ = (first_ + 1) % items_.size();
                --size_;
                return value;
            }

        private:
            std::array<T, 8> items_{};
            std::size_t first_ = 0;
            std::size_t size_ = 0;
        };

        struct Line
        {
            std::string text;
            bool oversized = false;
        };

        struct Frame
        {
            std::string text;
            bool diagnostic = false;
            bool publicationFailure = false;
        };

        class Session final : public Parity::Detail::ManagedFrontend
        {
        public:
            Session(const EntryOptions& options, std::stop_token stop)
                : options_(options), stop_(std::move(stop))
            {
            }

            ~Session() override
            {
                Stop();
            }

            bool Open() noexcept
            {
                return io_.Open();
            }

            Result<void> Start(AppContext& app, ApplicationModule& module)
            {
                using Out = Result<void>;
                auto issued = Parity::Detail::ManagedActions::Visit(
                    module,
                    [&](ActionRuntime& runtime, CommandDispatcher&)
                    {
                        auto result = runtime.Registry().Authority()->Issue(options_.principalId,
                                                                            options_.grants);
                        if (!result)
                        {
                            return Out::Failure(result.GetError());
                        }
                        principal_.emplace(std::move(result).TakeValue());
                        return Out::Success();
                    });
                if (!issued)
                {
                    return issued;
                }
                auto attached = Parity::Detail::ManagedActions::Attach(module, *this);
                if (!attached)
                {
                    return attached;
                }
                app_ = &app;
                if (io_.HasPrompt())
                {
                    Put({});
                }
                reader_ = std::jthread(
                    [this](std::stop_token stop)
                    {
                        Read(stop);
                    });
                writer_ = std::jthread(
                    [this](std::stop_token stop)
                    {
                        Write(stop);
                    });
                return Out::Success();
            }

            Work Tick(ManagedAppContext& context) override
            {
                std::optional<Line> line;
                {
                    const std::lock_guard lock(mutex_);
                    const auto deadline = OutputDeadline();
                    if (deadline && context.App().Now() >= *deadline)
                    {
                        failure_.emplace(ExitStatus::PublicationFailed);
                    }
                    if (failure_)
                    {
                        return Work::Success(ApplicationWork::Stop);
                    }
                    if (!command_ && !reliableUntil_)
                    {
                        if (!inbox_.Empty())
                        {
                            line.emplace(inbox_.Pop());
                        }
                        else if (eof_)
                        {
                            return Work::Success(ApplicationWork::Stop);
                        }
                    }
                }
                if (line)
                {
                    changed_.notify_all();
                    if (Process(std::move(*line), context))
                    {
                        return Work::Success(ApplicationWork::Stop);
                    }
                }
                const auto timer = RefreshTimer(context.App());
                if (!timer)
                {
                    return Work::Failure(timer.GetError());
                }
                const std::lock_guard lock(mutex_);
                const bool ready = !command_ && !reliableUntil_ && (!inbox_.Empty() || eof_);
                return Work::Success(ready || failure_ ? ApplicationWork::WorkRemaining
                                                       : ApplicationWork::Idle);
            }

            void Stop() noexcept override
            {
                {
                    const std::lock_guard lock(mutex_);
                    if (std::exchange(closing_, true))
                    {
                        return;
                    }
                }
                if (command_)
                {
                    (void)command_->RequestCancellation();
                    command_.reset();
                }
                reader_.request_stop();
                writer_.request_stop();
                changed_.notify_all();
                io_.Join(reader_, writer_);
            }

            [[nodiscard]] ExitStatus Status() const noexcept
            {
                // Called after the managed session has joined both workers.
                if (fatalPublication_)
                {
                    return ExitStatus::PublicationFailed;
                }
                return failure_.value_or(stop_.stop_requested() ? ExitStatus::Cancelled
                                                                : ExitStatus::Success);
            }

            void Log(std::string_view message) noexcept
            {
                // The Core binding falls back to synchronous logging if this callback throws.
                try
                {
                    OutputText bounded(1024);
                    const bool valid =
                        bounded.Append("Log ") && bounded.Quote(message) && bounded.Append("\n");
                    {
                        const std::lock_guard lock(mutex_);
                        if (closing_)
                        {
                            return;
                        }
                        if (!valid || logs_.Full())
                        {
                            DropLog();
                        }
                        else
                        {
                            logs_.Push(std::move(bounded).Take());
                        }
                    }
                    changed_.notify_all();
                }
                catch (...)
                {
                    {
                        const std::lock_guard lock(mutex_);
                        DropLog();
                    }
                    changed_.notify_all();
                }
            }

        private:
            void DropLog() noexcept
            {
                if (dropped_ != (std::numeric_limits<std::uint64_t>::max)())
                {
                    ++dropped_;
                }
            }

            void Wake() noexcept
            {
                (void)app_->Wake();
            }

            void Fail(ExitStatus failure) noexcept
            {
                {
                    const std::lock_guard lock(mutex_);
                    if (closing_ || stop_.stop_requested())
                    {
                        return;
                    }
                    if (!failure_)
                    {
                        failure_.emplace(failure);
                    }
                }
                Wake();
            }

            bool Enqueue(Line line, std::stop_token stop)
            {
                {
                    std::unique_lock lock(mutex_);
                    if (!changed_.wait(lock, stop,
                                       [&]
                                       {
                                           return !inbox_.Full();
                                       }) ||
                        stop.stop_requested())
                    {
                        return false;
                    }
                    inbox_.Push(std::move(line));
                }
                Wake();
                return true;
            }

            void Eof() noexcept
            {
                {
                    const std::lock_guard lock(mutex_);
                    eof_ = true;
                }
                Wake();
            }

            void Read(std::stop_token stop) noexcept
            {
                try
                {
                    constexpr auto maxLine = ApplicationArgumentLimits::TotalBytes;
                    std::array<char, InteractiveIo::ReadSize> bytes;
                    Line line;
                    while (!stop.stop_requested())
                    {
                        std::size_t count = 0;
                        if (!io_.Read(bytes, count, stop))
                        {
                            if (!stop.stop_requested())
                            {
                                Fail(ExitStatus::Failed);
                            }
                            return;
                        }
                        if (count == 0)
                        {
                            line.oversized = line.oversized || line.text.size() > maxLine;
                            if ((line.oversized || !line.text.empty()) &&
                                !Enqueue(std::move(line), stop))
                            {
                                return;
                            }
                            Eof();
                            return;
                        }
                        for (const auto byte : std::span(bytes).first(count))
                        {
                            if (byte == '\n')
                            {
                                if (!line.oversized && !line.text.empty() &&
                                    line.text.back() == '\r')
                                {
                                    line.text.pop_back();
                                }
                                if (!line.oversized && io_.ConsoleEof(line.text))
                                {
                                    Eof();
                                    return;
                                }
                                line.oversized = line.oversized || line.text.size() > maxLine;
                                if (!Enqueue(std::move(line), stop))
                                {
                                    return;
                                }
                                line = {};
                            }
                            else if (!line.oversized)
                            {
                                if (line.text.size() == maxLine + 1)
                                {
                                    line.oversized = true;
                                }
                                else
                                {
                                    line.text.push_back(byte);
                                }
                            }
                        }
                    }
                }
                catch (...)
                {
                    Fail(ExitStatus::Failed);
                }
            }

            void Put(Frame frame)
            {
                {
                    const std::lock_guard lock(mutex_);
                    outgoing_.emplace(std::move(frame));
                    reliableUntil_.emplace(Clock::now() + 5s);
                }
                changed_.notify_all();
            }

            void Write(std::stop_token stop) noexcept
            {
                try
                {
                    while (!stop.stop_requested())
                    {
                        Frame frame;
                        bool reliable;
                        std::uint64_t dropped = 0;
                        {
                            std::unique_lock lock(mutex_);
                            if (!changed_.wait(lock, stop,
                                               [&]
                                               {
                                                   return outgoing_ || !logs_.Empty() ||
                                                          dropped_ != 0;
                                               }) ||
                                stop.stop_requested())
                            {
                                return;
                            }
                            reliable = outgoing_.has_value();
                            if (reliable)
                            {
                                frame = std::move(*outgoing_);
                                outgoing_.reset();
                                writingUntil_ = reliableUntil_;
                            }
                            else
                            {
                                frame.diagnostic = true;
                                if (logs_.Empty())
                                {
                                    dropped = std::exchange(dropped_, 0);
                                }
                                else
                                {
                                    frame.text = logs_.Pop();
                                }
                                writingUntil_.emplace(Clock::now() + 5s);
                            }
                        }
                        Wake();
                        if (dropped != 0)
                        {
                            frame.text =
                                "Log messages dropped (" + std::to_string(dropped) + ").\n";
                        }
                        const bool written = io_.Write(frame.text, frame.diagnostic, stop) &&
                                             (!reliable || frame.publicationFailure ||
                                              !io_.HasPrompt() || io_.Write("> ", false, stop));
                        bool expired;
                        {
                            const std::lock_guard lock(mutex_);
                            expired = Clock::now() >= *writingUntil_;
                            writingUntil_.reset();
                            if (reliable)
                            {
                                reliableUntil_.reset();
                            }
                            if ((!written || expired || frame.publicationFailure) && !closing_ &&
                                !stop_.stop_requested())
                            {
                                failure_.emplace(ExitStatus::PublicationFailed);
                            }
                        }
                        Wake();
                        if (!written || expired || frame.publicationFailure)
                        {
                            return;
                        }
                    }
                }
                catch (...)
                {
                    Fail(ExitStatus::PublicationFailed);
                }
            }

            std::optional<SchedulingTime> OutputDeadline() const noexcept
            {
                if (writingUntil_ && reliableUntil_)
                {
                    return std::min(*writingUntil_, *reliableUntil_);
                }
                return writingUntil_ ? writingUntil_ : reliableUntil_;
            }

            Result<void> RefreshTimer(AppContext& app)
            {
                std::optional<SchedulingTime> deadline;
                {
                    const std::lock_guard lock(mutex_);
                    deadline = OutputDeadline();
                }
                if (deadline == armedUntil_)
                {
                    return Result<void>::Success();
                }
                if (timer_)
                {
                    (void)app.CancelTimer(*timer_);
                    timer_.reset();
                }
                if (deadline)
                {
                    const auto alarm = app.ScheduleAt(*deadline,
                                                      []
                                                      {
                                                          return Result<void>::Success();
                                                      });
                    if (!alarm)
                    {
                        return Result<void>::Failure(alarm.GetError());
                    }
                    timer_.emplace(*alarm);
                }
                armedUntil_ = deadline;
                return Result<void>::Success();
            }

            void Respond(Result<std::string> text, bool diagnostic, bool publicationFailure = false)
            {
                fatalPublication_ = publicationFailure;
                if (text)
                {
                    Put({std::move(text).TakeValue(), diagnostic, publicationFailure});
                }
                else
                {
                    Fail(ExitStatus::PublicationFailed);
                }
            }

            void Report(const Error& error, FailureSource source, bool completed = false)
            {
                Respond(FormatDiagnostic(error, OutputMode::Human, source, completed, true), true,
                        source == FailureSource::Publication);
            }

            void Complete(const Result<ActionValue>& result) noexcept
            {
                command_.reset();
                if (closing_ || stop_.stop_requested())
                {
                    return;
                }
                try
                {
                    if (result)
                    {
                        auto formatted =
                            FormatResult(*result, OutputMode::Human, invocation_.result);
                        if (formatted)
                        {
                            Respond(std::move(formatted), false);
                        }
                        else
                        {
                            Report(formatted.GetError(), FailureSource::Publication, true);
                        }
                    }
                    else
                    {
                        Report(result.GetError(),
                               invocation_.actionCompleted ? FailureSource::Publication
                                                           : invocation_.source,
                               invocation_.actionCompleted);
                    }
                }
                catch (...)
                {
                    Fail(ExitStatus::PublicationFailed);
                }
            }

            // True requests a graceful stop. Every other line either reserves the native ticket
            // or hands a complete frame to the writer before another line can be admitted.
            bool Process(Line line, ManagedAppContext& context)
            {
                if (line.oversized)
                {
                    Report({ErrorCode::InvalidArguments, {}, {}, "cli_line_bytes"},
                           FailureSource::Input);
                    return false;
                }
                const auto parsed = TokenizeLine(std::move(line.text));
                if (!parsed)
                {
                    Report(parsed.GetError(), FailureSource::Input);
                    return false;
                }
                LineTokens::Views views;
                const auto tokens = parsed->View(views);
                if (tokens.empty())
                {
                    if (io_.HasPrompt())
                    {
                        Put({});
                    }
                    return false;
                }
                if (tokens.size() == 1 && tokens.front() == ":quit")
                {
                    return true;
                }
                if (nextInvocation_ == (std::numeric_limits<std::uint64_t>::max)())
                {
                    Fail(ExitStatus::Failed);
                    return false;
                }
                const std::string invocationId =
                    "cli.interactive." + std::to_string(nextInvocation_++);
                const Caller caller{*principal_, invocationId};
                const bool overview = tokens.size() == 1 && tokens.front() == ":help";
                if (overview || IsCommandHelp(tokens))
                {
                    const auto& registry = context.Actions()->Registry();
                    const auto command = overview ? std::span<const std::string_view>{}
                                                  : tokens.first(tokens.size() - 1);
                    auto help = FormatInteractiveHelp(registry, caller, options_.program, command);
                    if (!help)
                    {
                        const auto& error = help.GetError();
                        const auto source =
                            error.Reason() == "outcome_unavailable" ? FailureSource::Publication
                            : error.Code() == ErrorCode::NotFound   ? FailureSource::UnknownCommand
                                                                    : FailureSource::Operation;
                        Report(error, source);
                        return false;
                    }
                    Respond(std::move(help), false);
                    return false;
                }
                auto admitted = SubmitForOutput(*context.Actions(), *context.Commands(), tokens,
                                                caller, invocation_, stop_,
                                                [this](CommandOutcome<ActionValue>& outcome)
                                                {
                                                    Complete(outcome.View());
                                                });
                if (admitted)
                {
                    command_.emplace(std::move(admitted).TakeValue());
                }
                else
                {
                    Report(admitted.GetError(), invocation_.source);
                }
                return false;
            }

            const EntryOptions& options_;
            std::stop_token stop_;
            AppContext* app_ = nullptr;
            InteractiveIo io_;
            std::jthread reader_;
            std::jthread writer_;
            std::mutex mutex_;
            std::condition_variable_any changed_;
            Queue<Line> inbox_;
            Queue<std::string> logs_;
            std::optional<Frame> outgoing_;
            std::optional<SchedulingTime> reliableUntil_;
            std::optional<SchedulingTime> writingUntil_;
            std::uint64_t dropped_ = 0;
            std::optional<ExitStatus> failure_;
            bool eof_ = false;
            bool closing_ = false;
            bool fatalPublication_ = false;
            std::optional<ActionPrincipal> principal_;
            std::uint64_t nextInvocation_ = 1;
            InvocationStatus invocation_;
            std::optional<CommandCancellation> command_;
            std::optional<SchedulingTime> armedUntil_;
            std::optional<ApplicationTimerId> timer_;
        };
    } // namespace

    ExitStatus RunInteractive(const EntryOptions& options, ApplicationArgs arguments,
                              std::stop_token stop)
    {
        Session session(options, stop);
        if (stop.stop_requested())
        {
            return ExitStatus::Cancelled;
        }
        if (!session.Open())
        {
            return ExitStatus::Failed;
        }
        const auto logs = Logger::BindCallback(
            [&session](LogSeverity, std::string_view message) noexcept
            {
                session.Log(message);
            });
        Application app;
        auto started =
            app.Start(CreateApplication, ApplicationLaunchMode::Headless, std::move(arguments));
        if (!started)
        {
            return ExitStatus::Failed;
        }
        const auto run = Parity::Detail::ApplicationSetup::Run(
            app,
            [&](AppContext& context, ApplicationModule& module)
            {
                return session.Start(context, module);
            },
            stop);
        const auto status = session.Status();
        return !run && status == ExitStatus::Success ? ExitStatus::Failed : status;
    }
} // namespace Parity::Cli::Detail
