#include <Parity/Actions/ActionDefinition.h>

#include "Provider.h"
#include <array>
#include <filesystem>
#include <limits>
#include <optional>
#include <tuple>

namespace BakerFixture
{
    enum class Mode
    {
        Fast,
        Thorough,
    };

    struct Selection
    {
        Mode mode{};
        std::optional<std::filesystem::path> current;
        std::vector<std::filesystem::path> paths;
    };
} // namespace BakerFixture

namespace Parity
{
    template <> struct ActionEnumTraits<BakerFixture::Mode>
    {
        static constexpr std::string_view Id = "fixture.mode";
        static constexpr std::array Symbols{
            ActionEnumSymbol{"fast", BakerFixture::Mode::Fast},
            ActionEnumSymbol{"thorough", BakerFixture::Mode::Thorough}};
    };

    template <> struct ActionRecordTraits<BakerFixture::Selection>
    {
        static constexpr std::string_view Id = "fixture.selection";
        static constexpr auto Fields = std::tuple{
            ActionMember{"mode", &BakerFixture::Selection::mode},
            ActionMember{"current", &BakerFixture::Selection::current},
            ActionMember{"paths", &BakerFixture::Selection::paths},
        };
    };
} // namespace Parity

namespace Parity::Tools::ActionBaker
{
    Result<std::vector<ActionDescriptor>> DescribeApplicationActions()
    {
        static constexpr std::array extensions{std::string_view{".wav"}, std::string_view{".flac"}};
        constexpr ActionDefinition<void(std::filesystem::path)> open{
            "fixture.open",
            "Open an audio file",
            ActionRisk::MutateReversible,
            {},
            {ActionSemanticKind::FileOpen, extensions}};
        constexpr ActionDefinition<BakerFixture::Selection(std::vector<std::filesystem::path>,
                                                           BakerFixture::Mode)>
            many{"fixture.select_many",
                 "Select multiple files",
                 ActionRisk::MutateReversible,
                 {ActionParameter{"paths"}, ActionParameter{"mode"}}};
        constexpr ActionDefinition<BakerFixture::Selection()> query{
            "fixture.query",
            "Read caf\xc3\xa9 selection\n\"details\" \\ paths\t",
            ActionRisk::Read,
            {},
            {ActionSemanticKind::Query}};
        constexpr ActionDefinition<void(std::uint64_t, std::int64_t, float, double)> numbers{
            "fixture.numbers",
            "Check exact numeric limits",
            ActionRisk::Read,
            {ActionParameter{
                 "unsigned",
                 ActionNumericRange{std::uint64_t{0}, (std::numeric_limits<std::uint64_t>::max)()}},
             ActionParameter{"signed",
                             ActionNumericRange{(std::numeric_limits<std::int64_t>::min)(),
                                                (std::numeric_limits<std::int64_t>::max)()}},
             ActionParameter{"float", ActionNumericRange{0.125, 4.5}},
             ActionParameter{"double", ActionNumericRange{-1.25, 1.25}}}};
        auto result = ExtractActionDescriptors(query, many, open, numbers);
#ifdef PARITY_BAKE_DUPLICATE_FIXTURE
        if (result)
        {
            result->push_back(result->front());
        }
#endif
        return result;
    }
} // namespace Parity::Tools::ActionBaker
