#ifndef PARITY_ACTIONS_INVOCATION_LEDGER_H
#define PARITY_ACTIONS_INVOCATION_LEDGER_H

#include <Parity/Actions/ActionId.h>
#include <Parity/Actions/Export.h>
#include <Parity/Core/Result.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

namespace Parity
{
    namespace Detail
    {
        struct InvocationLedgerState;
    }

    // Successful values hold canonical outcome bytes supplied by the caller.
    using InvocationOutcome = Result<std::string>;
    using InvocationReplay = std::shared_ptr<const InvocationOutcome>;

    class InvocationLedger;

    class InvocationClaim final
    {
    public:
        InvocationClaim(InvocationClaim&&) noexcept = default;
        InvocationClaim& operator=(InvocationClaim&&) = delete;
        PARITY_ACTIONS_API ~InvocationClaim();

        // Returns the retained outcome, or an empty pointer after this claim has been consumed.
        // Loss of an uncompleted claim seals it as outcome_unavailable.
        [[nodiscard]] PARITY_ACTIONS_API InvocationReplay
        Complete(const InvocationOutcome& outcome) noexcept;

    private:
        friend class InvocationLedger;

        InvocationClaim(std::shared_ptr<Detail::InvocationLedgerState> state,
                        std::size_t slot) noexcept;
        void Publish(InvocationReplay outcome) noexcept;

        std::shared_ptr<Detail::InvocationLedgerState> state_;
        std::size_t slot_;
    };

    using InvocationAdmission = std::variant<InvocationClaim, InvocationReplay>;

    class InvocationLedger final
    {
    public:
        using Clock = std::chrono::steady_clock;
        using ClockSource = Clock::time_point (*)() noexcept;

        static constexpr std::size_t Capacity = 256;
        static constexpr std::size_t IdentifierBytes = 128;
        static constexpr std::size_t ArgumentBytes = 4096;
        static constexpr std::size_t OutcomeBytes = 4096;
        static constexpr std::chrono::seconds Retention{60};

        // Construction allocates the bounded state. A custom clock must be thread-safe.
        explicit PARITY_ACTIONS_API InvocationLedger(ClockSource now = &Clock::now);
        PARITY_ACTIONS_API ~InvocationLedger();
        InvocationLedger(const InvocationLedger&) = delete;
        InvocationLedger& operator=(const InvocationLedger&) = delete;

        // Authenticate and authorize each request before using this API, including replay.
        // Quiesce calls before destroying the ledger. Individual claims may outlive it.
        [[nodiscard]] PARITY_ACTIONS_API Result<InvocationAdmission>
        Admit(std::string_view principal, std::string_view invocationId, const ActionId& action,
              std::string_view canonicalArguments);

        // Stop admission and replay, while allowing outstanding claims to finish.
        PARITY_ACTIONS_API void Close() noexcept;

    private:
        const std::shared_ptr<Detail::InvocationLedgerState> state_;
    };
} // namespace Parity

#endif
