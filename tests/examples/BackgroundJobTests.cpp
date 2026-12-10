#include <Parity/Application/ManagedApplication.h>

#include "JobActions.h"
#include "Test.h"
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    struct Probe
    {
        BackgroundJobs* jobs = nullptr;
        CommandDispatcher* commands = nullptr;
        ActionRef<CancelJob> cancel;
        ActionRef<QueryJob> query;
        ActionPrincipal principal;
        std::thread::id owner = std::this_thread::get_id();
        std::mutex mutex;
        std::condition_variable changed;
        std::size_t wakes = 0;
        std::size_t holdAt = 0;
        bool released = false;
        bool ownerNotifications = true;
        bool tryStartInObserver = false;
        ErrorCode rejectedStart = ErrorCode::InternalError;
        int turns = 0;
        std::vector<JobStatus> observed;

        bool WaitFor(std::size_t count)
        {
            std::unique_lock lock(mutex);
            return changed.wait_for(lock, 3s,
                                    [&]
                                    {
                                        return wakes >= count;
                                    });
        }

        void Release()
        {
            const std::lock_guard lock(mutex);
            released = true;
            changed.notify_all();
        }
    };

    class WakeLoop final : public ApplicationLoop
    {
    public:
        explicit WakeLoop(Probe& probe) : probe_(probe)
        {
        }

        Result<void> Pump() override
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InternalError));
        }

        Result<void> Wait(std::optional<SchedulingTime>) override
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InternalError));
        }

        Result<ApplicationWork> DispatchReady(const bool&) override
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Idle);
        }

        Result<void> Wake() override
        {
            if (std::this_thread::get_id() == probe_.owner)
            {
                return Result<void>::Success();
            }
            std::unique_lock lock(probe_.mutex);
            const auto count = ++probe_.wakes;
            probe_.changed.notify_all();
            if (count == probe_.holdAt)
            {
                probe_.changed.wait(lock,
                                    [&]
                                    {
                                        return probe_.released;
                                    });
            }
            return Result<void>::Success();
        }

    private:
        Probe& probe_;
    };

    class Module final : public ManagedApplicationModule
    {
    public:
        explicit Module(Probe& probe)
            : ManagedApplicationModule({ActionPolicy{}, StateDomainLimits{}}), probe_(probe)
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            auto service = std::make_unique<BackgroundJobs>(
                context.State()->CreateProperty(JobStatus{}).TakeValue());
            probe_.jobs = service.get();
            probe_.commands = context.Commands();
            const auto added = context.App().AddService(std::move(service));
            if (!added)
            {
                return added;
            }
            connection_ = probe_.jobs->Observe()
                              .Subscribe(
                                  [this](const PropertySnapshot<JobStatus>& update)
                                  {
                                      probe_.ownerNotifications &=
                                          std::this_thread::get_id() == probe_.owner;
                                      probe_.observed.push_back(update.Value());
                                      if (probe_.tryStartInObserver &&
                                          update.Value().phase == JobPhase::Succeeded)
                                      {
                                          const auto started = probe_.jobs->StartJob(1);
                                          if (const auto* error = started.TryError())
                                          {
                                              probe_.rejectedStart = error->Code();
                                          }
                                      }
                                  })
                              .TakeValue();
            const auto bound = context.BindActions(*probe_.jobs, jobActions);
            if (!bound)
            {
                return bound;
            }
            auto& registry = context.Actions()->Registry();
            probe_.cancel =
                registry.Find<CancelJob>(ActionId::Parse(CancelJobId).TakeValue()).TakeValue();
            probe_.query =
                registry.Find<QueryJob>(ActionId::Parse(QueryJobId).TakeValue()).TakeValue();
            probe_.principal = registry.Authority()
                                   ->Issue("job_test", {.read = true, .mutateReversible = true})
                                   .TakeValue();
            return Result<void>::Success();
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext&) override
        {
            ++probe_.turns;
            const auto published = probe_.jobs->PublishReady();
            return published ? Result<ApplicationWork>::Success(ApplicationWork::Idle)
                             : Result<ApplicationWork>::Failure(published.GetError());
        }

        Probe& probe_;
        Connection connection_;
    };

    Probe* activeProbe = nullptr;

    Result<ApplicationDefinition> Create()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Background job fixture"},
                                  std::make_unique<Module>(*activeProbe),
                                  std::make_unique<WakeLoop>(*activeProbe)});
    }

    struct Fixture
    {
        explicit Fixture(std::size_t hold)
        {
            probe.holdAt = hold;
            activeProbe = &probe;
            const auto started = app.Start(Create);
            activeProbe = nullptr;
            Require(started.HasValue(), "fixture launch failed");
        }

        ~Fixture()
        {
            probe.Release();
            app.Stop();
        }

        Probe probe;
        Application app;
    };

    template <typename T> void RequireError(const Result<T>& result, ErrorCode code)
    {
        Require(!result && result.GetError().Code() == code, "unexpected job outcome");
    }

    Result<void> NoOp(const InvocationContext&, std::stop_token)
    {
        return Result<void>::Success();
    }

    void SuccessAndRetention()
    {
        Fixture fixture{1};
        auto& probe = fixture.probe;
        auto& jobs = *probe.jobs;
        constexpr auto batches = BackgroundJobs::MaxBatches;
        RequireError(jobs.StartJob(0), ErrorCode::InvalidArguments);
        RequireError(jobs.Status(1), ErrorCode::NotFound);
        const auto id = jobs.StartJob(batches).TakeValue();
        RequireError(jobs.StartJob(1), ErrorCode::Conflict);
        Require(probe.WaitFor(1), "worker did not publish its first batch");
        Require(fixture.app.Tick().HasValue(), "owner did not remain responsive");
        Require(probe.observed.size() == 1 && probe.turns == 1 && probe.ownerNotifications &&
                    probe.observed.back().id == id && probe.observed.back().completed == 1 &&
                    probe.observed.back().phase == JobPhase::Running,
                "owner did not publish the coalesced worker progress while the worker was blocked");
        probe.Release();

        Require(probe.WaitFor(batches + 1), "worker did not publish its terminal slot");
        Require(jobs.Status(id).TakeValue().phase == JobPhase::Running,
                "worker committed an owner job result");
        for (std::size_t i = 0; i < CommandDispatcher::DefaultCapacity; ++i)
        {
            Require(probe.commands->Submit<void>({}, NoOp).HasValue(), "queue filled early");
        }
        Require(!probe.commands->Submit<void>({}, NoOp), "full queue admitted another command");
        Require(jobs.PublishReady().TakeValue() &&
                    probe.commands->PendingCount() == CommandDispatcher::DefaultCapacity,
                "terminal result depended on room in the action queue");
        const auto terminal = jobs.Status(id).TakeValue();
        Require(terminal.completed == batches && terminal.phase == JobPhase::Succeeded &&
                    terminal.checksum == 6734858680159ULL,
                "incorrect committed result");
        RequireError(jobs.Cancel(id), ErrorCode::Conflict);

        probe.tryStartInObserver = true;
        Require(fixture.app.Tick().HasValue() && probe.rejectedStart == ErrorCode::Conflict,
                "failed publication during State delivery did not reject job admission");
        probe.tryStartInObserver = false;
        RequireError(jobs.Status(id + 1), ErrorCode::NotFound);
        const auto next = jobs.StartJob(1).TakeValue();
        Require(next == id + 2 && jobs.Status(id).TakeValue() == terminal,
                "record retention or reserved ID continuity failed");
        Require(probe.WaitFor(batches + 3), "second worker terminal result was missing");
        Require(jobs.Cancel(next).HasValue() && fixture.app.Tick().HasValue(),
                "cancel before owner commit failed");
        const auto cancelled = jobs.Status(next).TakeValue();
        Require(cancelled.phase == JobPhase::Cancelled && cancelled.checksum == 0 &&
                    probe.observed.back() == cancelled,
                "a worker result overrode cancellation before commit");
        RequireError(jobs.Status(id), ErrorCode::NotFound);
        RequireError(jobs.Cancel(next), ErrorCode::Conflict);
    }

    void Shutdown()
    {
        Fixture fixture{1};
        auto& probe = fixture.probe;
        Require(probe.jobs->StartJob(BackgroundJobs::MaxBatches).HasValue() && probe.WaitFor(1),
                "job failed to reach an active progress sample");
        const auto queued =
            probe.commands->SubmitWithCompletion<void>({}, NoOp,
                                                       [&probe](CommandOutcome<void>&)
                                                       {
                                                           probe.Release();
                                                       });
        Require(queued.HasValue(), "retirement release command was rejected");
        fixture.app.Stop();
        Require(probe.released && probe.observed.empty() &&
                    fixture.app.GetState() == ApplicationState::Stopped,
                "shutdown skipped worker join or delivered a callback during retirement");
    }

    void CancelActive()
    {
        Fixture fixture{1};
        auto& probe = fixture.probe;
        const auto id = probe.jobs->StartJob(BackgroundJobs::MaxBatches).TakeValue();
        Require(probe.WaitFor(1), "worker didn't reach the first batch");
        InvocationContext unauthorized{};
        unauthorized.invocationId = "job.unauthorized";
        auto denied = probe.cancel.Submit(*probe.commands, std::move(unauthorized), id)
                          .TakeValue()
                          .TakeFuture();
        auto cancelled =
            probe.cancel
                .Submit(*probe.commands,
                        {"job.cancel", InvocationOrigin::Programmatic, {}, {}, {}, probe.principal},
                        id)
                .TakeValue()
                .TakeFuture();
        auto status =
            probe.query
                .Submit(*probe.commands,
                        {"job.status", InvocationOrigin::Programmatic, {}, {}, {}, probe.principal},
                        id)
                .TakeValue()
                .TakeFuture();
        Require(fixture.app.Tick().HasValue(), "dispatch of cancel and status failed");
        RequireError(denied.get(), ErrorCode::PermissionDenied);
        Require(cancelled.get().HasValue() &&
                    status.get().TakeValue().phase == JobPhase::Cancelling,
                "typed cancellation did not enter Cancelling while the worker was active");
        probe.Release();
        Require(probe.WaitFor(2) && fixture.app.Tick().HasValue(),
                "cancelled worker did not publish a terminal result");
        const auto terminal = probe.jobs->Status(id).TakeValue();
        Require(terminal.phase == JobPhase::Cancelled && terminal.completed == 1 &&
                    terminal.checksum == 0 && probe.observed.back() == terminal,
                "worker ignored cooperative cancellation between batches");
    }
} // namespace

int main(int argc, char** argv)
{
    const std::string_view name = argc == 2 ? argv[1] : "";
    try
    {
        if (name == "retention")
        {
            SuccessAndRetention();
        }
        else if (name == "shutdown")
        {
            Shutdown();
        }
        else if (name == "cancel_active")
        {
            CancelActive();
        }
        else
        {
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << name << ": " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
