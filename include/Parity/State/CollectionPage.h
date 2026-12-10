#ifndef PARITY_STATE_COLLECTION_PAGE_H
#define PARITY_STATE_COLLECTION_PAGE_H

#include <Parity/State/Property.h>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace Parity
{
    struct CollectionPageRequest
    {
        static constexpr std::uint32_t DefaultLimit = 32;
        static constexpr std::uint32_t MaxLimit = 64;

        std::uint64_t offset = 0;
        std::uint32_t limit = DefaultLimit;
        std::optional<std::uint64_t> expectedRevision;
    };

    template <typename T> struct CollectionPage
    {
        std::uint64_t revision;
        std::uint64_t total;
        std::uint64_t offset;
        std::vector<StateEntity<T>> items;
    };

    // Use the same snapshot-derived filter for every page in a revision-checked sequence.
    template <std::copy_constructible T, typename Filter>
        requires std::predicate<Filter&, const StateEntity<T>&>
    [[nodiscard]] Result<CollectionPage<T>> PageCollection(const CollectionSnapshot<T>& snapshot,
                                                           const CollectionPageRequest& request,
                                                           Filter&& matches)
    {
        using Out = Result<CollectionPage<T>>;
        if (request.limit == 0 || request.limit > CollectionPageRequest::MaxLimit)
        {
            return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }
        return Detail::GuardResult(
            [&]
            {
                if (request.expectedRevision && request.expectedRevision != snapshot.Revision())
                {
                    return Out::Failure(
                        {ErrorCode::Conflict, "Domain revision changed", {}, "stale_revision"});
                }

                CollectionPage<T> page{snapshot.Revision(), 0, request.offset, {}};
                const auto& source = snapshot.Value();
                for (const auto& entity : source)
                {
                    if (!std::invoke(matches, entity))
                    {
                        continue;
                    }
                    if (page.total >= request.offset && page.items.size() < request.limit)
                    {
                        if (page.items.empty())
                        {
                            page.items.reserve(std::min<std::size_t>(request.limit, source.size()));
                        }
                        page.items.push_back(entity);
                    }
                    ++page.total;
                }
                return Out::Success(std::move(page));
            });
    }

    template <std::copy_constructible T>
    [[nodiscard]] Result<CollectionPage<T>>
    PageCollection(const CollectionSnapshot<T>& snapshot, const CollectionPageRequest& request = {})
    {
        return PageCollection(snapshot, request,
                              [](const StateEntity<T>&)
                              {
                                  return true;
                              });
    }
} // namespace Parity

#endif
