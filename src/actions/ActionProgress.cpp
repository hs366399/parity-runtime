#include <Parity/Actions/InvocationContext.h>

#include <thread>
#include <utility>

namespace Parity
{
    struct Detail::ProgressState
    {
        const std::thread::id owner = std::this_thread::get_id();
        std::string id;
        std::uint64_t completed = 0;
        std::uint64_t total = 0;
        bool delivering = false;
        bool active = true;
    };

    ActionProgress::ActionProgress(Observer observer)
    {
        if (observer)
        {
            observer_ = std::make_shared<const Observer>(std::move(observer));
        }
    }

    Detail::ProgressDispatch::ProgressDispatch(const InvocationContext& original)
        : context(original), state(std::make_shared<ProgressState>())
    {
        state->id = original.invocationId;
        context.progress.running_ = state;
    }

    Detail::ProgressDispatch::~ProgressDispatch()
    {
        state->active = false;
    }

    bool ActionProgress::Report(std::uint64_t completed, std::uint64_t total) const noexcept
    {
        const auto state = running_.lock();
        if (!observer_ || !state || state->owner != std::this_thread::get_id() || !state->active ||
            state->delivering || total == 0 || completed > total ||
            (state->total != 0 && (state->total != total || state->completed >= completed)))
        {
            return false;
        }
        state->total = total;
        state->completed = completed;
        state->delivering = true;
        try
        {
            (*observer_)({state->id, completed, total});
        }
        catch (...)
        {
            // Progress delivery cannot change the command's result.
        }
        state->delivering = false;
        return true;
    }
} // namespace Parity
