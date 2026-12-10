#ifndef PARITY_ACTIONS_ACTION_QUERY_H
#define PARITY_ACTIONS_ACTION_QUERY_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Actions/ActionId.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Parity
{
    class ActionRegistry;

    namespace Detail
    {
        struct ActionRegistryState;
    }

    struct ActionQuery
    {
        static constexpr std::size_t DefaultLimit = 32;
        static constexpr std::size_t MaximumLimit = 64;

        std::string_view idPrefix;
        std::optional<ActionRisk> risk;
        std::size_t limit = DefaultLimit;
    };

    class ActionQueryCursor final
    {
    private:
        friend class ActionRegistry;

        ActionQueryCursor(std::weak_ptr<Detail::ActionRegistryState> state, std::uint64_t revision,
                          const ActionQuery& query, const ActionId& last)
            : state_(std::move(state)), revision_(revision), idPrefix_(query.idPrefix),
              risk_(query.risk), last_(last)
        {
        }

        std::weak_ptr<Detail::ActionRegistryState> state_;
        std::uint64_t revision_;
        std::string idPrefix_;
        std::optional<ActionRisk> risk_;
        ActionId last_;
    };

    struct ActionQueryPage
    {
        std::vector<ActionDescriptor> actions;
        // Number of matching described actions across all pages at this catalog revision.
        std::size_t totalMatches = 0;
        std::uint64_t catalogRevision = 0;
        std::optional<ActionQueryCursor> next;
    };
} // namespace Parity

#endif
