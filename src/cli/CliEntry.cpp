#include <Parity/Cli/Entry.h>
#include <Parity/Cli/Help.h>
#include <Parity/Cli/Output.h>
#include <Parity/Core/Log.h>
#include <Parity/Core/Version.h>

#include "../application/ApplicationSetup.h"
#include "../application/EntryArguments.h"
#include "../application/EntryShutdown.h"
#include "../application/ManagedActions.h"
#include "CliInput.h"
#include "CliInteractive.h"
#include "CliInvocation.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <signal.h>
#endif

namespace Parity::Detail
{
    namespace
    {
        using namespace Parity::Cli;
        using Cli::Detail::FailureSource;
        using Cli::Detail::FormatDiagnostic;

        enum class Route
        {
            Command,
            Help,
            Version
        };

        struct Request
        {
            OutputMode mode;
            Route route;
            std::span<const std::string_view> tokens;
        };

        ExitStatus Publish(std::string_view bytes, OutputMode mode, ExitStatus status) noexcept
        {
            auto* stream =
                mode == OutputMode::Json || status == ExitStatus::Success ? stdout : stderr;
#if defined(_WIN32)
            if (mode == OutputMode::Json && _setmode(_fileno(stream), _O_BINARY) == -1)
            {
                return ExitStatus::PublicationFailed;
            }
#elif defined(__unix__) || defined(__APPLE__)
            struct sigaction previous{};
            struct sigaction ignore{};
            ignore.sa_handler = SIG_IGN;
            sigemptyset(&ignore.sa_mask);
            if (sigaction(SIGPIPE, &ignore, &previous) != 0)
            {
                return ExitStatus::PublicationFailed;
            }
#endif
            const bool written = std::fwrite(bytes.data(), 1, bytes.size(), stream) == bytes.size();
            const bool flushed = std::fflush(stream) == 0;
#if defined(__unix__) || defined(__APPLE__)
            const bool restored = sigaction(SIGPIPE, &previous, nullptr) == 0;
            if (!restored)
            {
                return ExitStatus::PublicationFailed;
            }
#endif
            return written && flushed ? status : ExitStatus::PublicationFailed;
        }

        ExitStatus Report(const Error& error, OutputMode mode, FailureSource source,
                          bool actionCompleted = false)
        {
            auto status = StatusForError(error.Code());
            if (source == FailureSource::UnknownCommand)
            {
                status = ExitStatus::Usage;
            }
            else if (source == FailureSource::Startup && status != ExitStatus::Cancelled)
            {
                status = ExitStatus::Failed;
            }
            else if (source == FailureSource::Publication)
            {
                status = ExitStatus::PublicationFailed;
            }
            const auto formatted = FormatDiagnostic(error, mode, source, actionCompleted);
            return formatted ? Publish(*formatted, mode, status) : ExitStatus::PublicationFailed;
        }

        ExitStatus Usage(OutputMode mode)
        {
            return Report({ErrorCode::InvalidArguments, {}, {}, "cli_usage"}, mode,
                          FailureSource::Input);
        }

        Result<Request> Select(std::span<const std::string_view> tokens, OutputMode mode)
        {
            using Out = Result<Request>;
            if (mode == OutputMode::Json)
            {
                tokens = tokens.subspan(1);
            }
            else if (tokens.size() == 1 && tokens.front() == "--version")
            {
                return Out::Success(Request{mode, Route::Version, {}});
            }
            else if (tokens.size() == 1 && tokens.front() == "--help")
            {
                return Out::Success(Request{mode, Route::Help, {}});
            }
            auto route = Route::Command;
            if (Cli::Detail::IsCommandHelp(tokens))
            {
                if (mode == OutputMode::Json)
                {
                    return Out::Failure({ErrorCode::InvalidArguments, {}, {}, "cli_usage"});
                }
                route = Route::Help;
                tokens = tokens.first(tokens.size() - 1);
            }
            const auto path = Cli::Detail::ParsePath(tokens);
            return path ? Out::Success(Request{mode, route, tokens})
                        : Out::Failure(path.GetError());
        }

        ExitStatus RunSession(const Request& request, const EntryOptions& options,
                              std::stop_token stop)
        {
            Cli::Detail::InvocationStatus status{FailureSource::Startup};
            std::optional<ActionValue> value;
            std::optional<std::string> help;
            OneShotCompletion completion;
            bool deferred = false;
            const auto session = [&]() -> Result<void>
            {
                if (stop.stop_requested())
                {
                    return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
                }
                Application app;
                const auto started = app.Start(CreateApplication, ApplicationLaunchMode::Headless);
                if (!started)
                {
                    return started;
                }
                const auto invoke = [&](ApplicationModule& module, std::stop_token onceStop)
                {
                    return ManagedActions::Visit(
                        module,
                        [&](ActionRuntime& runtime, CommandDispatcher& dispatcher)
                        {
                            auto issued = runtime.Registry().Authority()->Issue(options.principalId,
                                                                                options.grants);
                            if (!issued)
                            {
                                return Result<void>::Failure(issued.GetError());
                            }
                            const Caller caller{std::move(issued).TakeValue(), "cli.entry"};
                            if (request.route == Route::Help)
                            {
                                auto described = FormatHelp(runtime.Registry(), caller,
                                                            options.program, request.tokens);
                                if (!described)
                                {
                                    const auto& error = described.GetError();
                                    status.source = error.Code() == ErrorCode::NotFound
                                                        ? FailureSource::UnknownCommand
                                                        : FailureSource::Operation;
                                    if (error.Reason() == "outcome_unavailable")
                                    {
                                        status.source = FailureSource::Publication;
                                    }
                                    return Result<void>::Failure(error);
                                }
                                help.emplace(std::move(described).TakeValue());
                            }
                            else
                            {
                                auto invoked = Cli::Detail::InvokeForOutput(
                                    runtime, dispatcher, request.tokens, caller, status, onceStop);
                                if (!invoked)
                                {
                                    return Result<void>::Failure(invoked.GetError());
                                }
                                value.emplace(std::move(invoked).TakeValue());
                            }
                            return Result<void>::Success();
                        });
                };
                if (!options.continueOneShot || request.route != Route::Command)
                {
                    return app.RunOnce(invoke, stop);
                }
                return ApplicationSetup::Run(
                    app,
                    [&](AppContext&, ApplicationModule& module) -> Result<void>
                    {
                        const auto called = invoke(module, stop);
                        if (!called)
                        {
                            return called;
                        }
                        completion.value = &*value;
                        const auto continuation = options.continueOneShot(module, completion);
                        if (!continuation)
                        {
                            return Result<void>::Failure(continuation.GetError());
                        }
                        deferred = continuation.Value();
                        if (!deferred)
                        {
                            app.Stop();
                        }
                        return Result<void>::Success();
                    },
                    stop);
            }();
            if (deferred && stop.stop_requested() && !completion.complete)
            {
                return Report(Error::Builtin(ErrorCode::Cancelled), request.mode,
                              FailureSource::Operation);
            }
            if (!session)
            {
                return Report(session.GetError(), request.mode,
                              status.actionCompleted ? FailureSource::Publication : status.source,
                              status.actionCompleted);
            }
            if (help)
            {
                return Publish(*help, request.mode, ExitStatus::Success);
            }
            if (deferred && !completion.complete)
            {
                return Report(Error::Builtin(ErrorCode::Unavailable), request.mode,
                              FailureSource::Publication, true);
            }
            const auto formatted = FormatResult(*value, request.mode, status.result);
            return formatted ? Publish(*formatted, request.mode,
                                       completion.failed ? ExitStatus::Failed : ExitStatus::Success)
                             : Report(formatted.GetError(), request.mode,
                                      FailureSource::Publication, true);
        }
        std::optional<EntryOptions> ValidOptions() noexcept
        {
            const auto options = ConfigureEntry();
            if (!IsSafeActionIdentity(options.program) ||
                !IsSafeActionIdentity(options.principalId))
            {
                return std::nullopt;
            }
            return options;
        }

        int LaunchInteractive(int argc, InputCharacter* argv[])
        {
            using Limits = ApplicationArgumentLimits;
            ApplicationArgs forwarded;
            if (argc > 2)
            {
                const auto separator = ReadToken(argv[2], 2);
                if (!separator || !IsOption(*separator, "--") ||
                    static_cast<std::size_t>(argc - 3) > Limits::Count)
                {
                    return static_cast<int>(ExitStatus::Usage);
                }
                forwarded.reserve(static_cast<std::size_t>(argc - 3));
                auto remaining = Limits::TotalBytes;
                for (int i = 3; i < argc; ++i)
                {
                    const auto raw = ReadToken(argv[i], Limits::BytesPerArgument);
                    auto argument =
                        raw ? ForwardedArgument(*raw, std::min(remaining, Limits::BytesPerArgument))
                            : std::nullopt;
                    if (!argument)
                    {
                        return static_cast<int>(ExitStatus::Usage);
                    }
                    remaining -= argument->size();
                    forwarded.push_back(std::move(*argument));
                }
            }
            const auto options = ValidOptions();
            if (!options)
            {
                return static_cast<int>(ExitStatus::Failed);
            }
            // The interactive writer owns diagnostics after startup. Signal relay setup/teardown
            // must not write directly to an inherited, potentially saturated stderr pipe.
            const auto signalLogs = Logger::BindCallback(
                [](LogSeverity, std::string_view) noexcept
                {
                });
            return RunWithHeadlessSignals(
                [&](std::stop_token stop)
                {
                    return static_cast<int>(Cli::Detail::RunInteractive(
                        *options, std::move(forwarded), std::move(stop)));
                },
                static_cast<int>(ExitStatus::Failed));
        }
    } // namespace

    std::optional<int> TryLaunchCliEntry(int argc, InputCharacter* argv[])
    {
        if (argc <= 1)
        {
            return std::nullopt;
        }
        const auto first = ReadToken(argv[1], ApplicationArgumentLimits::BytesPerArgument);
        if (first && (IsOption(*first, "--headless") || IsOption(*first, "--")))
        {
            return std::nullopt;
        }
        if (first && IsOption(*first, "--interactive"))
        {
            try
            {
                return LaunchInteractive(argc, argv);
            }
            catch (...)
            {
                // There may be no active writer and stderr may already be backpressured.
                return static_cast<int>(ExitStatus::Failed);
            }
        }
        const auto mode = first && IsOption(*first, "--parity-output=json") ? OutputMode::Json
                                                                            : OutputMode::Human;
        try
        {
            using Limits = ApplicationArgumentLimits;
            const auto count = static_cast<std::size_t>(argc - 1);
            if (!first || count > Limits::Count)
            {
                return static_cast<int>(Usage(mode));
            }
            std::array<std::string_view, Limits::Count> tokens;
            ApplicationArgs owned;
            owned.reserve(count);
            auto remaining = Limits::TotalBytes;
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto raw = ReadToken(argv[i + 1], Limits::BytesPerArgument);
                auto argument =
                    raw ? ForwardedArgument(*raw, std::min(remaining, Limits::BytesPerArgument))
                        : std::nullopt;
                if (!argument)
                {
                    return static_cast<int>(Report(Cli::Detail::InputError("cli_token_text", {}, i),
                                                   mode, FailureSource::Input));
                }
                remaining -= argument->size();
                owned.push_back(std::move(*argument));
                tokens[i] = owned.back();
            }
            const auto request = Select(std::span(tokens).first(count), mode);
            if (!request)
            {
                return static_cast<int>(Report(request.GetError(), mode, FailureSource::Input));
            }
            const auto options = ValidOptions();
            if (!options)
            {
                return static_cast<int>(Report(Error::Builtin(ErrorCode::InvalidArguments), mode,
                                               FailureSource::Startup));
            }
            if (request->route == Route::Version)
            {
                std::string text(options->program);
                text.append(" (Parity Runtime ").append(VersionString).append(")\n");
                return static_cast<int>(Publish(text, mode, ExitStatus::Success));
            }
            std::optional<ExitStatus> published;
            (void)RunWithHeadlessSignals(
                [&](std::stop_token stop)
                {
                    published = RunSession(*request, *options, std::move(stop));
                    return static_cast<int>(*published);
                },
                static_cast<int>(ExitStatus::Failed));
            if (published)
            {
                return static_cast<int>(*published);
            }
            return static_cast<int>(
                Report(Error::Builtin(ErrorCode::Unavailable), mode, FailureSource::Startup));
        }
        catch (...)
        {
            return static_cast<int>(
                Report(Error::Builtin(ErrorCode::InternalError), mode, FailureSource::Startup));
        }
    }
} // namespace Parity::Detail
