#include "JobService.h"

#include <algorithm>

namespace Parity::Vault
{
    namespace
    {
        template <typename T> Result<T> Reject(ErrorCode code)
        {
            return Result<T>::Failure(Error::Builtin(code));
        }
    } // namespace

    JobService::JobService(Repository repository, SourceResolver sources, WallClock clock,
                           ScheduleResolver schedules)
        : repository_(std::move(repository)), sources_(std::move(sources)),
          clock_(std::move(clock)), schedules_(std::move(schedules))
    {
    }

    JobService::~JobService()
    {
        Stop();
    }

    std::chrono::sys_seconds JobService::Now() const
    {
        return clock_ ? clock_()
                      : std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    }

    Result<void> JobService::Start(AppContext& app)
    {
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                if (app_)
                {
                    return Reject<void>(ErrorCode::Conflict);
                }
                const auto recovered = repository_.RecoverJobs();
                if (!recovered)
                {
                    return recovered;
                }
                started_ = Now();
                observed_ = started_;
                owner_ = std::this_thread::get_id();
                app_ = &app;
                closing_ = false;
                const auto initialized = Detail::GuardResult(
                    [&]() -> Result<void>
                    {
                        const auto scheduled = ArmTimer();
                        if (!scheduled)
                        {
                            return scheduled;
                        }
                        worker_ = std::jthread(
                            [this]
                            {
                                Work();
                            });
                        return Result<void>::Success();
                    });
                if (!initialized)
                {
                    Stop();
                }
                return initialized;
            });
    }

    void JobService::Stop() noexcept
    {
        if (!app_)
        {
            return;
        }
        if (timer_)
        {
            (void)app_->CancelTimer(*timer_);
            timer_.reset();
        }
        if (cancellation_)
        {
            cancellation_->request_stop();
        }
        {
            const std::scoped_lock lock(mutex_);
            closing_ = true;
        }
        pending_.notify_all();
        // The worker borrows its prepared effect until the owner acknowledges it.
        // Service shutdown drains that handshake and the terminal slot before joining.
        while (!active_.empty())
        {
            {
                std::unique_lock lock(mutex_);
                pending_.wait(lock,
                              [&]
                              {
                                  return effect_ || terminal_.has_value();
                              });
            }
            const auto drained = PublishReady();
            if (!drained)
            {
                break;
            }
        }
        if (worker_.joinable())
        {
            worker_.join();
        }
        active_.clear();
        cancellation_.reset();
        app_ = nullptr;
    }

    Repository& JobService::Catalog() noexcept
    {
        return repository_;
    }

    Result<JobRecord> JobService::Submit(JobRequest request, std::optional<ResourceLease> resource,
                                         std::optional<ResourceLease> caller, std::string actor)
    {
        return Queue(std::move(request), std::move(resource), std::move(caller), std::move(actor),
                     {}, -1);
    }

    Result<JobRecord> JobService::Queue(JobRequest request, std::optional<ResourceLease> resource,
                                        std::optional<ResourceLease> caller, std::string actor,
                                        std::string_view schedule, std::int64_t day)
    {
        return Detail::GuardResult(
            [&]() -> Result<JobRecord>
            {
                if (!app_ || owner_ != std::this_thread::get_id() || closing_ || !active_.empty())
                {
                    return Reject<JobRecord>(ErrorCode::Conflict);
                }
                const auto* proof = caller ? &*caller : nullptr;
                if (bool(caller) != !actor.empty() || (proof && !repository_.AllowsCaller(*proof)))
                {
                    return Reject<JobRecord>(ErrorCode::NotFound);
                }
                if (request.kind == JobKind::Backup)
                {
                    const auto profile = repository_.GetProfile(request.subject);
                    if (!profile || !profile->enabled || !resource ||
                        !resource->Permits(profile->source, ResourcePurpose::Read) ||
                        !repository_.Allows(*resource, ResourcePurpose::Read, proof))
                    {
                        return Reject<JobRecord>(ErrorCode::NotFound);
                    }
                }
                if (request.kind == JobKind::Restore &&
                    (!resource ||
                     !repository_.Allows(*resource, ResourcePurpose::RestoreWrite, proof)))
                {
                    return Reject<JobRecord>(ErrorCode::NotFound);
                }

                std::stop_source stop;
                JobRecord response;
                response.request = request;
                response.actor = actor;
                response.id.reserve(34);
                active_.reserve(34);
                auto admitted =
                    repository_.Admit(std::move(request), schedule, day, std::move(actor));
                if (!admitted)
                {
                    return admitted;
                }
                auto job = std::move(admitted).TakeValue();
                active_ = job.id;
                response.id = job.id;
                latest_ = {};
                cancellation_.emplace(std::move(stop));
                {
                    const std::scoped_lock lock(mutex_);
                    request_.emplace(Request{std::move(job), std::move(resource), std::move(caller),
                                             cancellation_->get_token()});
                }
                pending_.notify_all();
                return Result<JobRecord>::Success(std::move(response));
            });
    }

    Result<void> JobService::Cancel(std::string_view id)
    {
        if (owner_ != std::this_thread::get_id() || active_ != id || !cancellation_)
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        cancellation_->request_stop();
        return Result<void>::Success();
    }

    Result<JobRecord> JobService::Status(std::string_view id) const
    {
        if (owner_ != std::this_thread::get_id())
        {
            return Reject<JobRecord>(ErrorCode::Conflict);
        }
        auto status = repository_.GetJob(id);
        if (status && active_ == id)
        {
            status->progress = latest_;
            if (cancellation_ && cancellation_->stop_requested())
            {
                status->status = JobStatus::Cancelling;
            }
        }
        return status;
    }

    Result<void> JobService::ArmTimer()
    {
        if (!sources_ && !schedules_)
        {
            return Result<void>::Success();
        }
        const auto scheduled = app_->ScheduleAt(app_->Now() + std::chrono::seconds(20),
                                                [this]() -> Result<void>
                                                {
                                                    timer_.reset();
                                                    const auto polled = PollSchedules(Now());
                                                    return polled ? ArmTimer() : polled;
                                                });
        if (!scheduled)
        {
            return Result<void>::Failure(scheduled.GetError());
        }
        timer_ = scheduled.Value();
        return Result<void>::Success();
    }

    Result<void> JobService::PollSchedules(std::chrono::sys_seconds now)
    {
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                if (!app_ || owner_ != std::this_thread::get_id())
                {
                    return Reject<void>(ErrorCode::Conflict);
                }
                if (!sources_ && !schedules_)
                {
                    return Result<void>::Success();
                }
                if (now < observed_)
                {
                    return Result<void>::Success();
                }
                observed_ = now;
                const auto due = repository_.Due(now, started_);
                if (!due)
                {
                    return Result<void>::Failure(due.GetError());
                }
                const auto day =
                    std::chrono::floor<std::chrono::days>(now).time_since_epoch().count();
                for (const auto& schedule : due.Value())
                {
                    auto [mark, inserted] = considered_.try_emplace(schedule.id, day);
                    if (!inserted && mark->second >= day)
                    {
                        continue;
                    }
                    mark->second = day;
                    if (!active_.empty())
                    {
                        continue;
                    }
                    const auto profile = repository_.GetProfile(schedule.profile);
                    if (!profile || !profile->enabled)
                    {
                        continue;
                    }
                    std::optional<ResourceLease> source;
                    std::optional<ResourceLease> caller;
                    if (schedules_)
                    {
                        auto scoped = schedules_(schedule, profile->source);
                        if (!scoped)
                        {
                            continue;
                        }
                        source.emplace(std::move(scoped->source));
                        caller = std::move(scoped->caller);
                    }
                    else
                    {
                        auto scoped = sources_(profile->source);
                        if (!scoped)
                        {
                            continue;
                        }
                        source.emplace(std::move(scoped).TakeValue());
                    }
                    const auto job =
                        Queue(JobRequest{JobKind::Backup, profile->id, {}, {}}, std::move(source),
                              std::move(caller), schedule.actor, schedule.id, day);
                    if (!job && job.GetError().Code() != ErrorCode::NotFound)
                    {
                        return Result<void>::Failure(job.GetError());
                    }
                }
                return Result<void>::Success();
            });
    }

    Result<void> JobService::PublishEffect(Delegate<Result<void>()> effect)
    {
        {
            const std::scoped_lock lock(mutex_);
            effect_ = std::move(effect);
        }
        pending_.notify_all();
        (void)app_->Wake();
        std::unique_lock lock(mutex_);
        pending_.wait(lock,
                      [&]
                      {
                          return acknowledgement_.has_value();
                      });
        auto reply = std::move(*acknowledgement_);
        acknowledgement_.reset();
        return reply;
    }

    void JobService::SendProgress(JobProgress progress)
    {
        {
            const std::scoped_lock lock(mutex_);
            progress_ = progress;
        }
        (void)app_->Wake();
    }

    Result<bool> JobService::PublishReady()
    {
        return Detail::GuardResult(
            [&]() -> Result<bool>
            {
                if (owner_ != std::this_thread::get_id())
                {
                    return Reject<bool>(ErrorCode::Conflict);
                }
                Delegate<Result<void>()> effect;
                std::optional<JobRecord> terminal;
                {
                    const std::scoped_lock lock(mutex_);
                    std::swap(effect, effect_);
                    if (progress_)
                    {
                        latest_ = *progress_;
                        progress_.reset();
                    }
                    terminal.swap(terminal_);
                }
                if (effect)
                {
                    auto acknowledged = Detail::GuardResult(
                        [&]
                        {
                            return effect();
                        });
                    {
                        const std::scoped_lock lock(mutex_);
                        acknowledgement_.emplace(std::move(acknowledged));
                    }
                    pending_.notify_all();
                }
                if (!terminal)
                {
                    return Result<bool>::Success(false);
                }
                terminal->progress.items = (std::max)(terminal->progress.items, latest_.items);
                terminal->progress.bytes = (std::max)(terminal->progress.bytes, latest_.bytes);
                const auto finished = repository_.Finish(std::move(*terminal));
                active_.clear();
                cancellation_.reset();
                return finished ? Result<bool>::Success(true)
                                : Result<bool>::Failure(finished.GetError());
            });
    }

    JobRecord JobService::Run(Request request)
    {
        auto& job = request.job;
        const auto run = Detail::GuardResult(
            [&]() -> Result<void>
            {
                std::stop_source cancellation;
                const auto onStop = [&]() noexcept
                {
                    cancellation.request_stop();
                };
                const std::stop_callback stopRequested(request.stop, onStop);
                const std::stop_callback revoked(
                    request.caller ? request.caller->Revocation() : std::stop_token{}, onStop);
                const Repository::Operation operation{cancellation.get_token(), job.id,
                                                      [this](Delegate<Result<void>()> effect)
                                                      {
                                                          return PublishEffect(std::move(effect));
                                                      },
                                                      [this](JobProgress progress)
                                                      {
                                                          SendProgress(progress);
                                                      },
                                                      request.caller ? &*request.caller : nullptr};
                if (!operation.Authorised())
                {
                    return Reject<void>(ErrorCode::Cancelled);
                }
                const auto& spec = job.request;
                switch (spec.kind)
                {
                case JobKind::Backup:
                {
                    auto result = repository_.BackupImpl(spec.subject, *request.resource,
                                                         repository_.Generation(), operation);
                    if (!result)
                    {
                        return Result<void>::Failure(result.GetError());
                    }
                    job.progress = {result->files + result->directories, result->logicalBytes};
                    job.resultId = std::move(result->id);
                    return Result<void>::Success();
                }
                case JobKind::Compare:
                {
                    const auto result =
                        repository_.CompareImpl(spec.subject, spec.target, operation);
                    if (!result)
                    {
                        return Result<void>::Failure(result.GetError());
                    }
                    const auto& summary = result->Summary();
                    job.resultId = summary.id;
                    job.progress = {summary.added + summary.modified + summary.removed, 0};
                    return Result<void>::Success();
                }
                case JobKind::Verify:
                {
                    const auto snapshot = repository_.LoadSnapshot(spec.subject);
                    if (!snapshot)
                    {
                        return Result<void>::Failure(snapshot.GetError());
                    }
                    auto verified = snapshot.Value()->Verify(operation.stop, operation.progress);
                    if (!verified)
                    {
                        return Result<void>::Failure(verified.GetError());
                    }
                    if (!operation.Authorised())
                    {
                        return Reject<void>(ErrorCode::Cancelled);
                    }
                    job.integrity = verified->issue;
                    job.progress = {verified->objects, verified->bytes};
                    return verified->issue == IntegrityIssue::None
                               ? Result<void>::Success()
                               : Reject<void>(ErrorCode::IoError);
                }
                case JobKind::Restore:
                {
                    auto restored = repository_.RestoreImpl(spec.subject, spec.selection,
                                                            *request.resource, operation);
                    if (!restored)
                    {
                        return Result<void>::Failure(restored.GetError());
                    }
                    job.resultId = std::move(restored->id);
                    return restored->error ? Reject<void>(*restored->error)
                                           : Result<void>::Success();
                }
                }
                return Reject<void>(ErrorCode::InvalidArguments);
            });
        if (run)
        {
            job.status = JobStatus::Succeeded;
        }
        else
        {
            job.error = run.GetError().Code();
            job.status =
                *job.error == ErrorCode::Cancelled ? JobStatus::Cancelled : JobStatus::Failed;
        }
        return std::move(job);
    }

    void JobService::Work()
    {
        for (;;)
        {
            std::unique_lock lock(mutex_);
            pending_.wait(lock,
                          [&]
                          {
                              return request_.has_value() || closing_;
                          });
            if (!request_)
            {
                return;
            }
            auto request = std::move(*request_);
            request_.reset();
            lock.unlock();
            auto outcome = Run(std::move(request));
            lock.lock();
            terminal_.emplace(std::move(outcome));
            lock.unlock();
            pending_.notify_all();
            (void)app_->Wake();
        }
    }
} // namespace Parity::Vault
