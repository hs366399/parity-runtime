#include <Parity/Cli/Help.h>
#include <Parity/Cli/Output.h>

#include "CliFixture.h"
#include "CounterActions.h"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>

namespace
{
    using namespace Parity;
    using namespace Parity::Cli;
    using namespace Parity::Examples;
    using namespace Parity::Testing::CliFixture;
    using Parity::Testing::Require;

    void Output()
    {
        const ActionValue value{ActionValue::Record{
            {"n", ActionValue{(std::numeric_limits<std::uint64_t>::max)()}},
            {"r", ActionValue{1.0}},
            {"list", ActionValue{ActionValue::List{ActionValue{}, ActionValue{true},
                                                   ActionValue{std::string("é\x1b\xc2\x9b\n")}}}}}};
        Require(Take(FormatResult(value, OutputMode::Json)) ==
                    "{\"schema\":1,\"ok\":true,\"value\":{\"n\":18446744073709551615,\"r\":1.0,"
                    "\"list\":[null,true,\"é\\u001b\\u009b\\u000a\"]}}\n",
                "Machine bytes changed");
        Require(Take(FormatResult({}, OutputMode::Human, ActionValueKind::Void)) == "OK\n",
                "Void presentation changed");
        Require(Take(FormatResult({}, OutputMode::Human, ActionValueKind::Optional)) == "null\n",
                "An absent optional is not void");
        Require(Take(FormatResult(ActionValue{std::string("\r")}, OutputMode::Human)) ==
                    "\"\\u000d\"\n",
                "Terminal control escaped incorrectly");
        const ActionValue nullable{};
        Require(Take(FormatResult(nullable, OutputMode::Json)) ==
                    "{\"schema\":1,\"ok\":true,\"value\":null}\n",
                "Null JSON changed");
        const Error raw{ErrorCode::Conflict, "C:/secret", "private-token", "stale_revision"};
        Require(Take(FormatError(raw, OutputMode::Json)) ==
                    "{\"schema\":1,\"ok\":false,\"error\":{\"code\":\"conflict\",\"reason\":"
                    "\"stale_revision\"}}\n",
                "Raw application diagnostics reached JSON");
        const Error forged{ErrorCode::InvalidArguments, "secret", "12", "cli_invalid_scalar"};
        Require(Take(FormatError(forged, OutputMode::Json)) ==
                    "{\"schema\":1,\"ok\":false,\"error\":{\"code\":\"invalid_arguments\"}}\n",
                "Forged parser diagnostics were published");
    }

    void Bounds()
    {
        constexpr std::string_view envelope = "{\"schema\":1,\"ok\":true,\"value\":\"\"}\n";
        const auto bytes = MaxOutputBytes - envelope.size();
        auto text = std::string(bytes, 'x');
        Require(Take(FormatResult(ActionValue{text}, OutputMode::Json)).size() == MaxOutputBytes,
                "Exact publication cap should fit including LF");
        text.front() = '"';
        ErrorIs(FormatResult(ActionValue{text}, OutputMode::Json), ErrorCode::Unavailable,
                "outcome_unavailable");
        ErrorIs(FormatResult(ActionValue{std::string("\xff")}, OutputMode::Human),
                ErrorCode::Unavailable);
        ErrorIs(
            FormatResult(ActionValue{(std::numeric_limits<double>::infinity)()}, OutputMode::Json),
            ErrorCode::Unavailable);
        ErrorIs(FormatResult(ActionValue{ActionValue::Record{{"id", {}}, {"id", {}}}},
                             OutputMode::Json),
                ErrorCode::Unavailable);
        ActionValue deep;
        for (std::size_t i = 1; i < ActionCodecLimits::MaxDepth; ++i)
        {
            ActionValue::List child;
            child.push_back(std::move(deep));
            deep = ActionValue{std::move(child)};
        }
        Require(FormatResult(deep, OutputMode::Json).HasValue(), "Exact codec depth must fit");
        ActionValue::List extraLevel;
        extraLevel.push_back(std::move(deep));
        ErrorIs(FormatResult(ActionValue{std::move(extraLevel)}, OutputMode::Json),
                ErrorCode::Unavailable);
    }

    void HelpCatalog()
    {
        const auto dispatcher = MakeDispatcher();
        int approvals = 0;
        ActionRuntime runtime(*dispatcher,
                              {[&](std::string_view, const ActionId&, const InvocationContext&)
                               {
                                   ++approvals;
                                   return Result<void>::Success();
                               }});
        auto& registry = runtime.Registry();
        auto& authority = *registry.Authority();
        CounterService counter;
        const auto bound = Take(BindCounter(registry, counter));
        const auto principal =
            Take(authority.Issue("help", {.read = true, .mutateReversible = true}));
        const Caller caller{principal, "cli.help"};
        auto fixture = Take(registry.CreateScope());
        const auto id = Take(ActionId::Parse("fixture.advisory"));
        const ActionDescriptor descriptor{
            id, 1, "Advisory\x1b", {}, ActionValueKind::Int32, ActionRisk::Read};
        int calls = 0;
        bool revoke = false;
        bool mutate = false;
        const auto handler = [](const InvocationContext&, std::stop_token)
        {
            return Result<std::int32_t>::Success(1);
        };
        (void)Take(fixture.RegisterDescribed<std::int32_t()>(
            descriptor, handler, {},
            [&](const InvocationContext&)
            {
                ++calls;
                if (mutate)
                {
                    auto changed = descriptor;
                    changed.description = "Changed";
                    (void)Take(
                        fixture.UpdateDescribed<std::int32_t()>(std::move(changed), handler));
                }
                if (revoke)
                {
                    Require(authority.Revoke(principal), "Grant revocation failed");
                }
                return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
            }));
        const auto catalog = Take(FormatHelp(registry, caller, "tool"));
        Require(catalog.find("counter decrement") < catalog.find("counter increment") &&
                    catalog.find("counter reset") == std::string::npos &&
                    catalog.find("fixture advisory") != std::string::npos && calls == 0 &&
                    approvals == 0,
                "Top-level help order, policy or hooks changed");
        const std::array<std::string_view, 2> hidden{"counter", "reset"};
        ErrorIs(FormatHelp(registry, caller, "tool", hidden), ErrorCode::NotFound);
        const std::array<std::string_view, 2> increment{"counter", "increment"};
        const auto detail = Take(FormatHelp(registry, caller, "tool", increment));
        Require(detail.find("--amount <value>") != std::string::npos &&
                    detail.find("[1, 9223372036854775807]") != std::string::npos,
                "Declared Counter range or syntax missing from help");
        const std::array<std::string_view, 2> advisory{"fixture", "advisory"};
        const auto unavailable = Take(FormatHelp(registry, caller, "tool", advisory));
        Require(unavailable.find("Availability (advisory): unavailable") != std::string::npos &&
                    unavailable.find("\\u001b") != std::string::npos && calls == 1 &&
                    approvals == 0,
                "Detailed help did not bound advisory and text handling");
        mutate = true;
        ErrorIs(FormatHelp(registry, caller, "tool", advisory), ErrorCode::Conflict);
        Require(calls == 2 &&
                    Take(FormatHelp(registry, caller, "tool", advisory)).find("Changed") !=
                        std::string::npos,
                "Help presented a stale registration");

        (void)Take(fixture.UpdateDescribed<std::int32_t()>(descriptor, handler, {},
                                                           [&](const InvocationContext&)
                                                           {
                                                               Require(authority.Revoke(principal),
                                                                       "Grant revocation failed");
                                                               return Result<void>::Success();
                                                           }));
        ErrorIs(FormatHelp(registry, caller, "tool", advisory), ErrorCode::NotFound);
    }

    void HelpFormsAndPages()
    {
        const auto dispatcher = MakeDispatcher();
        ActionRuntime runtime(*dispatcher, {});
        auto& registry = runtime.Registry();
        auto scope = Take(registry.CreateScope());
        const Caller caller{Take(registry.Authority()->Issue("help", {.read = true})),
                            "help.forms"};
        constexpr ActionDefinition<void(std::optional<std::string>, std::int32_t,
                                        std::optional<std::vector<std::string>>)>
            forms{"fixture.forms",
                  "Optional arguments",
                  ActionRisk::Read,
                  {ActionParameter{"first"}, ActionParameter{"count"}, ActionParameter{"extra"}}};
        static constexpr std::array<std::string_view, 1> extensions{".txt"};
        constexpr ActionDefinition<void(std::filesystem::path)> file{
            "fixture.file",
            "Open a text file",
            ActionRisk::Read,
            {ActionParameter{"path"}},
            {ActionSemanticKind::FileOpen, extensions}};
        (void)Take(RegisterAction(
            scope, forms,
            [](std::optional<std::string>, std::int32_t, std::optional<std::vector<std::string>>)
            {
                return Result<void>::Success();
            }));
        (void)Take(RegisterAction(scope, file,
                                  [](std::filesystem::path)
                                  {
                                      return Result<void>::Success();
                                  }));
        const std::array<std::string_view, 2> formPath{"fixture", "forms"};
        const auto detailed = Take(FormatHelp(registry, caller, "tool", formPath));
        Require(
            detailed.find("fixture forms -- <value> <value>\n") != std::string::npos &&
                detailed.find(
                    "\"extra\" (optional, omitted is null): optional<list<UTF-8 string>> [JSON]") !=
                    std::string::npos,
            "Positional help disagrees with omission rules");
        const std::array<std::string_view, 2> filePath{"fixture", "file"};
        Require(Take(FormatHelp(registry, caller, "tool", filePath))
                        .find("File extensions: \".txt\"") != std::string::npos,
                "Declared file constraints are missing");

        for (std::size_t i = 0; i <= ActionQuery::DefaultLimit; ++i)
        {
            const auto action =
                ActionDescriptor{Take(ActionId::Parse("page.item" + std::to_string(i))),
                                 1,
                                 "A catalog row",
                                 {},
                                 ActionValueKind::Void,
                                 ActionRisk::Read};
            (void)Take(scope.RegisterDescribed<void()>(action,
                                                       [](const InvocationContext&, std::stop_token)
                                                       {
                                                           return Result<void>::Success();
                                                       }));
        }
        const auto checked = Take(FormatHelp(registry, caller, "tool"));
        auto large = ActionDescriptor{Take(ActionId::Parse("secret.hidden")),
                                      1,
                                      std::string(MaxOutputBytes + 1, 'x'),
                                      {},
                                      ActionValueKind::Void,
                                      ActionRisk::MutateDestructive};
        (void)Take(scope.RegisterDescribed<void()>(large,
                                                   [](const InvocationContext&, std::stop_token)
                                                   {
                                                       return Result<void>::Success();
                                                   }));
        Require(checked.find("page item9") != std::string::npos &&
                    Take(FormatHelp(registry, caller, "tool")) == checked,
                "Help paging omitted the last page or disclosed an oversized denied row");
        large.id = Take(ActionId::Parse("zz.oversize"));
        large.risk = ActionRisk::Read;
        (void)Take(scope.RegisterDescribed<void()>(std::move(large),
                                                   [](const InvocationContext&, std::stop_token)
                                                   {
                                                       return Result<void>::Success();
                                                   }));
        const auto truncated = Take(FormatHelp(registry, caller, "tool"));
        Require(truncated.starts_with(checked) &&
                    truncated.find("More commands") != std::string::npos &&
                    truncated.size() <= MaxOutputBytes,
                "An authorized row did not truncate cleanly");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Expected output, output_bounds or help");
        const std::string_view name(argv[1]);
        if (name == "output")
        {
            Output();
        }
        else if (name == "output_bounds")
        {
            Bounds();
        }
        else
        {
            Require(name == "help", "Unknown presentation fixture");
            HelpCatalog();
            HelpFormsAndPages();
        }
        return EXIT_SUCCESS;
    }
    catch (const Parity::Testing::CheckFailure& error)
    {
        std::cerr << error.Location().line() << ' ' << error.what() << '\n';
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
    }
    return EXIT_FAILURE;
}
