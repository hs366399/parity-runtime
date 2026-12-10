#include <Parity/Application/ManagedApplication.h>
#include <Parity/Cli/Entry.h>
#include <Parity/Cli/Output.h>
#include <Parity/Core/Log.h>
#if defined(PARITY_CLI_TEST_MCP)
#include <Parity/Mcp/ManagedServer.h>
#endif

#include "CounterActions.h"
#include "JobActions.h"
#include "RevisionFixture.h"
#if defined(PARITY_CLI_TEST_MCP) && defined(_WIN32)
#include "ResourceFixture.h"
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <string>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using namespace std::chrono_literals;

#if defined(PARITY_CLI_TEST_MCP)
    Result<void> AttachMcp(ManagedAppContext& context, ActionPrincipal principal)
    {
        const auto ready = [](std::uint16_t port)
        {
            std::ofstream signal("mcp.ready");
            signal << port << '\n';
            signal.close();
            return signal ? Result<void>::Success()
                          : Result<void>::Failure(Error::Builtin(ErrorCode::IoError));
        };
#if defined(_WIN32)
        std::array<char, 65> bytes{};
        const auto size = GetEnvironmentVariableA("PARITY_MCP_COUNTER_BEARER", bytes.data(),
                                                  static_cast<DWORD>(bytes.size()));
        auto started = Mcp::EnableManagedServer(
            context,
            {std::move(principal),
             size < bytes.size() ? std::string_view(bytes.data(), size) : std::string_view{}, 0,
             ready});
        SecureZeroMemory(bytes.data(), bytes.size());
        return started;
#else
        const auto* bearer = std::getenv("PARITY_MCP_COUNTER_BEARER");
        return Mcp::EnableManagedServer(context,
                                        {std::move(principal), bearer ? bearer : "", 0, ready});
#endif
    }

    class LiveAgentObservation final : public AppService
    {
    public:
        LiveAgentObservation(ActionRegistry& registry, const CounterService& counter,
                             const BackgroundJobs& jobs) noexcept
            : registry_(registry), counter_(counter), jobs_(jobs)
        {
        }

        Result<void> Start(AppContext&) override
        {
            return Result<void>::Success();
        }

        void Stop() noexcept override
        {
            // The managed scopes have retired. The job service and audit still belong to the app.
            const auto job = jobs_.Status(1);
            const auto audit = registry_.Audit()->Read();
            if (!job || !audit)
            {
                return;
            }
            std::ofstream result("native.observation");
            result << "COUNTER " << counter_.Value() << ' ' << counter_.Revision() << '\n';
            const auto& status = job.Value();
            result << "JOB " << status.id << ' ' << status.completed << ' ' << status.total << ' '
                   << (status.phase == JobPhase::Succeeded) << ' ' << status.checksum << '\n';
            result << "OVERWRITTEN " << audit->overwritten << '\n';
            for (const auto& record : audit->records)
            {
                const auto origin = record.origin == InvocationOrigin::Agent   ? "agent"
                                    : record.origin == InvocationOrigin::Human ? "human"
                                                                               : "other";
                result << origin << ' ' << record.principalId.data() << ' '
                       << record.actionId.data() << ' ' << (record.error ? "error" : "ok") << '\n';
            }
        }

    private:
        ActionRegistry& registry_;
        const CounterService& counter_;
        const BackgroundJobs& jobs_;
    };
#endif

#if defined(_WIN32)
    class ConsoleFixtureStreams
    {
    public:
        ConsoleFixtureStreams() noexcept
        {
            constexpr std::array ids{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
            for (std::size_t i = 0; i < ids.size(); ++i)
            {
                streams_[i] = CreateFileW(
                    i == 0 ? L"CONIN$" : L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (streams_[i] == INVALID_HANDLE_VALUE || !SetStdHandle(ids[i], streams_[i]))
                {
                    return;
                }
            }
            opened = true;
        }

        ~ConsoleFixtureStreams()
        {
            for (const auto handle : streams_)
            {
                if (handle && handle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(handle);
                }
            }
        }

        bool opened = false;

    private:
        std::array<HANDLE, 3> streams_{};
    };
#endif

    class StopGate
    {
    public:
        void Arm(std::stop_token stop)
        {
            relay_.emplace(stop, Release{ready_});
        }

        void Wait() noexcept
        {
            if (relay_)
            {
                PR_LOG_INFO("fixture waiting in teardown");
                if (ready_.try_acquire_for(5s))
                {
                    PR_LOG_INFO("fixture observed stop after success");
                }
                relay_.reset();
            }
        }

    private:
        struct Release
        {
            std::binary_semaphore& ready;
            void operator()() const noexcept
            {
                ready.release();
            }
        };
        std::binary_semaphore ready_{0};
        std::optional<std::stop_callback<Release>> relay_;
    };

    class SessionFile final : public AppService
    {
    public:
        explicit SessionFile(StopGate& gate) : gate_(gate)
        {
        }

        Result<void> Start(AppContext&) override
        {
            file_.open("session.open");
            PR_LOG_INFO("fixture service started");
            return file_ ? Result<void>::Success()
                         : Result<void>::Failure(Error::Builtin(ErrorCode::IoError));
        }

        void Stop() noexcept override
        {
            gate_.Wait();
            file_.close();
            std::error_code error;
            std::filesystem::remove("session.open", error);
            PR_LOG_INFO("fixture service stopped");
        }

    private:
        StopGate& gate_;
        std::ofstream file_;
    };

    class StartupCheck final : public AppService
    {
    public:
        Result<void> Start(AppContext&) override
        {
            if (std::filesystem::exists("start.failure"))
            {
                return Result<void>::Failure(
                    {ErrorCode::IoError, "PRIVATE startup path", "SECRET"});
            }
            return Result<void>::Success();
        }

        void Stop() noexcept override
        {
        }
    };

    constexpr ActionDefinition<std::string()> large{"fixture.large", "Large result fixture",
                                                    ActionRisk::Read};
    constexpr ActionDefinition<std::string()> encodedAction{
        "fixture.encoded", "Encoded result fixture", ActionRisk::Read};
    constexpr ActionDefinition<std::string()> forged{"fixture.forged", "Private error fixture",
                                                     ActionRisk::Read};
    constexpr ActionDefinition<std::string(std::string)> echo{
        "fixture.echo", "Echo an explicit UTF-8 string", ActionRisk::Read,
        std::array{ActionParameter{"text", std::nullopt}}};
    constexpr ActionDefinition<void()> waitAction{"fixture.wait", "Cancellable fixture",
                                                  ActionRisk::Read};
    constexpr ActionDefinition<void()> finishAction{"fixture.finish", "Completed fixture",
                                                    ActionRisk::Read};
    constexpr ActionDefinition<std::string()> spillAction{"fixture.spill", "Large valid response",
                                                          ActionRisk::Read};
    constexpr ActionDefinition<void()> floodAction{"fixture.flood", "Fill the diagnostic pipe",
                                                   ActionRisk::Read};

    struct Fixtures
    {
        StopGate gate;
        bool pressure = false;
        bool returnedLargeResult = false;

        static Result<void> Wait(const InvocationContext&, std::stop_token stop)
        {
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any changed;
            PR_LOG_INFO("fixture action waiting for stop");
            (void)changed.wait_for(lock, stop, 5s,
                                   []
                                   {
                                       return false;
                                   });
            if (stop.stop_requested())
            {
                std::ofstream("action.cancelled").put('1');
            }
            return Result<void>::Failure(
                Error::Builtin(stop.stop_requested() ? ErrorCode::Cancelled : ErrorCode::Timeout));
        }

        Result<void> Finish(const InvocationContext&, std::stop_token stop)
        {
            gate.Arm(stop);
            return Result<void>::Success();
        }
        Result<std::string> Large()
        {
            returnedLargeResult = true;
            return Result<std::string>::Success(
                std::string(ActionCodecLimits::MaxTextBytes + 1, 'a'));
        }

        static Result<std::string> Encoded()
        {
            return Result<std::string>::Success(std::string(Cli::MaxOutputBytes / 2, '"'));
        }

        static Result<std::string> Forged()
        {
            return Result<std::string>::Failure(
                {ErrorCode::NotFound, "PRIVATE domain path", "12", "cli_invalid_scalar"});
        }

        static Result<std::string> Echo(std::string input)
        {
            PR_LOG_INFO("fixture action ran");
            return Result<std::string>::Success(std::move(input));
        }

        Result<std::string> Spill()
        {
            pressure = true;
            return Result<std::string>::Success(std::string(60'000, 's'));
        }

        Result<void> Flood()
        {
            pressure = true;
            const std::string text(1000, 'd');
            for (int i = 0; i < 12; ++i)
            {
                PR_LOG_INFO(text);
            }
            return Result<void>::Success();
        }
    };

    class CounterFixture final : public ManagedApplicationModule
    {
    public:
        CounterFixture()
            : ManagedApplicationModule(
                  {ActionPolicy{[](std::string_view principal, const ActionId& id,
                                   const InvocationContext& context)
                                {
                                    const auto name = id.Text();
                                    return principal == "fixture.agent" &&
                                                   context.origin == InvocationOrigin::Agent &&
                                                   (name == "resource.store" ||
                                                    name == "resource.restore")
                                               ? Result<void>::Success()
                                               : Result<void>::Failure(
                                                     Error::Builtin(ErrorCode::PermissionDenied));
                                }},
                   StateDomainLimits{}})
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
#if defined(PARITY_CLI_TEST_MCP)
            const auto arguments = context.App().GetArguments();
            if (std::ranges::find(arguments, "live-agent-fixture") != arguments.end())
            {
                return ComposeLiveAgent(context);
            }
#endif
            const auto probes = MakeActionBindings(
                BindAction(large, &Fixtures::Large), BindAction(encodedAction, &Fixtures::Encoded),
                BindAction(forged, &Fixtures::Forged), BindAction(echo, &Fixtures::Echo),
                BindContextAction(waitAction, &Fixtures::Wait),
                BindContextAction(finishAction, &Fixtures::Finish),
                BindAction(spillAction, &Fixtures::Spill),
                BindAction(floodAction, &Fixtures::Flood));
            if (const auto bound = context.BindActions(fixtures_, probes); !bound)
            {
                return bound;
            }
            if (const auto bound = context.BindActions(counter_, CounterActionDetails::bindings);
                !bound)
            {
                return bound;
            }
            if (const auto added =
                    context.App().AddService(std::make_unique<SessionFile>(fixtures_.gate));
                !added)
            {
                return added;
            }
            if (const auto added = context.App().AddService(std::make_unique<StartupCheck>());
                !added)
            {
                return added;
            }
#if defined(PARITY_CLI_TEST_MCP)
            if (std::ranges::find(arguments, "mcp-fixture") != arguments.end())
            {
                if (const auto bound = context.BindActions(revision_, Testing::revisionBindings);
                    !bound)
                {
                    return bound;
                }
                auto* authority = context.Actions()->Registry().Authority();
                const bool resourceMode =
                    std::ranges::find(arguments, "resource-fixture") != arguments.end();
                auto principal = authority->Issue(
                    "fixture.agent",
                    {.read = true, .mutateReversible = true, .externalEffect = resourceMode});
                if (!principal)
                {
                    return Result<void>::Failure(principal.GetError());
                }
#if defined(_WIN32)
                if (resourceMode)
                {
                    const auto configured = resources_.Configure(*authority, principal.Value());
                    if (!configured)
                    {
                        return configured;
                    }
                    const auto bound = context.BindActions(resources_, Testing::resourceBindings);
                    if (!bound)
                    {
                        return bound;
                    }
                }
#endif
                if (const auto attached = AttachMcp(context, std::move(principal).TakeValue());
                    !attached)
                {
                    return attached;
                }
            }
#endif
            interactive_ = std::ranges::find(context.App().GetArguments(), "interactive-fixture") !=
                           context.App().GetArguments().end();
            if (interactive_)
            {
                auto value = context.State()->CreateProperty(std::uint64_t{0});
                if (!value)
                {
                    return Result<void>::Failure(value.GetError());
                }
                progress_.emplace(std::move(value).TakeValue());
                auto listener = progress_->ReadOnly().Subscribe(
                    [](const PropertySnapshot<std::uint64_t>&)
                    {
                        std::ofstream("state.progress").put('1');
                    });
                if (!listener)
                {
                    return Result<void>::Failure(listener.GetError());
                }
                observation_ = std::move(listener).TakeValue();
            }
            const auto args = context.App().GetArguments();
            const bool gatedJobs = std::ranges::find(args, "gated-jobs") != args.end();
            if (gatedJobs || std::ranges::find(args, "plain-jobs") != args.end())
            {
                if (const auto bound = BindJobs(context, gatedJobs); !bound)
                {
                    return bound;
                }
            }
            const auto timer = context.App().ScheduleAt(context.App().Now(),
                                                        []
                                                        {
                                                            PR_LOG_INFO("fixture normal timer ran");
                                                            std::ofstream("timer.ready").put('1');
                                                            return Result<void>::Success();
                                                        });
            return timer ? Result<void>::Success() : Result<void>::Failure(timer.GetError());
        }

        Result<void> BindJobs(ManagedAppContext& context, bool gatedJobs)
        {
            auto status = context.State()->CreateProperty(JobStatus{});
            if (!status)
            {
                return Result<void>::Failure(status.GetError());
            }
            Delegate<void(std::stop_token)> afterBatch;
            if (gatedJobs)
            {
                afterBatch = [](std::stop_token stop)
                {
                    std::mutex mutex;
                    std::unique_lock lock(mutex);
                    std::condition_variable_any changed;
                    (void)changed.wait(lock, stop,
                                       []
                                       {
                                           return false;
                                       });
                };
            }
            auto jobs = std::make_unique<BackgroundJobs>(std::move(status).TakeValue(),
                                                         std::move(afterBatch));
            jobs_ = jobs.get();
            if (const auto added = context.App().AddService(std::move(jobs)); !added)
            {
                return added;
            }
            return context.BindActions(*jobs_, jobActions);
        }

#if defined(PARITY_CLI_TEST_MCP)
        Result<void> ComposeLiveAgent(ManagedAppContext& context)
        {
            interactive_ = true;
            if (const auto bound = context.BindActions(counter_, CounterActionDetails::bindings);
                !bound)
            {
                return bound;
            }
            if (const auto bound = BindJobs(context, false); !bound)
            {
                return bound;
            }
            auto& registry = context.Actions()->Registry();
            if (const auto added = context.App().AddService(
                    std::make_unique<LiveAgentObservation>(registry, counter_, *jobs_));
                !added)
            {
                return added;
            }
            auto principal = registry.Authority()->Issue("fixture.live.agent", {.read = true});
            return principal ? AttachMcp(context, std::move(principal).TakeValue())
                             : Result<void>::Failure(principal.GetError());
        }
#endif

        Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
        {
            if (interactive_)
            {
                if (fixtures_.returnedLargeResult &&
                    std::ranges::find(context.App().GetArguments(), "stop-after-large") !=
                        context.App().GetArguments().end())
                {
                    return Result<ApplicationWork>::Success(ApplicationWork::Stop);
                }
                if (jobs_)
                {
                    const auto published = jobs_->PublishReady();
                    if (!published)
                    {
                        return Result<ApplicationWork>::Failure(published.GetError());
                    }
                }
                if (std::exchange(fixtures_.pressure, false))
                {
                    const auto later = context.App().ScheduleAt(
                        context.App().Now() + 150ms,
                        [this]
                        {
                            std::ofstream("timer.pressure").put('1');
                            const auto updated = progress_->Set(std::uint64_t{1});
                            return updated ? Result<void>::Success()
                                           : Result<void>::Failure(updated.GetError());
                        });
                    if (!later)
                    {
                        return Result<ApplicationWork>::Failure(later.GetError());
                    }
                }
                return Result<ApplicationWork>::Success(ApplicationWork::Idle);
            }
            std::fputs("legacy tick\n", stdout);
            for (const auto& arg : context.App().GetArguments())
            {
                std::fwrite(arg.data(), 1, arg.size(), stdout);
                std::fputc('\n', stdout);
            }
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }

        CounterService counter_;
#if defined(PARITY_CLI_TEST_MCP)
        Testing::RevisionFixture revision_;
#if defined(_WIN32)
        Testing::ResourceFixture resources_;
#endif
#endif
        Fixtures fixtures_;
        bool interactive_ = false;
        std::optional<Property<std::uint64_t>> progress_;
        Connection observation_;
        BackgroundJobs* jobs_ = nullptr;
    };
} // namespace

namespace Parity
{
    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"CLI Entry fixture"}, std::make_unique<CounterFixture>()});
    }
} // namespace Parity

namespace Parity::Cli
{
    EntryOptions ConfigureEntry() noexcept
    {
#if defined(_WIN32)
        if (std::wstring_view(GetCommandLineW()).find(L"native-console-fixture") !=
            std::wstring_view::npos)
        {
            // A redirected test runner need not populate ConPTY's native standard handles.
            static const ConsoleFixtureStreams console;
            if (!console.opened)
            {
                return {};
            }
        }
#endif
        return {"parity-cli-fixture", "fixture.local", {.read = true, .mutateReversible = true}};
    }
} // namespace Parity::Cli
