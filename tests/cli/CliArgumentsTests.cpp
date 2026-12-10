#include <Parity/Actions/ActionBindings.h>
#include <Parity/Application/Application.h>

#include "CliFixture.h"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>

namespace CliFixtureTypes
{
    enum class Mode
    {
        Fast,
        Careful,
    };

    struct Payload
    {
        std::vector<std::string> labels;
        Mode mode{};
        std::optional<std::string> note;
    };
} // namespace CliFixtureTypes

namespace Parity
{
    template <> struct ActionEnumTraits<CliFixtureTypes::Mode>
    {
        using Mode = CliFixtureTypes::Mode;
        static constexpr std::string_view Id = "sample.mode";
        static constexpr std::array Symbols{ActionEnumSymbol{"fast", Mode::Fast},
                                            ActionEnumSymbol{"careful", Mode::Careful}};
    };

    template <> struct ActionRecordTraits<CliFixtureTypes::Payload>
    {
        using Payload = CliFixtureTypes::Payload;
        static constexpr std::string_view Id = "sample.payload";
        static constexpr auto Fields =
            std::tuple{ActionMember{"labels", &Payload::labels},
                       ActionMember{"mode", &Payload::mode}, ActionMember{"note", &Payload::note}};
    };
} // namespace Parity

namespace
{
    using namespace Parity;
    using namespace Parity::Testing::CliFixture;
    using CliFixtureTypes::Payload;
    using Parity::Testing::Require;

    struct Sample
    {
        int calls = 0;
        std::uint64_t unsignedValue = 0;
        std::int64_t signedValue = 0;
        double real = 0;
        std::optional<std::string> optional;
        bool enabled = false;
        std::optional<Payload> payload;

        Result<std::uint64_t> Numbers(std::uint64_t first, std::int64_t second, double third)
        {
            ++calls;
            unsignedValue = first;
            signedValue = second;
            real = third;
            return Result<std::uint64_t>::Success(first);
        }

        Result<std::string> Text(const std::string& value, const std::optional<std::string>& note,
                                 bool flag)
        {
            ++calls;
            optional = note;
            enabled = flag;
            return Result<std::string>::Success(value);
        }

        Result<std::string> Echo(const std::string& value)
        {
            ++calls;
            return Result<std::string>::Success(value);
        }

        Result<std::uint64_t> Record(const Payload& input)
        {
            ++calls;
            payload = input;
            return Result<std::uint64_t>::Success(input.labels.size());
        }

        Result<void> Path(const std::filesystem::path&)
        {
            ++calls;
            return Result<void>::Success();
        }
    };

    constexpr ActionDefinition<std::uint64_t(std::uint64_t, std::int64_t, double)> numericAction{
        "sample.numbers",
        "Record the supplied numbers",
        ActionRisk::Read,
        {ActionParameter{"unsigned"}, ActionParameter{"signed"}, ActionParameter{"real"}}};
    constexpr ActionDefinition<std::string(std::string, std::optional<std::string>, bool)>
        textAction{"sample.text",
                   "Read text and an optional note",
                   ActionRisk::Read,
                   {ActionParameter{"value"}, ActionParameter{"note"}, ActionParameter{"enabled"}}};
    constexpr ActionDefinition<std::string(std::string)> reservedNameAction{
        "sample.text.long",
        "Read a flag-shaped literal",
        ActionRisk::Read,
        {ActionParameter{"help"}}};
    constexpr ActionDefinition<std::uint64_t(Payload)> recordAction{
        "sample.record", "Read structured input", ActionRisk::Read, {ActionParameter{"payload"}}};
    constexpr ActionDefinition<void(std::filesystem::path)> pathAction{
        "sample.open", "Read a native path", ActionRisk::Read, {ActionParameter{"value"}}};
    constexpr auto bindings = MakeActionBindings(
        BindAction(numericAction, &Sample::Numbers), BindAction(textAction, &Sample::Text),
        BindAction(reservedNameAction, &Sample::Echo), BindAction(recordAction, &Sample::Record),
        BindAction(pathAction, &Sample::Path));

    struct Fixture
    {
        Result<ActionValue> Run(std::initializer_list<std::string_view> tokens)
        {
            return Parity::Testing::CliFixture::Invoke(runtime, *dispatcher, caller, tokens);
        }

        Result<ActionValue> Run(std::span<const std::string_view> tokens)
        {
            return Cli::Invoke(runtime, *dispatcher, tokens, caller);
        }

        std::unique_ptr<CommandDispatcher> dispatcher = MakeDispatcher();
        ActionRuntime runtime{*dispatcher, {}};
        Sample service;
        ActionScope scope = Take(RegisterActionBindings(runtime.Registry(), service, bindings));
        Cli::Caller caller{Take(runtime.Registry().Authority()->Issue("reader", {.read = true})),
                           "cli.arguments"};
    };

    void Scalars()
    {
        Fixture fixture;
        auto& sample = fixture.service;
        const auto numeric =
            Take(fixture.Run({"sample", "numbers", "--unsigned", "18446744073709551615",
                              "--signed=-9223372036854775808", "--real", "1"}));
        Require(std::get<std::uint64_t>(numeric.data) ==
                        (std::numeric_limits<std::uint64_t>::max)() &&
                    sample.signedValue == (std::numeric_limits<std::int64_t>::min)() &&
                    sample.real == 1,
                "scalar conversion lost precision");
        (void)Take(fixture.Run({"sample", "numbers", "--", "3", "-4", "-1.25e-1"}));
        Require(sample.unsignedValue == 3 && sample.signedValue == -4 && sample.real == -0.125,
                "positional conversion differed");

        const auto empty = Take(fixture.Run({"sample", "text", "--enabled=false", "--value="}));
        Require(std::get<std::string>(empty.data).empty() && !sample.optional && !sample.enabled,
                "empty text or omitted optional was lost");
        const auto literal = Take(fixture.Run({"sample", "text", "--value=--parity-if-revision=a",
                                               "--note", "null", "--enabled", "true"}));
        Require(std::get<std::string>(literal.data) == "--parity-if-revision=a" &&
                    sample.optional == "null" && sample.enabled,
                "literal text was interpreted as control or null");
        const auto reservedText = Take(fixture.Run({"sample", "text", "long", "--", "--help"}));
        Require(std::get<std::string>(reservedText.data) == "--help",
                "positional separator lost a literal");
        (void)Take(fixture.Run({"sample", "open", "--value", "Caf\xc3\xa9 with spaces.wav"}));

        const auto calls = sample.calls;
        for (const auto bad : {"18446744073709551616", "-1", "+1", " 1", "0x1"})
        {
            ErrorIs(fixture.Run({"sample", "numbers", "--", bad, "-4", "0.5"}),
                    ErrorCode::InvalidArguments, "cli_invalid_scalar");
        }
        for (const auto bad : {"nan", "inf", "1e9999", "1e-9999", "1.0x"})
        {
            ErrorIs(fixture.Run({"sample", "numbers", "--", "4", "-4", bad}),
                    ErrorCode::InvalidArguments, "cli_invalid_scalar");
        }
        ErrorIs(fixture.Run({"sample.text", "--value", "x"}), ErrorCode::InvalidArguments,
                "cli_command_path");
        ErrorIs(fixture.Run({"sample", "Text", "--value", "x"}), ErrorCode::InvalidArguments,
                "cli_command_path");
        ErrorIs(fixture.Run({"sample", "text", "other", "--value", "x"}), ErrorCode::NotFound);
        ErrorIs(fixture.Run({"sample", "text", "long", "--help=x"}), ErrorCode::InvalidArguments,
                "cli_reserved_option");
        ErrorIs(fixture.Run({"sample", "text", "--value", "--enabled"}),
                ErrorCode::InvalidArguments, "cli_missing_value");
        ErrorIs(fixture.Run({"sample", "text", "--value", "x", "--value", "y"}),
                ErrorCode::InvalidArguments, "cli_duplicate_argument");
        ErrorIs(fixture.Run({"sample", "text", "--parity-if-revision=0", "--parity-if-revision=1"}),
                ErrorCode::InvalidArguments, "cli_duplicate_option");
        ErrorIs(fixture.Run({"sample", "text", "--value", "x", "--", "y"}),
                ErrorCode::InvalidArguments, "cli_mixed_arguments");
        ErrorIs(fixture.Run({"sample", "text", "--value", "x"}), ErrorCode::InvalidArguments,
                "cli_missing_argument");
        const auto unknown = fixture.Run({"sample", "text", "--secret-flag", "secret-value"});
        ErrorIs(unknown, ErrorCode::InvalidArguments, "cli_unknown_argument");
        Require(unknown.GetError().Details() == "3" &&
                    unknown.GetError().Message().find("secret") == std::string_view::npos &&
                    sample.calls == calls,
                "invalid input exposed raw values or invoked the receiver");
    }

    void Json()
    {
        Fixture fixture;
        const auto result = Take(fixture.Run(
            {"sample", "record", "--parity-args-json",
             R"({"payload":{"labels":["Caf\u00e9","empty"],"mode":"careful","note":null}})"}));
        Require(std::get<std::uint64_t>(result.data) == 2 && fixture.service.payload &&
                    fixture.service.payload->labels.front() == "Caf\xc3\xa9" &&
                    fixture.service.payload->mode == CliFixtureTypes::Mode::Careful &&
                    !fixture.service.payload->note,
                "structured value did not use the native codec");
        const auto str = Take(fixture.Run(
            {"sample", "text", "--parity-args-json", R"({"value":"a\u0000b","enabled":true})"}));
        Require(std::get<std::string>(str.data) == std::string("a\0b", 3) &&
                    !fixture.service.optional,
                "escaped NUL or missing optional was lost");
        const auto reservedText = Take(
            fixture.Run({"sample", "text", "long", "--parity-args-json", R"({"help":"literal"})"}));
        Require(std::get<std::string>(reservedText.data) == "literal",
                "JSON reserved-name key failed");
        (void)Take(fixture.Run(
            {"sample", "numbers", "--parity-args-json",
             R"({"unsigned":18446744073709551615,"signed":-9223372036854775808,"real":1e0})"}));
        const auto calls = fixture.service.calls;
        ErrorIs(fixture.Run({"sample", "numbers", "--parity-args-json",
                             R"({"unsigned":1,"signed":1,"real":1})"}),
                ErrorCode::InvalidArguments);
        for (const auto input : {R"({"unsigned":18446744073709551616})", R"({"real":1e-9999})"})
        {
            ErrorIs(fixture.Run({"sample", "numbers", "--parity-args-json", input}),
                    ErrorCode::InvalidArguments, "cli_json_number");
        }
        for (const auto input : {R"({"value":"one","val\u0075e":"two","enabled":true})",
                                 R"({"payload":{"labels":[],"lab\u0065ls":[]}})"})
        {
            ErrorIs(fixture.Run({"sample", "text", "--parity-args-json", input}),
                    ErrorCode::InvalidArguments, "cli_duplicate_argument");
        }
        for (const auto input : {"[]", "42", "null"})
        {
            ErrorIs(fixture.Run({"sample", "text", "--parity-args-json", input}),
                    ErrorCode::InvalidArguments, "cli_json_object");
        }
        for (const auto input : {"{} {}", "{/* hidden */}", "{\"value\":1,}", "\xef\xbb\xbf{}"})
        {
            ErrorIs(fixture.Run({"sample", "text", "--parity-args-json", input}),
                    ErrorCode::InvalidArguments, "cli_json");
        }
        ErrorIs(fixture.Run({"sample", "text", "--parity-args-json", "{}", "--value", "x"}),
                ErrorCode::InvalidArguments, "cli_mixed_arguments");
        ErrorIs(
            fixture.Run({"sample", "text", "--parity-args-json", "{}", "--parity-args-json", "{}"}),
            ErrorCode::InvalidArguments, "cli_duplicate_option");
        ErrorIs(fixture.Run({"sample", "open", "--parity-args-json", R"({"value":"a\u0000b"})"}),
                ErrorCode::InvalidArguments, "invalid_path");
        ErrorIs(fixture.Run({"sample", "record", "--parity-args-json",
                             R"({"payload":{"labels":[],"mode":"fast"}})"}),
                ErrorCode::InvalidArguments);
        Require(fixture.service.calls == calls, "invalid JSON reached native code");
    }

    void Bounds()
    {
        Fixture fixture;
        using Limits = ApplicationArgumentLimits;
        std::string value(Limits::BytesPerArgument, 'x');
        const auto accepted =
            Take(fixture.Run({"sample", "text", "--value", value, "--enabled", "true"}));
        Require(std::get<std::string>(accepted.data).size() == Limits::BytesPerArgument,
                "exact token bound was rejected");
        value += 'y';
        ErrorIs(fixture.Run({"sample", "text", "--value", value, "--enabled", "true"}),
                ErrorCode::InvalidArguments, "cli_token_bytes");
        ErrorIs(fixture.Run({"sample", "text", "--value", std::string_view("a\0b", 3)}),
                ErrorCode::InvalidArguments, "cli_token_text");
        ErrorIs(fixture.Run({"sample", "text", "--value", "x", "--note", "\xc0\xaf"}),
                ErrorCode::InvalidArguments, "cli_token_text");

        std::vector<std::string_view> tokens(Limits::Count, "--closed");
        tokens[0] = "sample";
        tokens[1] = "text";
        ErrorIs(fixture.Run(tokens), ErrorCode::InvalidArguments, "cli_missing_value");
        tokens.push_back("--extra");
        ErrorIs(fixture.Run(tokens), ErrorCode::InvalidArguments, "cli_token_count");

        const std::string chunk(Limits::BytesPerArgument, '0');
        std::array<std::string_view, 11> bytes{"sample", "text", "--",  chunk, chunk, chunk,
                                               chunk,    chunk,  chunk, chunk, {}};
        std::string tail(Limits::TotalBytes - 7 * chunk.size() - 12, '0');
        bytes.back() = tail;
        ErrorIs(fixture.Run(bytes), ErrorCode::InvalidArguments, "cli_invalid_scalar");
        tail += '0';
        bytes.back() = tail;
        ErrorIs(fixture.Run(bytes), ErrorCode::InvalidArguments, "cli_token_bytes");

        std::string labels = R"({"payload":{"labels":[)";
        for (std::size_t i = 0; i < ActionCodecLimits::MaxEntries; ++i)
        {
            labels += i == 0 ? "\"\"" : ",\"\"";
        }
        const auto end = R"(],"mode":"fast","note":null}})";
        const auto limit =
            Take(fixture.Run({"sample", "record", "--parity-args-json", labels + end}));
        Require(std::get<std::uint64_t>(limit.data) == ActionCodecLimits::MaxEntries,
                "exact collection bound was rejected");
        ErrorIs(fixture.Run({"sample", "record", "--parity-args-json", labels + ",\"\"" + end}),
                ErrorCode::InvalidArguments, "cli_codec_budget");

        const auto depth = ActionCodecLimits::MaxDepth;
        const auto within =
            "{\"payload\":" + std::string(depth, '[') + std::string(depth, ']') + "}";
        ErrorIs(fixture.Run({"sample", "record", "--parity-args-json", within}),
                ErrorCode::InvalidArguments, "incompatible_value_type");
        const auto tooDeep =
            "{\"payload\":" + std::string(depth + 1, '[') + std::string(depth + 1, ']') + "}";
        ErrorIs(fixture.Run({"sample", "record", "--parity-args-json", tooDeep}),
                ErrorCode::InvalidArguments, "cli_codec_budget");

        using BudgetSignature = void(std::string, std::optional<std::string>);
        constexpr ActionDefinition<BudgetSignature> budgetAction{
            "sample.budget",
            "Check the budget of an omitted argument",
            ActionRisk::Read,
            {ActionParameter{"value"}, ActionParameter{"note"}}};
        auto descriptor = Take(budgetAction.Describe());
        descriptor.arguments.back().name.assign(
            ActionCodecLimits::MaxTextBytes - descriptor.arguments.front().name.size(), 'n');
        int invoked = 0;
        (void)Take(fixture.scope.RegisterDescribed<BudgetSignature>(
            std::move(descriptor),
            [&](const InvocationContext&, std::stop_token, const std::string&,
                const std::optional<std::string>&)
            {
                ++invoked;
                return Result<void>::Success();
            }));
        Require(
            fixture.Run({"sample", "budget", "--parity-args-json", R"({"value":""})"}).HasValue(),
            "exact text budget including the synthesized optional name was rejected");
        const auto overflow =
            fixture.Run({"sample", "budget", "--parity-args-json", R"({"value":"x"})"});
        ErrorIs(overflow, ErrorCode::InvalidArguments, "cli_codec_budget");
        Require(!overflow.GetError().Details() && invoked == 1,
                "synthesized field exceeded the aggregate budget or inflated diagnostics");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Expected scalars, json, or bounds");
        const std::string_view test(argv[1]);
        if (test == "scalars")
        {
            Scalars();
        }
        else if (test == "json")
        {
            Json();
        }
        else
        {
            Require(test == "bounds", "Unknown CLI input test");
            Bounds();
        }
        return EXIT_SUCCESS;
    }
    catch (const Parity::Testing::CheckFailure& error)
    {
        std::cerr << error.Location().line() << ' ' << error.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
