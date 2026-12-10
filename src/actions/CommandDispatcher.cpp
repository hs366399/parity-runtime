#include <Parity/Actions/CommandDispatcher.h>
#include <Parity/Core/Detail/OwnerThread.h>

#include <stdexcept>

namespace Parity
{
    std::size_t CommandDispatcher::PendingCount() noexcept
    {
        const std::lock_guard lock(mutex_);
        return size_;
    }

    Result<std::unique_ptr<CommandDispatcher>> CommandDispatcher::Create(WakeHook wake,
                                                                         std::size_t capacity)
    {
        using Creation = Result<std::unique_ptr<CommandDispatcher>>;
        if (!wake || capacity == 0)
        {
            return Creation::Failure(
                {ErrorCode::InvalidArguments, "Missing wake hook or capacity", {}});
        }
        try
        {
            return Creation::Success(std::unique_ptr<CommandDispatcher>(
                new CommandDispatcher(std::move(wake), capacity)));
        }
        catch (const std::length_error&)
        {
            return Creation::Failure(
                Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::CommandCapacityExceeded));
        }
        catch (const std::bad_alloc&)
        {
            return Creation::Failure({ErrorCode::Unavailable, {}, {}});
        }
    }

    CommandDispatcher::CommandDispatcher(WakeHook wake, std::size_t capacity)
        : wake_(std::move(wake)), owner_(std::this_thread::get_id()), ring_(capacity)
    {
    }

    CommandDispatcher::~CommandDispatcher()
    {
        PARITY_ASSERT(owner_ == std::this_thread::get_id() && !executing_);
        Close();
    }

    std::optional<Error> CommandDispatcher::BeginExecution(bool requireEmpty)
    {
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread);
        }
        std::unique_lock lock(mutex_);
        if (executing_)
        {
            return Error::Builtin(ErrorCode::Conflict, ErrorReason::NestedCall);
        }
        if (requireEmpty && size_ != 0)
        {
            return Error::Builtin(ErrorCode::Conflict, ErrorReason::Busy);
        }
        if (closed_)
        {
            lock.unlock();
            return QueueError(QueueStatus::Closed);
        }
        executing_ = true;
        return std::nullopt;
    }

    Error CommandDispatcher::QueueError(QueueStatus status) noexcept
    {
        return Error::Builtin(ErrorCode::Unavailable, status == QueueStatus::Closed
                                                          ? ErrorReason::DispatcherClosed
                                                          : ErrorReason::QueueFull);
    }

    CommandDispatcher::QueueStatus CommandDispatcher::CapacityLocked() const noexcept
    {
        if (closed_)
        {
            return QueueStatus::Closed;
        }
        return size_ == ring_.size() ? QueueStatus::Full : QueueStatus::Available;
    }

    CommandDispatcher::QueueStatus CommandDispatcher::CheckCapacity()
    {
        const std::lock_guard lock(mutex_);
        return CapacityLocked();
    }

    CommandDispatcher::QueueStatus
    CommandDispatcher::Enqueue(const std::shared_ptr<Command>& command)
    {
        const std::lock_guard lock(mutex_);
        if (const auto status = CapacityLocked(); status != QueueStatus::Available)
        {
            return status;
        }
        ring_[(head_ + size_) % ring_.size()] = command;
        ++size_;
        return QueueStatus::Available;
    }

    Result<void> CommandDispatcher::Admit(const std::shared_ptr<Command>& command)
    {
        if (const auto status = Enqueue(command); status != QueueStatus::Available)
        {
            return Result<void>::Failure(QueueError(status));
        }
        const auto signaled = Signal();
        if (const auto* error = signaled.TryError(); error && Withdraw(command))
        {
            return Result<void>::Failure(*error);
        }
        return Result<void>::Success();
    }

    Result<void> CommandDispatcher::Signal() const
    {
        return Detail::GuardResult(wake_);
    }

    bool CommandDispatcher::Withdraw(const std::shared_ptr<Command>& command)
    {
        const std::lock_guard lock(mutex_);
        for (std::size_t i = 0; i < size_; ++i)
        {
            const auto position = (head_ + i) % ring_.size();
            if (ring_[position] != command)
            {
                continue;
            }

            // The producer retains this command. Removing its ring reference cannot destroy it.
            ring_[position].reset();
            for (std::size_t next = i + 1; next < size_; ++next)
            {
                ring_[(head_ + next - 1) % ring_.size()] =
                    std::move(ring_[(head_ + next) % ring_.size()]);
            }
            --size_;
            return true;
        }
        return false;
    }

    Result<CommandDrain> CommandDispatcher::Drain(std::size_t budget)
    {
        return Drain(budget, {});
    }

    Result<CommandDrain> CommandDispatcher::Drain(std::size_t budget,
                                                  const Delegate<bool()>& stopRequested)
    {
        if (auto error = BeginExecution(false))
        {
            return Result<CommandDrain>::Failure(std::move(*error));
        }
        const ExecutionScope execution{executing_};
        if (budget == 0)
        {
            return Result<CommandDrain>::Failure({ErrorCode::InvalidArguments, {}, {}});
        }
        std::size_t processed = 0;
        for (; processed < budget && !(stopRequested && stopRequested()); ++processed)
        {
            std::shared_ptr<Command> command;
            {
                const std::lock_guard lock(mutex_);
                if (size_ == 0)
                {
                    return Result<CommandDrain>::Success(CommandDrain{processed, false});
                }
                command = std::move(ring_[head_]);
                head_ = (head_ + 1) % ring_.size();
                --size_;
            }
            command->Execute();
        }
        const std::lock_guard lock(mutex_);
        return Result<CommandDrain>::Success(CommandDrain{processed, size_ != 0});
    }

    Result<void> CommandDispatcher::Shutdown()
    {
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Result<void>::Failure(
                Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        Close();
        return Result<void>::Success();
    }

    void CommandDispatcher::Close()
    {
        std::vector<std::shared_ptr<Command>> pending;
        std::size_t head;
        std::size_t count;
        {
            const std::lock_guard lock(mutex_);
            if (closed_)
            {
                return;
            }
            closed_ = true;
            pending.swap(ring_);
            head = head_;
            count = std::exchange(size_, 0);
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            pending[(head + i) % pending.size()]->Cancel();
        }
    }
} // namespace Parity
