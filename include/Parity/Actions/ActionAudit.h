#ifndef PARITY_ACTIONS_ACTION_AUDIT_H
#define PARITY_ACTIONS_ACTION_AUDIT_H

#include <Parity/Actions/ActionAuthority.h>

#include <array>
#include <chrono>
#include <stop_token>
#include <utility>

namespace Parity
{
    struct ActionAuditRecord
    {
        std::chrono::system_clock::time_point timestamp;
        InvocationOrigin origin;
        std::optional<ErrorCode> error;
        std::array<char, ActionAuthority::MaxIdentityBytes + 1> invocationId{};
        std::array<char, ActionAuthority::MaxIdentityBytes + 1> principalId{};
        std::array<char, ActionId::MaxLength + 1> actionId{};
    };

    struct ActionAuditSnapshot
    {
        std::vector<ActionAuditRecord> records;
        std::uint64_t overwritten;
    };

    namespace Detail
    {
        struct ActionAuditTag;
    }

    // The registry owner reads terminal outcomes in publication order.
    class ActionAudit final
    {
    public:
        static constexpr std::size_t Capacity = 256;
        ActionAudit(const ActionAudit&) = delete;
        ActionAudit& operator=(const ActionAudit&) = delete;
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionAuditSnapshot> Read() const;

    private:
        friend class ActionRegistry;
        friend struct Detail::ActionAuditTag;
        ActionAudit() = default;
        void Append(const InvocationContext& context, std::string_view action,
                    std::string_view principal, std::optional<ErrorCode> error) noexcept;

        const std::thread::id owner_ = std::this_thread::get_id();
        std::array<ActionAuditRecord, Capacity> records_{};
        std::size_t first_ = 0;
        std::size_t count_ = 0;
        std::uint64_t overwritten_ = 0;
    };

    namespace Detail
    {
        // Metadata survives action retirement without extending the callback or service lifetime.
        struct ActionAuditTag
        {
            const std::shared_ptr<ActionAudit> audit;
            const std::weak_ptr<ActionAuthority> authority;
            const ActionId id;

            PARITY_ACTIONS_API void Record(const InvocationContext& context,
                                           std::optional<ErrorCode> error) const noexcept;
        };

        template <typename Function> struct AuditedAction
        {
            std::shared_ptr<const ActionAuditTag> audit;
            Function callback;

            auto operator()(const InvocationContext& context, std::stop_token stop)
            {
                return callback(context, std::move(stop));
            }

            [[nodiscard]] bool HasAudit() const noexcept
            {
                return static_cast<bool>(audit);
            }

            void RecordTerminal(const InvocationContext& context,
                                std::optional<ErrorCode> error) const noexcept
            {
                if (audit)
                {
                    audit->Record(context, error);
                }
            }
        };
    } // namespace Detail
} // namespace Parity

#endif
