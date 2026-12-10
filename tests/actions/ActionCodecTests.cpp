#include <Parity/Actions/ActionCodec.h>
#include <Parity/Actions/ActionRegistry.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <source_location>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace CodecTest
{
    enum class Mode
    {
        Read,
        Write,
        Unknown
    };
    enum class Alias
    {
        First,
        Again = First
    };

    enum class ForeignSymbol
    {
        One
    };
    enum class InvalidName
    {
        One
    };
    enum class InvalidTypeId
    {
        One
    };

    struct Profile
    {
        Mode mode = Mode::Read;
        std::optional<std::string> title;
        std::vector<std::optional<std::int32_t>> scores;
        bool operator==(const Profile&) const = default;
    };

    struct SingleText
    {
        std::string text;
    };

    struct Node
    {
        std::vector<Node> children;
    };

    struct Empty
    {
        bool operator==(const Empty&) const = default;
    };
    struct InvalidRecordId
    {
    };

    struct AliasedMembers
    {
        std::int32_t value = 0;
    };
} // namespace CodecTest

namespace Parity
{
    template <> struct ActionEnumTraits<CodecTest::Mode>
    {
        static constexpr std::string_view Id = "codec.mode";
        static constexpr std::array Symbols{
            ActionEnumSymbol{"read", CodecTest::Mode::Read},
            ActionEnumSymbol{"write", CodecTest::Mode::Write},
        };
    };

    template <> struct ActionEnumTraits<CodecTest::Alias>
    {
        static constexpr std::string_view Id = "codec.alias";
        static constexpr std::array Symbols{
            ActionEnumSymbol{"first", CodecTest::Alias::First},
            ActionEnumSymbol{"again", CodecTest::Alias::Again},
        };
    };

    template <> struct ActionEnumTraits<CodecTest::ForeignSymbol>
    {
        static constexpr std::string_view Id = "codec.foreignsymbol";
        static constexpr std::array Symbols{ActionEnumSymbol{"read", CodecTest::Mode::Read}};
    };

    template <> struct ActionEnumTraits<CodecTest::InvalidName>
    {
        static constexpr std::string_view Id = "codec.invalidname";
        static constexpr std::array Symbols{ActionEnumSymbol{"\x80", CodecTest::InvalidName::One}};
    };
    template <> struct ActionEnumTraits<CodecTest::InvalidTypeId>
    {
        static constexpr std::string_view Id = "codec.invalid_id";
        static constexpr std::array Symbols{ActionEnumSymbol{"one", CodecTest::InvalidTypeId::One}};
    };

    template <> struct ActionRecordTraits<CodecTest::Profile>
    {
        static constexpr std::string_view Id = "codec.profile";
        static constexpr auto Fields = std::tuple{
            ActionMember{"mode", &CodecTest::Profile::mode},
            ActionMember{"title", &CodecTest::Profile::title},
            ActionMember{"scores", &CodecTest::Profile::scores},
        };
    };

    template <> struct ActionRecordTraits<CodecTest::SingleText>
    {
        static constexpr std::string_view Id = "codec.text";
        static constexpr auto Fields =
            std::tuple{ActionMember{"text", &CodecTest::SingleText::text}};
    };

    template <> struct ActionRecordTraits<CodecTest::Node>
    {
        static constexpr std::string_view Id = "codec.node";
        static constexpr auto Fields =
            std::tuple{ActionMember{"children", &CodecTest::Node::children}};
    };

    template <> struct ActionRecordTraits<CodecTest::Empty>
    {
        static constexpr std::string_view Id = "codec.empty";
        static constexpr auto Fields = std::tuple{};
    };
    template <> struct ActionRecordTraits<CodecTest::InvalidRecordId>
    {
        static constexpr std::string_view Id = "codec.invalid_record";
        static constexpr auto Fields = std::tuple{};
    };

    template <> struct ActionRecordTraits<CodecTest::AliasedMembers>
    {
        static constexpr std::string_view Id = "codec.aliasedmembers";
        static constexpr auto Fields = std::tuple{
            ActionMember{"one", &CodecTest::AliasedMembers::value},
            ActionMember{"two", &CodecTest::AliasedMembers::value},
        };
    };
} // namespace Parity

namespace
{
    using namespace Parity;
    using namespace CodecTest;
    using Parity::Testing::Require;
    using Kind = ActionValueKind;

    static_assert(ActionCodecType<Profile>);
    static_assert(ActionCodecType<std::filesystem::path>);
    static_assert(!ActionCodecType<std::string_view>);
    static_assert(!ActionCodecType<int*>);
    static_assert(!ActionCodecType<std::optional<std::optional<bool>>>);
    static_assert(!ActionCodecType<Node>);
    static_assert(!ActionCodecType<Alias>);
    static_assert(!ActionCodecType<ForeignSymbol>);
    static_assert(!ActionCodecType<InvalidName>);
    static_assert(!ActionCodecType<InvalidTypeId>);
    static_assert(!ActionCodecType<InvalidRecordId>);
    static_assert(!ActionCodecType<AliasedMembers>);

    template <typename T> T Take(Result<T> result)
    {
        if (auto* value = result.TryValue())
        {
            return std::move(*value);
        }
        throw Testing::CheckFailure("expected successful codec result",
                                    std::source_location::current());
    }

    template <typename T> void Invalid(const Result<T>& result)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == ErrorCode::InvalidArguments, "expected invalid value");
    }

    template <ActionCodecType T> void RoundTrip(const T& native)
    {
        const auto value = Take(EncodeActionValue(native));
        Require(Take(DecodeActionValue<T>(value)) == native,
                "native value changed after round trip");
    }

    template <typename T> void Integer(Kind kind)
    {
        const auto lo = (std::numeric_limits<T>::min)();
        const auto hi = (std::numeric_limits<T>::max)();
        RoundTrip(lo);
        RoundTrip(hi);
        Require(Take(DescribeActionType<T>()).kind == kind, "integer schema width");
        const auto encoded = Take(EncodeActionValue(hi));
        using Storage = std::conditional_t<std::is_signed_v<T>, std::int64_t, std::uint64_t>;
        Require(std::holds_alternative<Storage>(encoded.data), "integer sign was erased");
        Require(Take(DecodeActionValue<T>({static_cast<std::uint64_t>(hi)})) == hi,
                "representable unsigned input did not convert");
        if constexpr (!std::is_same_v<T, std::uint64_t>)
        {
            Invalid(DecodeActionValue<T>({static_cast<std::uint64_t>(hi) + 1}));
        }
        if constexpr (std::is_unsigned_v<T>)
        {
            Invalid(DecodeActionValue<T>({std::int64_t{-1}}));
            Require(Take(DecodeActionValue<T>({std::int64_t{17}})) == 17,
                    "representable signed input did not convert");
        }
        else if constexpr (!std::is_same_v<T, std::int64_t>)
        {
            Invalid(DecodeActionValue<T>({static_cast<std::int64_t>(lo) - 1}));
        }
        Invalid(DecodeActionValue<T>({true}));
        Invalid(DecodeActionValue<T>({1.0}));
    }

    void Scalars()
    {
        RoundTrip(false);
        RoundTrip(true);
        Invalid(DecodeActionValue<bool>({std::int64_t{1}}));
        Integer<std::int8_t>(Kind::Int8);
        Integer<std::uint8_t>(Kind::UInt8);
        Integer<std::int16_t>(Kind::Int16);
        Integer<std::uint16_t>(Kind::UInt16);
        Integer<std::int32_t>(Kind::Int32);
        Integer<std::uint32_t>(Kind::UInt32);
        Integer<std::int64_t>(Kind::Int64);
        Integer<std::uint64_t>(Kind::UInt64);
        RoundTrip((std::numeric_limits<float>::max)());
        RoundTrip((std::numeric_limits<double>::max)());
        RoundTrip(std::numeric_limits<float>::denorm_min());
        const auto negativeZero = Take(EncodeActionValue(-0.0f));
        Require(std::signbit(Take(DecodeActionValue<float>(negativeZero))),
                "negative zero changed");
        const auto infinity = std::numeric_limits<double>::infinity();
        const auto nan = std::numeric_limits<double>::quiet_NaN();
        Invalid(EncodeActionValue(infinity));
        Invalid(EncodeActionValue(nan));
        Invalid(DecodeActionValue<double>({nan}));
        Invalid(DecodeActionValue<double>({-infinity}));
        Invalid(DecodeActionValue<float>({(std::numeric_limits<double>::max)()}));
        Invalid(DecodeActionValue<double>({std::int64_t{1}}));
    }

    void Text()
    {
        RoundTrip(std::string{});
        RoundTrip(std::string("a\0b", 3));
        RoundTrip(std::string("\x7F\xC2\x80\xDF\xBF\xE0\xA0\x80\xED\x9F\xBF"
                              "\xEE\x80\x80\xF0\x90\x80\x80\xF4\x8F\xBF\xBF"));
        for (const std::string_view malformed :
             {"\x80", "\xC0\x80", "\xE0\x9F\xBF", "\xED\xA0\x80", "\xF0\x8F\xBF\xBF",
              "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xE2\x82", "\xE2\x41\x80", "\xFF"})
        {
            const std::string text(malformed);
            Invalid(EncodeActionValue(text));
            Invalid(DecodeActionValue<std::string>({text}));
            Invalid(DecodeActionValue<std::filesystem::path>({text}));
        }
        const std::filesystem::path path(u8"somewhere/../caf\u00E9/\U0001F3B5.txt");
        RoundTrip(path);
        RoundTrip(std::filesystem::path{});
        Invalid(DecodeActionValue<std::filesystem::path>({std::string("a\0b", 3)}));
        Invalid(EncodeActionValue(std::filesystem::path(std::u8string{u8'a', u8'\0', u8'b'})));
        Require(Take(DescribeActionType<std::filesystem::path>()).kind == Kind::Path,
                "path schema did not retain its native kind");
    }

    void Composites()
    {
        const Profile native{Mode::Write, "song", {1, std::nullopt, -5}};
        const auto value = Take(EncodeActionValue(native));
        RoundTrip(native);
        RoundTrip(std::vector<bool>{false, true, false});
        RoundTrip(std::optional<std::string>{});
        RoundTrip(std::optional<std::string>{std::string{}});
        Require(Take(DecodeActionValue<Empty>(Take(EncodeActionValue(Empty{})))) == Empty{},
                "empty record did not round trip");

        const auto mode = Take(DescribeActionType<Mode>());
        const auto shape = Take(DescribeActionType<Profile>());
        Require(mode.kind == Kind::Enum && mode.typeId == "codec.mode" &&
                    mode.names == std::vector<std::string>{"read", "write"} &&
                    shape.kind == Kind::Record && shape.typeId == "codec.profile" &&
                    shape.names == std::vector<std::string>{"mode", "title", "scores"} &&
                    shape.children.size() == 3 && shape.children[0] == mode &&
                    shape.children[1].kind == Kind::Optional &&
                    shape.children[2].kind == Kind::List,
                "recursive schema lost native shape or declaration order");
        Invalid(EncodeActionValue(Mode::Unknown));
        Invalid(DecodeActionValue<Mode>({std::string("missing")}));
        Invalid(DecodeActionValue<Mode>({std::uint64_t{0}}));
        Invalid(DecodeActionValue<std::vector<bool>>({ActionValue::List{{std::uint64_t{0}}}}));

        auto members = std::get<ActionValue::Record>(value.data);
        Require(members.size() == 3 && members[0].name == "mode" && members[1].name == "title",
                "record serialization order changed");
        std::reverse(members.begin(), members.end());
        Require(Take(DecodeActionValue<Profile>({members})) == native,
                "record decoding depends on input order");
        members.back().name = members.front().name;
        Invalid(DecodeActionValue<Profile>({members}));
        members.back().name = "unknown";
        Invalid(DecodeActionValue<Profile>({members}));
        members.pop_back();
        Invalid(DecodeActionValue<Profile>({members}));
    }

    template <std::size_t Depth> struct NestedList
    {
        using Type = std::vector<typename NestedList<Depth - 1>::Type>;
    };

    template <> struct NestedList<1>
    {
        using Type = bool;
    };

    void Limits()
    {
        constexpr auto depth = ActionCodecLimits::MaxDepth;
        static_assert(ActionCodecType<NestedList<depth>::Type>);
        static_assert(!ActionCodecType<NestedList<depth + 1>::Type>);

        // Start one list above the limit to exercise the recursive step without instantiating
        // a 16-level runtime value. MSVC /analyze crashes when analyzing that full nesting.
        const std::vector<bool> leaf{true};
        Detail::ActionCodecBudget encodeBudget;
        const auto atLimit = Detail::EncodeCodec(leaf, encodeBudget, depth - 1);
        Require(atLimit.has_value(), "encode rejected the last legal depth");
        Detail::ActionCodecBudget decodeBudget;
        Require(Detail::DecodeCodec<std::vector<bool>>(atLimit.value(), decodeBudget, depth - 1) ==
                    leaf,
                "decode rejected the last legal depth");

        Detail::ActionCodecBudget encodeOverflow;
        Require(!Detail::EncodeCodec(leaf, encodeOverflow, depth),
                "encode accepted a child beyond the depth limit");
        Detail::ActionCodecBudget decodeOverflow;
        Require(!Detail::DecodeCodec<std::vector<bool>>(atLimit.value(), decodeOverflow, depth),
                "decode accepted a child beyond the depth limit");

        constexpr auto entries = ActionCodecLimits::MaxEntries;
        RoundTrip(std::vector<bool>(entries));
        Invalid(EncodeActionValue(std::vector<bool>(entries + 1)));
        Invalid(DecodeActionValue<std::vector<bool>>({ActionValue::List(entries + 1, {true})}));

        using Nodes = std::vector<std::vector<std::optional<bool>>>;
        // One root, 16 lists, 4,079 leaf nodes. Each optional has a single representation node.
        Nodes nodes(16, Nodes::value_type(entries, std::optional<bool>(true)));
        nodes.back().resize(ActionCodecLimits::MaxNodes - 17 - 15 * entries);
        nodes.back().front().reset();
        auto encodedNodes = Take(EncodeActionValue(nodes));
        Require(Take(DecodeActionValue<Nodes>(encodedNodes)) == nodes,
                "exact node budget rejected");
        nodes.back().push_back(true);
        Invalid(EncodeActionValue(nodes));
        auto& bottom =
            std::get<ActionValue::List>(std::get<ActionValue::List>(encodedNodes.data).back().data);
        bottom.push_back({true});
        Invalid(DecodeActionValue<Nodes>(encodedNodes));

        auto text = SingleText{std::string(ActionCodecLimits::MaxTextBytes - 4, 'a')};
        auto encodedText = Take(EncodeActionValue(text));
        Require(Take(DecodeActionValue<SingleText>(encodedText)).text == text.text,
                "record text including key failed at exact budget");
        text.text.push_back('a');
        Invalid(EncodeActionValue(text));
        std::get<std::string>(std::get<ActionValue::Record>(encodedText.data).front().value.data)
            .push_back('a');
        Invalid(DecodeActionValue<SingleText>(encodedText));
    }

    void Registration()
    {
        using Output = std::optional<Mode>;
        using Signature = Output(Profile);
        auto id = Take(ActionId::Parse("codec.registration"));
        const auto request = Take(DescribeActionType<Profile>());
        const auto result = Take(DescribeActionType<Output>());
        ActionDescriptor descriptor{id,
                                    1,
                                    "Choose a mode",
                                    {{"profile", Kind::Record, request}},
                                    Kind::Optional,
                                    ActionRisk::Read,
                                    result};
        const auto handler = [](const InvocationContext&, std::stop_token, Profile profile)
        {
            return Result<Output>::Success(Output(profile.mode));
        };
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto mismatch = descriptor;
        mismatch.arguments[0].typeDetails->children[0].typeId = "codec.foreign";
        Invalid(scope.RegisterDescribed<Signature>(mismatch, handler));
        mismatch = descriptor;
        mismatch.resultDetails.reset();
        Invalid(scope.RegisterDescribed<Signature>(mismatch, handler));
        mismatch = descriptor;
        mismatch.resultDetails->children[0].names.pop_back();
        Invalid(scope.RegisterDescribed<Signature>(mismatch, handler));
        const auto action = Take(scope.RegisterDescribed<Signature>(descriptor, handler));
        const auto snapshot = Take(action.CopyDescriptor());
        Require(snapshot.resultDetails == descriptor.resultDetails &&
                    snapshot.arguments == descriptor.arguments,
                "descriptor snapshot lost recursive schema");
        const auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        const auto native = Take(DecodeActionValue<Profile>(
            Take(EncodeActionValue(Profile{Mode::Write, std::nullopt, {}}))));
        Require(Take(action.Invoke(*dispatcher, {}, native)) == Mode::Write,
                "native invocation changed after registering a composite schema");

        const auto borrowed = [](const InvocationContext&, std::stop_token)
        {
            return Result<std::string_view>::Success("legacy");
        };
        const auto bareId = Take(ActionId::Parse("codec.borrowed"));
        Invalid(scope.RegisterDescribed<std::string_view()>(
            {bareId, 1, "A borrowed string", {}, Kind::Utf8String, ActionRisk::Read}, borrowed));
        Require(scope.Register<std::string_view()>(bareId, borrowed).HasValue(),
                "native-only signature lost support");
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 5> tests{{
        {"scalars", Scalars},
        {"text", Text},
        {"composites", Composites},
        {"limits", Limits},
        {"registration", Registration},
    }};
    try
    {
        for (const auto& [name, test] : tests)
        {
            if (name == argv[1])
            {
                test();
                return EXIT_SUCCESS;
            }
        }
    }
    catch (const Testing::CheckFailure& failure)
    {
        const auto location = failure.Location();
        std::cerr << location.file_name() << ':' << location.line() << ": " << failure.what()
                  << '\n';
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
    }
    return EXIT_FAILURE;
}
