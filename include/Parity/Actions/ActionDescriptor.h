#ifndef PARITY_ACTIONS_ACTION_DESCRIPTOR_H
#define PARITY_ACTIONS_ACTION_DESCRIPTOR_H

#include <Parity/Actions/ActionId.h>
#include <Parity/Actions/InvocationContext.h>
#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace Parity
{
    enum class ActionRisk
    {
        Unspecified,
        Read,
        MutateReversible,
        MutateDestructive,
        ExternalEffect,
    };

    enum class ActionValueKind
    {
        Invalid,
        Void,
        Bool,
        Int8,
        UInt8,
        Int16,
        UInt16,
        Int32,
        UInt32,
        Int64,
        UInt64,
        Float32,
        Float64,
        Utf8String,
        Path,
        Enum,
        Optional,
        List,
        Record,
    };

    // Enum names are symbolic values. Record names pair with their types in declaration order.
    // Lists and optionals have one child type. Other kinds have no children.
    struct ActionTypeSchema
    {
        ActionValueKind kind = ActionValueKind::Invalid;
        std::string typeId{};
        std::vector<std::string> names{};
        std::vector<ActionTypeSchema> children{};

        [[nodiscard]] bool operator==(const ActionTypeSchema&) const = default;
    };

    using ActionNumber = std::variant<std::int64_t, std::uint64_t, double>;

    struct ActionNumericRange
    {
        ActionNumber minimum;
        ActionNumber maximum;

        [[nodiscard]] bool operator==(const ActionNumericRange&) const = default;
    };

    struct ActionArgumentSchema
    {
        std::string name;
        ActionValueKind kind = ActionValueKind::Invalid;
        std::optional<ActionTypeSchema> typeDetails = std::nullopt;
        std::optional<ActionNumericRange> range = std::nullopt;

        [[nodiscard]] bool operator==(const ActionArgumentSchema&) const = default;
    };

    enum class ActionSemanticKind
    {
        None,
        FileOpen,
        SetNumber,
        SetBool,
        SetEnum,
        Select,
        Query,
    };

    struct ActionSemantics
    {
        static constexpr std::size_t MaxFileExtensions = 16;
        static constexpr std::size_t MaxFileExtensionBytes = 16;

        ActionSemanticKind kind = ActionSemanticKind::None;
        std::vector<std::string> fileExtensions{};

        [[nodiscard]] bool operator==(const ActionSemantics&) const = default;
    };

    // Registration takes ownership and fixes this schema for the lifetime of that registration.
    // A descriptor revision is independent of the domain revision in InvocationContext.
    struct ActionDescriptor
    {
        ActionId id;
        std::uint32_t schemaRevision = 0;
        std::string description;
        std::vector<ActionArgumentSchema> arguments;
        ActionValueKind result = ActionValueKind::Invalid;
        ActionRisk risk = ActionRisk::Unspecified;
        std::optional<ActionTypeSchema> resultDetails = std::nullopt;
        ActionSemantics semantics{};

        [[nodiscard]] bool operator==(const ActionDescriptor&) const = default;
    };

    namespace Detail
    {
        [[nodiscard]] inline bool SameActionSchema(const ActionDescriptor& left,
                                                   const ActionDescriptor& right)
        {
            return left.arguments == right.arguments && left.result == right.result &&
                   left.resultDetails == right.resultDetails && left.semantics == right.semantics;
        }
    } // namespace Detail

    // Both advisory queries and dispatcher execution evaluate availability on the owner thread.
    using ActionAvailability = Delegate<Result<void>(const InvocationContext&)>;
    using ActionRevision = Delegate<Result<std::uint64_t>()>;
} // namespace Parity

#endif
