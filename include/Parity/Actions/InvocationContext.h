#ifndef PARITY_ACTIONS_INVOCATION_CONTEXT_H
#define PARITY_ACTIONS_INVOCATION_CONTEXT_H

#include <Parity/Actions/Export.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace Parity
{
    class ActionAuthority;
    namespace Detail
    {
        struct ProgressDispatch;
        struct ProgressState;
    } // namespace Detail

    struct ActionProgressUpdate
    {
        std::string_view invocationId;
        std::uint64_t completed;
        std::uint64_t total;
    };

    class ActionProgress final
    {
    public:
        using Observer = std::function<void(const ActionProgressUpdate&)>;
        ActionProgress() noexcept = default;
        explicit PARITY_ACTIONS_API ActionProgress(Observer observer);
        [[nodiscard]] bool Observed() const noexcept
        {
            return static_cast<bool>(observer_);
        }

        // A handler can report strictly increasing completion against a fixed nonzero total.
        // The observer runs synchronously on the dispatch owner, only during handler execution.
        [[nodiscard]] PARITY_ACTIONS_API bool Report(std::uint64_t completed,
                                                     std::uint64_t total) const noexcept;

    private:
        friend struct Detail::ProgressDispatch;
        std::shared_ptr<const Observer> observer_;
        std::weak_ptr<Detail::ProgressState> running_;
    };

    // An identity issued by one application registry. Copying it does not freeze its grants.
    class ActionPrincipal final
    {
    public:
        ActionPrincipal() noexcept = default;
        [[nodiscard]] bool operator==(const ActionPrincipal&) const noexcept = default;
        // May be checked by a worker that owns a copy of the principal.
        [[nodiscard]] PARITY_ACTIONS_API bool IsActive() const noexcept;

    private:
        friend class ActionAuthority;
        struct Proof;
        std::shared_ptr<Proof> proof_;
    };

    enum class InvocationOrigin
    {
        Programmatic,
        Human,
        Agent,
    };

    struct InvocationContext
    {
        std::string invocationId;
        InvocationOrigin origin = InvocationOrigin::Programmatic;
        std::optional<std::chrono::steady_clock::time_point> deadline;
        std::optional<std::uint64_t> expectedRevision;
        std::optional<std::string> principalId = std::nullopt;
        ActionPrincipal principal = {};
        ActionProgress progress = {};
    };

    namespace Detail
    {
        struct ProgressDispatch
        {
            explicit PARITY_ACTIONS_API ProgressDispatch(const InvocationContext& original);
            PARITY_ACTIONS_API ~ProgressDispatch();
            ProgressDispatch(const ProgressDispatch&) = delete;
            ProgressDispatch& operator=(const ProgressDispatch&) = delete;
            InvocationContext context;
            std::shared_ptr<ProgressState> state;
        };
    } // namespace Detail
} // namespace Parity

#endif
