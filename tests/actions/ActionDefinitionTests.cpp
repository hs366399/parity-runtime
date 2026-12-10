#include <Parity/Actions/ActionBindings.h>
#include <Parity/Core/Log.h>

#include "Counter.h"
#include "Test.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace ActionDefinitionTest
{
    enum class Mode
    {
        Basic,
        Advanced,
    };
} // namespace ActionDefinitionTest

namespace Parity
{
    template <> struct ActionEnumTraits<ActionDefinitionTest::Mode>
    {
        using Mode = ActionDefinitionTest::Mode;
        static constexpr std::string_view Id = "test.mode";
        static constexpr std::array Symbols{ActionEnumSymbol{"basic", Mode::Basic},
                                            ActionEnumSymbol{"advanced", Mode::Advanced}};
    };
} // namespace Parity

namespace
{
    using namespace Parity;
    using ActionDefinitionTest::Mode;
    using Parity::Testing::Require;
    using SemanticKind = ActionSemanticKind;
    using OpenSignature = void(std::filesystem::path);
    constexpr std::array extensions{std::string_view{".wav"}, std::string_view{".Gz"}};
    constexpr ActionDefinition<OpenSignature> openFile{"example.open",
                                                       "Open an audio or archive file",
                                                       ActionRisk::MutateReversible,
                                                       {},
                                                       {SemanticKind::FileOpen, extensions}};

    template <typename T> T Take(Result<T> result)
    {
        if (const auto* error = result.TryError())
        {
            throw std::runtime_error(std::string(error->Reason().value_or(error->Message())));
        }
        return std::move(result).TakeValue();
    }

    template <typename T>
    void ErrorIs(const Result<T>& result, ErrorCode code, std::string_view reason = {})
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code && (reason.empty() || error->Reason() == reason),
                "Unexpected action definition outcome");
    }

    void Semantics()
    {
        constexpr ActionDefinition<void(std::int64_t)> number{
            "example.number",
            "Set the level",
            ActionRisk::MutateReversible,
            {ActionParameter{"", ActionNumericRange{std::int64_t{0}, std::int64_t{8}}}},
            {SemanticKind::SetNumber}};
        constexpr ActionDefinition<void(bool)> boolean{"example.boolean",
                                                       "Enable the effect",
                                                       ActionRisk::MutateReversible,
                                                       {},
                                                       {SemanticKind::SetBool}};
        constexpr ActionDefinition<void(Mode)> mode{"example.mode",
                                                    "Set the mode",
                                                    ActionRisk::MutateReversible,
                                                    {},
                                                    {SemanticKind::SetEnum}};
        constexpr ActionDefinition<void(std::uint64_t)> selection{"example.select",
                                                                  "Select a row",
                                                                  ActionRisk::MutateReversible,
                                                                  {},
                                                                  {SemanticKind::Select}};
        constexpr ActionDefinition<std::vector<std::uint64_t>(std::uint32_t)> query{
            "example.query",
            "Read selected rows",
            ActionRisk::Read,
            {ActionParameter{"limit"}},
            {SemanticKind::Query}};
        const auto catalog =
            Take(ExtractActionDescriptors(selection, openFile, mode, number, query, boolean));
        Require(catalog.size() == 6 && std::ranges::all_of(catalog,
                                                           [](const auto& item)
                                                           {
                                                               return item.arguments.size() == 1;
                                                           }),
                "Expected all six semantic descriptors with one argument apiece");
        const auto& args = catalog[1].arguments.front();
        Require(catalog[0].arguments.front().name == "value" && args.typeDetails &&
                    args.typeDetails->names == std::vector<std::string>{"basic", "advanced"} &&
                    catalog[2].arguments.front().name == "value" &&
                    catalog[2].arguments.front().range ==
                        number.Declaration().parameters.front().range &&
                    catalog[3].arguments.front().name == "path" &&
                    catalog[3].semantics.fileExtensions.size() == 2 &&
                    catalog[4].arguments.front().name == "limit" &&
                    catalog[4].result == ActionValueKind::List &&
                    catalog[5].arguments.front().name == "id",
                "Standard semantics changed names, constraints or schema kinds");

        constexpr ActionDefinition<void(bool)> wrongKind{"example.bad",
                                                         "A mismatched assumption",
                                                         ActionRisk::Read,
                                                         {},
                                                         {SemanticKind::SetNumber}};
        constexpr ActionDefinition<void()> voidQuery{"example.invalidquery",
                                                     "A query with no result",
                                                     ActionRisk::Read,
                                                     {},
                                                     {SemanticKind::Query}};
        ErrorIs(wrongKind.Describe(), ErrorCode::InvalidArguments);
        ErrorIs(voidQuery.Describe(), ErrorCode::InvalidArguments);
    }

    ActionValue::Record PathValue(std::string text)
    {
        return {{"path", ActionValue{std::move(text)}}};
    }

    void FileValidation()
    {
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        ActionRegistry registry(ActionPolicy{});
        auto scope = Take(registry.CreateScope());
        unsigned calls = 0;
        const auto native = Take(RegisterAction(scope, openFile,
                                                [&](const std::filesystem::path&)
                                                {
                                                    ++calls;
                                                    return Result<void>::Success();
                                                }));
        const auto named = Take(registry.FindNamed(Take(ActionId::Parse("example.open"))));
        InvocationContext context;
        ErrorIs(named.Invoke(*dispatcher, context, {}), ErrorCode::PermissionDenied,
                "action_denied");
        context.principal = Take(registry.Authority()->Issue("owner", {.mutateReversible = true}));
        Require(native.Invoke(*dispatcher, context, "media.WAV").HasValue() &&
                    named.Invoke(*dispatcher, context, PathValue("media.tar.Gz")).HasValue(),
                "Valid final extension was rejected");
        for (const std::string_view text :
             {"private/secret.txt", ".wav", "folder/track.", "x.wav.txt"})
        {
            ErrorIs(native.Invoke(*dispatcher, context, std::filesystem::path(text)),
                    ErrorCode::InvalidArguments, "file_extension_not_allowed");
            const auto result = named.Invoke(*dispatcher, context, PathValue(std::string(text)));
            ErrorIs(result, ErrorCode::InvalidArguments, "file_extension_not_allowed");
            Require(result.GetError().Details().value_or("").find(text) == std::string_view::npos,
                    "An extension failure included a caller-supplied path");
        }
        ErrorIs(native.Invoke(*dispatcher, context, {}), ErrorCode::InvalidArguments, "empty_path");
        ErrorIs(named.Invoke(*dispatcher, context, PathValue("")), ErrorCode::InvalidArguments,
                "empty_path");
        Require(calls == 2, "A rejected file reached the handler");

        auto replacement = Take(openFile.Describe());
        const ActionRef<OpenSignature>::Handler handler =
            [](const auto&, std::stop_token, const auto&)
        {
            return Result<void>::Success();
        };
        replacement.semantics.fileExtensions = {".wav", ".WAV"};
        ErrorIs(scope.UpdateDescribed<OpenSignature>(replacement, handler),
                ErrorCode::InvalidArguments);
        replacement.semantics.fileExtensions.assign(17, ".a");
        ErrorIs(scope.UpdateDescribed<OpenSignature>(replacement, handler),
                ErrorCode::InvalidArguments);
        replacement.semantics.fileExtensions = {".", ".flac"};
        ErrorIs(scope.UpdateDescribed<OpenSignature>(replacement, handler),
                ErrorCode::InvalidArguments);
        replacement.semantics.fileExtensions = {".0123456789012345"};
        ErrorIs(scope.UpdateDescribed<OpenSignature>(replacement, handler),
                ErrorCode::InvalidArguments);
        replacement.semantics.fileExtensions = {".flac", ".c++"};
        ErrorIs(scope.UpdateDescribed<OpenSignature>(replacement, handler), ErrorCode::Conflict);
        ++replacement.schemaRevision;
        const auto updated =
            Take(scope.UpdateDescribed<OpenSignature>(std::move(replacement), handler));
        Require(updated.Invoke(*dispatcher, context, "media.FLAC").HasValue() &&
                    updated.Invoke(*dispatcher, context, "test.C++").HasValue(),
                "Higher revision did not apply the new filter");
        ErrorIs(updated.Invoke(*dispatcher, context, "media.wav"), ErrorCode::InvalidArguments,
                "file_extension_not_allowed");

        constexpr ActionDefinition<OpenSignature> anyFile{"example.any",
                                                          "Accept any nonempty path",
                                                          ActionRisk::MutateReversible,
                                                          {},
                                                          {SemanticKind::FileOpen}};
        const auto unfiltered = Take(RegisterContextAction(
            scope, anyFile,
            [](const InvocationContext&, std::stop_token, const std::filesystem::path&)
            {
                return Result<void>::Success();
            }));
        ErrorIs(unfiltered.Invoke(*dispatcher, context, {}), ErrorCode::InvalidArguments,
                "empty_path");
        Require(unfiltered.Invoke(*dispatcher, context, "README").HasValue(),
                "An empty extension list rejected a nonempty extensionless path");
    }

    void Extraction()
    {
        const auto extracted = Take(Examples::DescribeCounterActions());
        ActionRegistry registry;
        Examples::CounterService service;
        auto binding = Take(Examples::BindCounter(registry, service));
        const auto live = Take(registry.Query());
        Require(extracted == live.actions && extracted.size() == 4 && live.totalMatches == 4 &&
                    !live.next && extracted.front().id.Text() == Examples::CounterDecrement &&
                    extracted.front().arguments.front().name == "amount",
                "Counter isn't described identically from the application list and registry");
        Require(service.Value() == 0 && service.Revision() == 0,
                "Descriptor materialization affected the live service");
        Require(binding.Close().HasValue() && Take(registry.Query()).actions.empty() &&
                    extracted.size() == 4,
                "The extracted inventory did not outlive registration scope closure");
        ErrorIs(ExtractActionDescriptors(openFile, openFile), ErrorCode::Conflict,
                "duplicate_action_id");
        Require(Take(ExtractActionDescriptors()).empty(), "An empty inventory produced an action");

        constexpr std::array duplicateNames{ActionParameter{"name"}, ActionParameter{"name"}};
        constexpr ActionDefinition<void(bool, bool)> invalid{
            "example.twice", "Duplicate parameter names", ActionRisk::Read, duplicateNames};
        ErrorIs(ExtractActionDescriptors(openFile, invalid), ErrorCode::InvalidArguments);
    }

    void Bindings()
    {
        struct Service
        {
            int factoryCalls = 0;
            std::int64_t total = 0;
            bool available = false;

            Result<std::int64_t> Add(const InvocationContext& context, std::stop_token stop,
                                     const std::int64_t& value)
            {
                Require(context.invocationId == "managed.test" && !stop.stop_requested(),
                        "contextual member received the wrong invocation");
                total += value;
                return Result<std::int64_t>::Success(total);
            }
        };

        using Signature = std::int64_t(std::int64_t);
        constexpr ActionDefinition<Signature> add{"binding.add",
                                                  "Add a number",
                                                  ActionRisk::MutateReversible,
                                                  {ActionParameter{"number"}}};
        const auto options = [](Service& service)
        {
            ++service.factoryCalls;
            return ActionBindingOptions<Signature>{
                [](const InvocationContext&, const std::int64_t& value)
                {
                    if (value < 0)
                    {
                        return Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                    }
                    return Result<void>::Success();
                },
                [&service](const InvocationContext&)
                {
                    return service.available
                               ? Result<void>::Success()
                               : Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
                },
                [&service]
                {
                    return Result<std::uint64_t>::Success(
                        static_cast<std::uint64_t>(service.total));
                }};
        };
        const auto inventory = MakeActionBindings(BindContextAction(add, &Service::Add, options));
        const auto id = Take(ActionId::Parse("binding.add"));
        Service service;
        ActionRegistry registry;
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        Require(Take(ExtractActionDescriptors(inventory)).size() == 1 && service.factoryCalls == 0,
                "descriptor extraction touched live options");

        constexpr ActionDefinition<void()> fault{"binding.fault", "Refuse to bind",
                                                 ActionRisk::Read};
        const auto failOptions = [](Service& target) -> ActionBindingOptions<void()>
        {
            if (!target.available)
            {
                throw std::runtime_error("injected options fault");
            }
            return {};
        };
        const auto failing = MakeActionBindings(BindContextAction(add, &Service::Add, options),
                                                BindAction(
                                                    fault,
                                                    []
                                                    {
                                                        return Result<void>::Success();
                                                    },
                                                    failOptions));
        ErrorIs(RegisterActionBindings(registry, service, failing), ErrorCode::InternalError);
        Require(service.factoryCalls == 1 && !registry.Find<Signature>(id),
                "a factory failure left the first registration active");

        auto scope = Take(RegisterActionBindings(registry, service, inventory));
        const auto handle = Take(registry.Find<Signature>(id));
        Require(service.factoryCalls == 2, "each live bind must run its factory once");
        InvocationContext context{};
        context.invocationId = "managed.test";
        ErrorIs(handle.Invoke(*dispatcher, context, 2), ErrorCode::Unavailable);
        service.available = true;
        context.expectedRevision = 1;
        ErrorIs(handle.Invoke(*dispatcher, context, 2), ErrorCode::Conflict);
        context.expectedRevision = 0;
        ErrorIs(handle.Invoke(*dispatcher, context, -1), ErrorCode::InvalidArguments);
        Require(Take(handle.Invoke(*dispatcher, context, 2)) == 2,
                "contextual member did not bind");
        scope.Close().Value();
        auto replacement = Take(RegisterActionBindings(registry, service, inventory));
        context.expectedRevision = 2;
        Require(!handle.Invoke(*dispatcher, context, 2) && service.total == 2,
                "a retired reference reached the replacement handler");

        const auto missing =
            MakeActionBindings(BindAction(fault, static_cast<Result<void> (*)()>(nullptr)));
        ErrorIs(RegisterActionBindings(registry, service, missing), ErrorCode::InvalidArguments);
        const auto missingOptions = MakeActionBindings(BindAction(
            fault,
            []
            {
                return Result<void>::Success();
            },
            static_cast<ActionBindingOptions<void()> (*)(Service&)>(nullptr)));
        ErrorIs(RegisterActionBindings(registry, service, missingOptions),
                ErrorCode::InvalidArguments);
    }

    void Benchmark()
    {
        constexpr int repetitions = 16384;
        std::size_t checksum = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < repetitions; ++i)
        {
            const auto catalog = Take(Examples::DescribeCounterActions());
            checksum += catalog.size() + catalog.front().id.Text().size();
        }
        const auto elapsed =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
        std::cout << "extract_ns\t" << elapsed.count() / repetitions << "\tdescriptor_bytes\t"
                  << sizeof(ActionDescriptor) << "\tdeclaration_bytes\t"
                  << sizeof(ActionDeclaration) << "\tchecksum\t" << checksum << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify semantics, file, extraction, bindings or benchmark");
        const auto quiet = Logger::BindCallback(
            [](auto, auto)
            {
            });
        const std::string_view test(argv[1]);
        if (test == "semantics")
        {
            Semantics();
        }
        else if (test == "file")
        {
            FileValidation();
        }
        else if (test == "benchmark")
        {
            Benchmark();
        }
        else if (test == "bindings")
        {
            Bindings();
        }
        else
        {
            Require(test == "extraction", "Unknown action definition test");
            Extraction();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
