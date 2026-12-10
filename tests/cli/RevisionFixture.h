#ifndef PARITY_TEST_REVISION_FIXTURE_H
#define PARITY_TEST_REVISION_FIXTURE_H

#include <Parity/Actions/ActionBindings.h>

#include <charconv>
#include <limits>
#include <tuple>

namespace Parity::Testing
{
    struct RevisionSnapshot
    {
        std::uint64_t value;
        std::string revision;
    };
} // namespace Parity::Testing

namespace Parity
{
    template <> struct ActionRecordTraits<Testing::RevisionSnapshot>
    {
        using Record = Testing::RevisionSnapshot;
        static constexpr std::string_view Id = "fixture.revision.snapshot";
        static constexpr auto Fields = std::tuple{ActionMember{"value", &Record::value},
                                                  ActionMember{"revision", &Record::revision}};
    };
} // namespace Parity

namespace Parity::Testing
{
    class RevisionFixture final
    {
    public:
        static constexpr std::uint64_t Initial = 9007199254740993ULL;

        RevisionSnapshot Read() const
        {
            return {revision_ - Initial, std::to_string(revision_)};
        }

        [[nodiscard]] std::uint64_t Revision() const noexcept
        {
            return revision_;
        }

        Result<RevisionSnapshot> Advance(std::string expected)
        {
            if (expected.empty() || expected.size() > 20 ||
                (expected.size() > 1 && expected.front() == '0'))
            {
                return Result<RevisionSnapshot>::Failure(
                    Error::Builtin(ErrorCode::InvalidArguments));
            }
            std::uint64_t parsed = 0;
            const auto end = expected.data() + expected.size();
            const auto token = std::from_chars(expected.data(), end, parsed);
            if (token.ec != std::errc{} || token.ptr != end)
            {
                return Result<RevisionSnapshot>::Failure(
                    Error::Builtin(ErrorCode::InvalidArguments));
            }
            if (parsed != revision_)
            {
                return Result<RevisionSnapshot>::Failure(
                    {ErrorCode::Conflict, "Domain revision changed", {}, "stale_revision"});
            }
            if (revision_ == (std::numeric_limits<std::uint64_t>::max)())
            {
                return Result<RevisionSnapshot>::Failure(Error::Builtin(ErrorCode::Unavailable));
            }
            const auto next = revision_ + 1;
            auto outcome = Result<RevisionSnapshot>::Success(
                RevisionSnapshot{next - Initial, std::to_string(next)});
            revision_ = next;
            return outcome;
        }

    private:
        std::uint64_t revision_ = Initial;
    };

    using AdvanceRevision = RevisionSnapshot(std::string);
    inline constexpr auto revisionBindings = MakeActionBindings(
        BindAction(
            ActionDefinition<RevisionSnapshot()>{"revision.snapshot",
                                                 "Read the value and its exact decimal revision",
                                                 ActionRisk::Read,
                                                 {},
                                                 {ActionSemanticKind::Query}},
            [](const RevisionFixture& fixture)
            {
                return Result<RevisionSnapshot>::Success(fixture.Read());
            }),
        BindAction(
            ActionDefinition<AdvanceRevision>{"revision.advance",
                                              "Advance with the exact current decimal revision",
                                              ActionRisk::MutateReversible,
                                              {ActionParameter{"expectedRevision"}}},
            &RevisionFixture::Advance,
            [](const RevisionFixture& fixture)
            {
                return ActionBindingOptions<AdvanceRevision>{
                    {},
                    {},
                    [&fixture]
                    {
                        return Result<std::uint64_t>::Success(fixture.Revision());
                    }};
            }));
} // namespace Parity::Testing

#endif
