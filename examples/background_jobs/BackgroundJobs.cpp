#include "BackgroundJobs.h"

#include <limits>
#include <utility>

namespace Parity::Examples
{
    BackgroundJobs::BackgroundJobs(Property<JobStatus> status,
                                   Delegate<void(std::stop_token)> afterBatch)
        : status_(std::move(status)), afterBatch_(std::move(afterBatch))
    {
    }

    BackgroundJobs::~BackgroundJobs()
    {
        Stop();
    }

    Result<void> BackgroundJobs::Start(AppContext& app)
    {
        if (accepting_ || stopping_)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Conflict));
        }
        return Detail::GuardResult(
            [&]
            {
                worker_ = std::jthread(
                    [this, &app]
                    {
                        Work(app);
                    });
                accepting_ = true;
                return Result<void>::Success();
            });
    }

    void BackgroundJobs::Stop() noexcept
    {
        if (stopping_)
        {
            return;
        }
        accepting_ = false;
        if (active_)
        {
            active_->cancellation.request_stop();
        }
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
            pending_.reset();
        }
        requested_.notify_one();
        if (worker_.joinable())
        {
            worker_.join();
        }
        if (active_)
        {
            active_->status.phase = JobPhase::Cancelled;
            lastTerminal_ = active_->status;
            active_.reset();
        }
    }

    Result<JobId> BackgroundJobs::StartJob(std::uint64_t batches)
    {
        constexpr auto maxRevision = (std::numeric_limits<std::uint64_t>::max)();
        // Reserve a revision for admission, cancellation and terminal publication.
        if (!accepting_ || nextId_ == 0 || revision_ > maxRevision - 3)
        {
            return Result<JobId>::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
        if (active_)
        {
            return Result<JobId>::Failure({ErrorCode::Conflict, "A job is active", {}});
        }
        if (batches == 0 || batches > MaxBatches)
        {
            return Result<JobId>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }
        const auto id = nextId_++;
        return Detail::GuardResult(
            [&]() -> Result<JobId>
            {
                ActiveJob job{{.id = id, .total = batches}, std::stop_source{}};
                {
                    const std::lock_guard lock(mutex_);
                    const auto published = SetStatus(job.status);
                    if (const auto* error = published.TryError())
                    {
                        return Result<JobId>::Failure(*error);
                    }
                    pending_.emplace(Request{id, batches, job.cancellation.get_token()});
                    active_.emplace(std::move(job));
                    ++revision_;
                }
                requested_.notify_one();
                return Result<JobId>::Success(id);
            });
    }

    Result<JobStatus> BackgroundJobs::Status(JobId id) const
    {
        if (active_ && active_->status.id == id)
        {
            return Result<JobStatus>::Success(active_->status);
        }
        if (lastTerminal_ && lastTerminal_->id == id)
        {
            return Result<JobStatus>::Success(*lastTerminal_);
        }
        return Result<JobStatus>::Failure(Error::Builtin(ErrorCode::NotFound));
    }

    Result<void> BackgroundJobs::Cancel(JobId id)
    {
        if (!active_ || active_->status.id != id)
        {
            const auto code = lastTerminal_ && lastTerminal_->id == id ? ErrorCode::Conflict
                                                                       : ErrorCode::NotFound;
            return Result<void>::Failure(Error::Builtin(code));
        }
        if (active_->status.phase == JobPhase::Cancelling)
        {
            return Result<void>::Success();
        }
        auto next = active_->status;
        next.phase = JobPhase::Cancelling;
        const auto published = SetStatus(next);
        if (published)
        {
            active_->status = next;
            ++revision_;
            active_->cancellation.request_stop();
        }
        return published;
    }

    PropertyBinding<JobStatus> BackgroundJobs::Observe() const noexcept
    {
        return status_.ReadOnly();
    }

    Result<void> BackgroundJobs::SetStatus(const JobStatus& next)
    {
        const auto written = status_.Set(next);
        if (const auto* error = written.TryError())
        {
            return Result<void>::Failure(*error);
        }
        return Result<void>::Success();
    }

    Result<bool> BackgroundJobs::PublishReady()
    {
        if (!active_)
        {
            return Result<bool>::Success(false);
        }
        std::optional<JobStatus> finished;
        {
            const std::lock_guard lock(mutex_);
            finished = terminal_;
        }
        const auto progress = progress_.TryTake();
        if (const auto* error = progress.TryError())
        {
            return Result<bool>::Failure(*error);
        }
        auto& current = active_->status;
        const bool terminal = finished && finished->id == current.id;
        auto next = terminal ? *finished : current;
        if (terminal && current.phase == JobPhase::Cancelling)
        {
            next.phase = JobPhase::Cancelled;
            next.checksum = 0;
        }
        if (!terminal)
        {
            const auto& sample = *progress;
            if (!sample || sample->value->id != current.id ||
                sample->value->completed <= current.completed)
            {
                return Result<bool>::Success(false);
            }
            next.completed = sample->value->completed;
        }
        const auto published = SetStatus(next);
        if (const auto* error = published.TryError())
        {
            return Result<bool>::Failure(*error);
        }
        if (terminal)
        {
            const std::lock_guard lock(mutex_);
            terminal_.reset();
            lastTerminal_ = next;
            ++revision_;
            active_.reset();
        }
        else
        {
            current = next;
        }
        return Result<bool>::Success(terminal);
    }

    void BackgroundJobs::Work(AppContext& app)
    {
        for (;;)
        {
            std::unique_lock lock(mutex_);
            requested_.wait(lock,
                            [this]
                            {
                                return stopping_ || pending_.has_value();
                            });
            if (stopping_)
            {
                return;
            }
            const auto request = std::exchange(pending_, std::nullopt);
            lock.unlock();
            Compute(app, *request);
        }
    }

    void BackgroundJobs::Compute(AppContext& app, const Request& request) noexcept
    {
        constexpr std::uint64_t batchSize = 32768;
        JobStatus output{.id = request.id, .total = request.batches, .phase = JobPhase::Succeeded};
        std::uint64_t checksum = 0;
        for (std::uint64_t batch = 0; batch < request.batches; ++batch)
        {
            if (request.cancellation.stop_requested())
            {
                output.phase = JobPhase::Cancelled;
                break;
            }
            // Sum a bounded, deterministic synthetic input in slices.
            for (auto index = batch * batchSize; index != (batch + 1) * batchSize; ++index)
            {
                checksum += (index + 1) * (index % 97 + 1);
            }
            ++output.completed;
            const auto announced = Detail::GuardResult(
                [&]
                {
                    const auto published = progress_.Publish(
                        std::make_shared<const Progress>(Progress{request.id, output.completed}),
                        StateClock::now());
                    if (!published)
                    {
                        return Result<void>::Failure(published.GetError());
                    }
                    const auto awake = app.Wake();
                    if (awake && afterBatch_)
                    {
                        afterBatch_(request.cancellation);
                    }
                    return awake;
                });
            if (!announced)
            {
                output.phase = JobPhase::Failed;
                break;
            }
        }
        if (output.phase == JobPhase::Succeeded)
        {
            output.checksum = checksum;
        }
        {
            const std::lock_guard lock(mutex_);
            terminal_.emplace(output);
        }
        (void)Detail::GuardResult(
            [&]
            {
                return app.Wake();
            });
    }
} // namespace Parity::Examples
