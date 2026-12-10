#include <Parity/Actions/ActionCodec.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace Corpus
{
    enum class Mode
    {
        Read,
        Write,
    };

    struct Profile
    {
        std::int16_t score;
        std::string label;
        std::optional<bool> active;
        std::vector<std::optional<std::uint8_t>> items;
        Mode mode;
        float weight;

        [[nodiscard]] bool operator==(const Profile&) const = default;
    };
} // namespace Corpus

namespace Parity
{
    template <> struct ActionEnumTraits<Corpus::Mode>
    {
        static constexpr std::string_view Id = "corpus.mode";
        static constexpr std::array Symbols{
            ActionEnumSymbol{"read", Corpus::Mode::Read},
            ActionEnumSymbol{"write", Corpus::Mode::Write},
        };
    };

    template <> struct ActionRecordTraits<Corpus::Profile>
    {
        static constexpr std::string_view Id = "corpus.profile";
        static constexpr auto Fields = std::tuple{
            ActionMember{"score", &Corpus::Profile::score},
            ActionMember{"label", &Corpus::Profile::label},
            ActionMember{"active", &Corpus::Profile::active},
            ActionMember{"items", &Corpus::Profile::items},
            ActionMember{"mode", &Corpus::Profile::mode},
            ActionMember{"weight", &Corpus::Profile::weight},
        };
    };
} // namespace Parity

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using Profile = Corpus::Profile;
    constexpr std::size_t Iterations = 1024;

    // Raw engine draws and bounded arithmetic make the sequence independent of the STL.
    std::uint32_t Draw(std::mt19937& random, std::uint32_t count)
    {
        return static_cast<std::uint32_t>(random()) % count;
    }

    constexpr auto InvalidText = std::array<std::string_view, 6>{
        "\x80", "\xC0\x80", "\xE2\x82", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xFF"};

    Profile MakeProfile(std::mt19937& random)
    {
        Profile profile{static_cast<std::int16_t>(static_cast<int>(Draw(random, 65536)) - 32768),
                        "record-\xE2\x98\x83",
                        {},
                        {},
                        Draw(random, 2) == 0 ? Corpus::Mode::Read : Corpus::Mode::Write,
                        static_cast<float>(Draw(random, 512)) / 16.0F};
        const auto optional = Draw(random, 3);
        if (optional != 0)
        {
            profile.active = optional == 1;
        }
        const auto count = 1 + Draw(random, 12);
        profile.items.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index)
        {
            if (Draw(random, 3) == 0)
            {
                profile.items.emplace_back();
            }
            else
            {
                profile.items.emplace_back(static_cast<std::uint8_t>(Draw(random, 256)));
            }
        }
        return profile;
    }

    template <typename T> void Reject(const ActionValue& value)
    {
        const auto decoded = DecodeActionValue<T>(value);
        Require(decoded.TryError() && decoded.GetError().Code() == ErrorCode::InvalidArguments,
                "Malformed corpus member must produce InvalidArguments");
    }

    void Mutate(ActionValue value, std::mt19937& random, std::size_t fault)
    {
        auto& fields = std::get<ActionValue::Record>(value.data);
        switch (fault)
        {
        case 0:
            fields[2].name = fields[0].name;
            break;
        case 1:
            fields[2].name = "unknown";
            break;
        case 2:
            fields.erase(fields.begin() + 2);
            break;
        case 3:
            fields[0].value.data = std::int64_t{-32769};
            break;
        case 4:
            fields[0].value.data = (std::numeric_limits<std::uint64_t>::max)();
            break;
        case 5:
            fields[1].value.data = std::string(
                InvalidText[Draw(random, static_cast<std::uint32_t>(InvalidText.size()))]);
            break;
        case 6:
            fields[2].value.data = std::string("true");
            break;
        case 7:
            std::get<ActionValue::List>(fields[3].value.data).front().data = std::int64_t{-1};
            break;
        case 8:
            std::get<ActionValue::List>(fields[3].value.data)
                .resize(ActionCodecLimits::MaxEntries + 1);
            break;
        case 9:
            fields[4].value.data = std::string("unknown");
            break;
        case 10:
            fields[4].value.data = ActionValue::Null{};
            break;
        case 11:
            fields[5].value.data = (std::numeric_limits<double>::max)();
            break;
        case 12:
            fields[5].value.data = std::numeric_limits<double>::quiet_NaN();
            break;
        case 13:
            fields[5].value.data = std::numeric_limits<double>::infinity();
            break;
        default:
            fields[0].name = std::string(
                InvalidText[Draw(random, static_cast<std::uint32_t>(InvalidText.size()))]);
            break;
        }
        Reject<Profile>(value);
    }

    ActionValue BoundedTree(std::mt19937& random, unsigned levels)
    {
        if (levels < 4 && Draw(random, 3) == 0)
        {
            ActionValue::List children;
            const auto count = 1 + Draw(random, 3);
            children.reserve(count);
            for (std::uint32_t index = 0; index < count; ++index)
            {
                children.push_back(BoundedTree(random, levels + 1));
            }
            return {std::move(children)};
        }
        switch (Draw(random, 4))
        {
        case 0:
            return {ActionValue::Null{}};
        case 1:
            return {std::uint64_t{random()}};
        case 2:
            return {std::string(
                InvalidText[Draw(random, static_cast<std::uint32_t>(InvalidText.size()))])};
        default:
            return {Draw(random, 2) == 0};
        }
    }

    using BooleanMatrix = std::vector<std::vector<std::optional<bool>>>;

    std::optional<BooleanMatrix> InspectBooleanMatrix(const ActionValue& value)
    {
        const auto* outer = std::get_if<ActionValue::List>(&value.data);
        if (!outer)
        {
            return std::nullopt;
        }
        BooleanMatrix expected;
        for (const auto& row : *outer)
        {
            const auto* cells = std::get_if<ActionValue::List>(&row.data);
            if (!cells)
            {
                return std::nullopt;
            }
            auto& values = expected.emplace_back();
            for (const auto& cell : *cells)
            {
                if (const auto* boolean = std::get_if<bool>(&cell.data))
                {
                    values.emplace_back(*boolean);
                }
                else if (std::holds_alternative<ActionValue::Null>(cell.data))
                {
                    values.emplace_back();
                }
                else
                {
                    return std::nullopt;
                }
            }
        }
        return expected;
    }

    void CompareTree(const ActionValue& tree)
    {
        const auto expected = InspectBooleanMatrix(tree);
        if (!expected)
        {
            Reject<BooleanMatrix>(tree);
            return;
        }
        const auto actual = DecodeActionValue<BooleanMatrix>(tree);
        Require(actual.HasValue() && actual.Value() == *expected,
                "Recursive corpus shape did not match the independent matrix oracle");
    }

    void VerifyPathCodec(std::mt19937& random)
    {
        using Path = std::filesystem::path;
        constexpr std::array names{std::string_view("paper"), std::string_view("caf\xC3\xA9"),
                                   std::string_view("\xE9\x9F\xB3\xE6\xA5\xBD"),
                                   std::string_view("note-\xE2\x98\x83")};
        auto text = "fixture/" +
                    std::string(names[Draw(random, static_cast<std::uint32_t>(names.size()))]) +
                    "-" + std::to_string(Draw(random, 8096)) + ".txt";
        const auto decoded = DecodeActionValue<Path>(ActionValue{text});
        Require(decoded.HasValue(), "Portable Unicode path text failed to decode");
        const auto encoded = EncodeActionValue(decoded.Value());
        Require(encoded.HasValue() && std::get<std::string>(encoded.Value().data) == text,
                "Portable Unicode path changed its original UTF-8 text");
        const auto replay = DecodeActionValue<Path>(encoded.Value());
        Require(replay.HasValue() && replay.Value() == decoded.Value(),
                "Path codec lost information");

        text.push_back('\0');
        text += ".txt";
        Reject<Path>(ActionValue{text});
        Reject<Path>(ActionValue{std::string(
            InvalidText[Draw(random, static_cast<std::uint32_t>(InvalidText.size()))])});
    }

    void Run(std::uint32_t seed)
    {
        std::mt19937 random(seed);
        std::mt19937 pathRandom(seed ^ 0x9e3779b9U);
        std::size_t iteration = 0;
        try
        {
            for (; iteration < Iterations; ++iteration)
            {
                const auto expected = MakeProfile(random);
                auto encoded = EncodeActionValue(expected);
                Require(encoded.HasValue(), "Valid corpus record could not be encoded");
                const auto decoded = DecodeActionValue<Profile>(encoded.Value());
                Require(decoded.HasValue() && decoded.Value() == expected,
                        "Valid corpus record changed in the round trip");
                auto shuffled = encoded.Value();
                auto& fields = std::get<ActionValue::Record>(shuffled.data);
                std::rotate(fields.begin(), fields.begin() + Draw(random, 6), fields.end());
                const auto reordered = DecodeActionValue<Profile>(shuffled);
                Require(reordered.HasValue() && reordered.Value() == expected,
                        "Field order changed record decoding");
                Mutate(std::move(encoded).TakeValue(), random, iteration % 15);
                CompareTree(BoundedTree(random, 0));
                if (iteration % 32 == 0)
                {
                    VerifyPathCodec(pathRandom);
                    CompareTree({ActionValue::List{
                        ActionValue{ActionValue::List{ActionValue{Draw(random, 2) == 0},
                                                      ActionValue{ActionValue::Null{}}}},
                    }});
                }
            }
        }
        catch (...)
        {
            std::cerr << "codec corpus seed=" << seed << " iteration=" << iteration << '\n';
            throw;
        }
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2)
        {
            const std::string_view argument(argv[1]);
            std::uint32_t seed = 0;
            const auto parsed =
                std::from_chars(argument.data(), argument.data() + argument.size(), seed);
            if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size())
            {
                return EXIT_FAILURE;
            }
            Run(seed);
        }
        else if (argc == 1)
        {
            for (const std::uint32_t seed : {0U, 1U, 1346458185U, UINT32_MAX})
            {
                Run(seed);
            }
        }
        else
        {
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
