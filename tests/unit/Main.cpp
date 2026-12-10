#include <Parity/Parity.h>

#include "DelegateEventTests.h"
#include "ObjectManagerTests.h"
#include "ObjectRegistryTests.h"
#include "Test.h"
#include <array>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>

namespace
{
    using Parity::Testing::CheckFailure;
    using Parity::Testing::Require;

    void VerifyMetadata()
    {
#if defined(_WIN32)
        Require(Parity::CurrentPlatform == Parity::Platform::Windows,
                "Windows platform was misidentified");
#elif defined(__linux__) && !defined(__ANDROID__)
        Require(Parity::CurrentPlatform == Parity::Platform::Linux,
                "Linux platform was misidentified");
#endif

#if defined(__clang__)
        Require(Parity::CurrentCompiler == Parity::Compiler::Clang,
                "Clang compiler was misidentified");
#elif defined(_MSC_VER)
        Require(Parity::CurrentCompiler == Parity::Compiler::Msvc,
                "MSVC compiler was misidentified");
#elif defined(__GNUC__)
        Require(Parity::CurrentCompiler == Parity::Compiler::Gcc, "GCC compiler was misidentified");
#endif

        Require(Parity::VersionMajor >= 0 && Parity::VersionMinor >= 0 && Parity::VersionPatch >= 0,
                "Version components must be nonnegative");
        Require(!Parity::VersionString.empty(), "Generated version string is empty");
    }

    void VerifyResultValues()
    {
        auto result = Parity::Result<int>::Success(42);
        Require(result.HasValue() && result.TryError() == nullptr, "Success should carry no error");
        auto* value = result.TryValue();
        Require(value != nullptr && *value == 42, "Success should expose its value");
        *value = 12;
        const auto copied = result;
        Require(copied.TryValue() != nullptr && *copied.TryValue() == 12,
                "Copying a result should preserve its updated value");

        auto owning = Parity::Result<std::unique_ptr<int>>::Success(std::make_unique<int>(7));
        const auto moved = std::move(owning);
        const auto* pointer = moved.TryValue();
        Require(pointer != nullptr && *pointer && **pointer == 7,
                "Moving a result should transfer its move-only value");

        const auto completion = Parity::Result<void>::Success();
        Require(completion.HasValue() && completion.TryError() == nullptr,
                "Void success should represent completion without an error");
    }

    void VerifyResultErrors()
    {
        const auto failed = []
        {
            std::string message = "missing item";
            std::string details = "lookup context";
            Parity::Error input{Parity::ErrorCode::NotFound, message, details, "test_failure"};
            const auto snapshot = Parity::Result<int>::Failure(input);
            message.clear();
            details.clear();
            input = {};
            return snapshot;
        }();

        Require(!failed.HasValue() && failed.TryValue() == nullptr,
                "Failure should carry no value");
        const auto* error = failed.TryError();
        Require(error != nullptr && error->Code() == Parity::ErrorCode::NotFound,
                "Failure should expose its typed error code");
        Require(error->Message() == "missing item" && error->Details() == "lookup context" &&
                    error->Reason() == "test_failure",
                "Failure should own the error message and details");

        const auto incomplete = Parity::Result<void>::Failure(
            {Parity::ErrorCode::Cancelled, "operation cancelled", {}});
        const auto* voidError = incomplete.TryError();
        Require(!incomplete.HasValue() && voidError != nullptr &&
                    voidError->Code() == Parity::ErrorCode::Cancelled && !voidError->Details(),
                "Void failure should support an error without details");
        Require(!failed && &failed.GetError() == error, "checked Error access differed");
        auto movable = Parity::Result<std::unique_ptr<int>>::Success(std::make_unique<int>(2));
        Require(movable && **movable == 2 && *std::move(movable).TakeValue() == 2,
                "checked access did not preserve a move-only value");
        try
        {
            static_cast<void>(failed.Value());
            Require(false, "checked value access accepted a failure");
        }
        catch (const std::bad_variant_access&)
        {
        }
    }

    void VerifyLogging()
    {
        class ProbeSink final : public Parity::ILogSink
        {
        public:
            void Write(Parity::LogSeverity severity, std::string_view message) noexcept override
            {
                matched = severity == Parity::LogSeverity::Info && message == "explicit sink";
                ++calls;
            }

            int calls = 0;
            bool matched = false;
        } sink;

        const Parity::Logger logger(sink);
        std::string callbackMessage;
        auto callbackSeverity = Parity::LogSeverity::Info;
        int callbackCalls = 0;
        const auto binding = Parity::Logger::BindCallback(
            [&](auto severity, auto message)
            {
                callbackSeverity = severity;
                callbackMessage = message;
                ++callbackCalls;
            });

        logger.Log(Parity::LogSeverity::Info, "explicit sink");
        PR_LOG_WARN("literal {message}");
        Require(sink.calls == 1 && sink.matched, "Instance logging should write only to its sink");
        Require(callbackCalls == 1 && callbackSeverity == Parity::LogSeverity::Warning &&
                    callbackMessage == "literal {message}",
                "Macro logging should forward severity and literal text to the callback");

        const auto previous = Parity::Logger::SetMinimumSeverity(Parity::LogSeverity::Warning);
        int evaluated = 0;
        const auto message = [&]
        {
            ++evaluated;
            return "filter probe";
        };
        PR_LOG_TRACE(message());
        PR_LOG_DEBUG(message());
        PR_LOG_INFO(message());
        Parity::Logger::LogMessage(Parity::LogSeverity::Info, "filtered direct call");
        const bool traceDisabled = !Parity::Logger::IsEnabled(Parity::LogSeverity::Trace);
        PR_LOG_WARN(message());
        logger.Log(Parity::LogSeverity::Info, "explicit sink");
        Parity::Logger::SetMinimumSeverity(previous);
        Require(previous == Parity::LogSeverity::Trace && traceDisabled && evaluated == 1 &&
                    callbackCalls == 2 && callbackMessage == "filter probe" && sink.calls == 2,
                "The default filter must lazily gate ordered severities without changing sinks");
    }

    void VerifyObjectHandles()
    {
        using Parity::ObjectHandle;
        constexpr ObjectHandle invalid;
        constexpr ObjectHandle first{0, 1};
        constexpr ObjectHandle nextSlot{1, 1};
        constexpr ObjectHandle nextGeneration{0, 2};
        static_assert(sizeof(ObjectHandle) == 8);
        static_assert(!invalid.IsValid());
        static_assert(!ObjectHandle{ObjectHandle::InvalidIndex, 1}.IsValid());
        static_assert(!ObjectHandle{0, ObjectHandle::InvalidGeneration}.IsValid());
        static_assert(first.IsValid() && first != nextSlot && first != nextGeneration);
        static_assert(
            ObjectHandle{ObjectHandle::InvalidIndex - 1, ObjectHandle::InvalidIndex}.IsValid());

        const std::unordered_set<ObjectHandle> handles{first, nextSlot, nextGeneration, first};
        Require(handles.size() == 3 && handles.contains(ObjectHandle{0, 1}) &&
                    handles.contains(nextSlot) && handles.contains(nextGeneration),
                "Hashed lookup should use handle index and generation");
    }

    void VerifyObjectRefs()
    {
        using Parity::ObjectRef;
        using Parity::Detail::ObjectRegistryIdentity;
        struct Target;
        constexpr Parity::ObjectHandle handle{7, 2};
        constexpr Parity::ObjectHandle nextGeneration{7, 3};
        const ObjectRef<Target> empty;

        std::optional<ObjectRegistryIdentity> registry(std::in_place);
        const auto first = registry->MakeRef<Target>(handle);
        const auto copy = first;
        Require(empty.IsNull() && !empty.HasLiveRegistry() && !empty.GetHandle().IsValid(),
                "A default reference should be null");
        Require(registry->MakeRef<Target>({7, 0}) == empty,
                "An invalid handle should produce a null reference");
        Require(!first.IsNull() && first.HasLiveRegistry() && first.GetHandle() == handle,
                "A bound reference should preserve its handle and observe its registry");
        Require(first == copy && first == registry->MakeRef<Target>(handle) &&
                    first != registry->MakeRef<Target>(nextGeneration),
                "References in one registry should compare by handle");

        const ObjectRegistryIdentity otherRegistry;
        Require(first != otherRegistry.MakeRef<Target>(handle),
                "Identical handle bits across live registries must stay distinct");
        registry.reset();
        Require(!first.HasLiveRegistry() && !first.IsNull() && first == copy && first != empty,
                "An expired reference should preserve its identity and remain distinct from null");
        registry.emplace();
        const auto replacement = registry->MakeRef<Target>(handle);
        Require(first != replacement && !first.HasLiveRegistry() && replacement.HasLiveRegistry(),
                "A registry recreated in the same storage must have a separate identity");
        registry.reset();
        Require(first != replacement,
                "Expired references from separate registries must stay distinct");
    }

    void VerifyObjectRegistryReuse()
    {
        int first = 1;
        int second = 2;
        int third = 3;
        int fourth = 4;
        Parity::ObjectRegistry registry;
        const auto firstRegistration = registry.Register(first);
        const auto secondRegistration = registry.Register(second);
        const auto* firstRef = firstRegistration.TryValue();
        const auto* secondRef = secondRegistration.TryValue();
        Require(firstRef && secondRef, "Registering live objects should succeed");
        Require(registry.Resolve(*firstRef) == &first && registry.Resolve(*secondRef) == &second,
                "Registration should resolve to the original borrowed addresses");
        Require(registry.Unregister(*firstRef) && registry.Unregister(*secondRef),
                "Unregistration should release both slots");
        Require(!registry.Unregister(*firstRef) && registry.Resolve(*firstRef) == nullptr,
                "A released slot should immediately reject its old reference");

        const auto thirdRegistration = registry.Register(third);
        const auto fourthRegistration = registry.Register(fourth);
        const auto* thirdRef = thirdRegistration.TryValue();
        const auto* fourthRef = fourthRegistration.TryValue();
        Require(thirdRef && fourthRef, "Each free slot should be reusable");
        const auto firstHandle = firstRef->GetHandle();
        const auto secondHandle = secondRef->GetHandle();
        Require(thirdRef->GetHandle() ==
                        Parity::ObjectHandle{secondHandle.index, secondHandle.generation + 1} &&
                    fourthRef->GetHandle() ==
                        Parity::ObjectHandle{firstHandle.index, firstHandle.generation + 1},
                "The free list should reuse both indices with incremented generations");
        Require(registry.Resolve(*firstRef) == nullptr && registry.Resolve(*secondRef) == nullptr &&
                    !registry.Unregister(*secondRef) && registry.Resolve(*thirdRef) == &third &&
                    registry.Resolve(*fourthRef) == &fourth,
                "Old references must stay stale after reuse");
        Require(registry.Unregister(*thirdRef) && registry.Unregister(*fourthRef),
                "Fresh references should release their slots");
    }

    void VerifyObjectRegistryCapacity()
    {
        using Parity::ObjectRegistry;
        static_assert(ObjectRegistry::DefaultInitialCapacity == 1024);
        constexpr std::size_t objectCount = ObjectRegistry::DefaultInitialCapacity + 17;

        const auto verifyGrowth = [](ObjectRegistry& registry)
        {
            std::array<int, objectCount> objects{};
            std::array<Parity::ObjectRef<int>, objectCount> refs;
            for (std::size_t i = 0; i < objects.size(); ++i)
            {
                const auto registration = registry.Register(objects[i]);
                const auto* ref = registration.TryValue();
                Require(ref && ref->GetHandle().index == i && ref->GetHandle().generation == 1,
                        "Reserving storage should preserve first-use indices and generations");
                refs[i] = *ref;
            }

            for (std::size_t i = 0; i < objects.size(); ++i)
            {
                Require(registry.Resolve(refs[i]) == &objects[i],
                        "References should resolve to the original addresses after slot growth");
            }

            const auto firstHandle = refs.front().GetHandle();
            Require(registry.Unregister(refs.front()), "A slot should be reusable after growth");
            const auto replacement = registry.Register(objects.front());
            const auto* replacementRef = replacement.TryValue();
            Require(
                replacementRef &&
                    replacementRef->GetHandle() ==
                        Parity::ObjectHandle{firstHandle.index, firstHandle.generation + 1} &&
                    registry.Resolve(refs.front()) == nullptr &&
                    registry.Resolve(*replacementRef) == &objects.front() &&
                    registry.Unregister(*replacementRef),
                "Reuse after growth should advance the generation and reject the stale reference");
            for (std::size_t i = 1; i < refs.size(); ++i)
            {
                Require(registry.Unregister(refs[i]),
                        "Remaining live slots should still unregister");
            }
        };

        ObjectRegistry registry;
        verifyGrowth(registry);
        constexpr std::array<std::size_t, 2> capacities{0, 4};
        for (const auto capacity : capacities)
        {
            const auto created = ObjectRegistry::Create(capacity);
            const auto* instance = created.TryValue();
            Require(instance && *instance, "Zero and small custom capacities should be accepted");
            verifyGrowth(**instance);
        }

        const auto tooLarge = ObjectRegistry::Create((std::numeric_limits<std::size_t>::max)());
        const auto* error = tooLarge.TryError();
        Require(
            error && error->Code() == Parity::ErrorCode::InvalidArguments,
            "A capacity beyond the handle or vector limit should fail without allocating slots");
    }

    void VerifyObjectRegistryIdentityAndTypes()
    {
        struct Base
        {
        };
        struct Sample : Base
        {
        };
        Sample first;
        Sample second;
        Parity::ObjectRef<Sample> expired;
        {
            Parity::ObjectRegistry registry;
            const auto firstRegistration = registry.Register(first);
            const auto* firstRef = firstRegistration.TryValue();
            Require(firstRef && firstRef->HasLiveRegistry(),
                    "A registry should issue live references");
            Require(registry.Resolve(*firstRef) == &first &&
                        registry.ResolveAs<Sample>(*firstRef) == &first &&
                        registry.ResolveAs<Base>(*firstRef) == nullptr &&
                        registry.ResolveAs<int>(*firstRef) == nullptr,
                    "Resolution should require the exact registered type");
            expired = *firstRef;
            Require(registry.Unregister(*firstRef),
                    "Unregistering the borrowed object should succeed");
        }

        Parity::ObjectRegistry registry;
        const auto secondRegistration = registry.Register(second);
        const auto* secondRef = secondRegistration.TryValue();
        Require(
            secondRef && expired.GetHandle() == secondRef->GetHandle() &&
                !expired.HasLiveRegistry() && registry.Resolve(expired) == nullptr &&
                !registry.Unregister(expired),
            "An expired reference must remain invalid in a registry that reuses the handle bits");
        const Parity::ObjectRef<Sample> empty;
        Require(registry.Resolve(empty) == nullptr && !registry.Unregister(empty),
                "The null reference must be rejected");
        Parity::ObjectRegistry anotherRegistry;
        const auto otherRegistration = anotherRegistry.Register(first);
        const auto* otherRef = otherRegistration.TryValue();
        Require(otherRef && secondRef->GetHandle() == otherRef->GetHandle() &&
                    registry.Resolve(*otherRef) == nullptr && !registry.Unregister(*otherRef) &&
                    registry.Resolve(*secondRef) == &second,
                "Matching handle bits from a live foreign registry must be rejected");
        Require(registry.Unregister(*secondRef) && anotherRegistry.Unregister(*otherRef),
                "Each registry should still resolve and release its own object");
    }

    void VerifyTypeRegistry()
    {
        struct Widget : Parity::Object
        {
        };
        struct Panel : Widget
        {
        };
        struct Other : Parity::Object
        {
        };

        Parity::TypeRegistry registry;
        const auto* root = registry.Find<Parity::Object>();
        Require(root && root->GetId() == "parity.object" && root->GetBase() == nullptr &&
                    registry.Find("parity.object") == root,
                "The registry should have one built-in root descriptor");

        const auto missingBase = registry.Register<Panel, Widget>("studio.panel");
        Require(missingBase.TryError() &&
                    missingBase.TryError()->Code() == Parity::ErrorCode::NotFound &&
                    registry.Find<Panel>() == nullptr && registry.Find("studio.panel") == nullptr,
                "A missing base should leave both registry indexes unchanged");
        const auto invalid = registry.Register<Other>("studio..other");
        Require(invalid.TryError() &&
                    invalid.TryError()->Code() == Parity::ErrorCode::InvalidArguments &&
                    registry.Find<Other>() == nullptr,
                "A malformed qualified ID should be rejected");

        const auto widgetRegistration = registry.Register<Widget>("studio.widget");
        const auto* widget = registry.Find<Widget>();
        Require(widget && widgetRegistration.TryValue() &&
                    *widgetRegistration.TryValue() == widget &&
                    registry.Find("studio.widget") == widget,
                "Registration and both lookup forms should share one descriptor");

        std::string id = "studio.panel";
        const auto panelRegistration = registry.Register<Panel, Widget>(id);
        id.assign("changed");
        const auto* panel = registry.Find<Panel>();
        Panel instance;
        const Parity::Object& object = instance;
        Require(panel && panelRegistration.TryValue() && *panelRegistration.TryValue() == panel &&
                    registry.Find("studio.panel") == panel && registry.Find(object) == panel &&
                    panel->GetId() == "studio.panel",
                "The registry should own the ID and find the descriptor by dynamic native type");
        Require(panel->GetBase() == widget && widget->GetBase() == root && panel->IsA(*panel) &&
                    panel->IsA(*widget) && panel->IsA(*root) && !widget->IsA(*panel),
                "The descriptor should expose the declared managed base chain");
        const Other unrelated;
        Require(registry.Find(unrelated) == nullptr,
                "An unregistered native type should be absent");

        const auto duplicateId = registry.Register<Other>("studio.widget");
        const auto duplicateType = registry.Register<Widget>("studio.renamed");
        Require(duplicateId.TryError() &&
                    duplicateId.TryError()->Code() == Parity::ErrorCode::Conflict &&
                    duplicateType.TryError() &&
                    duplicateType.TryError()->Code() == Parity::ErrorCode::Conflict,
                "Duplicate stable IDs and duplicate native types should fail");
        Require(registry.Find<Other>() == nullptr && registry.Find("studio.renamed") == nullptr &&
                    registry.Find<Widget>() == widget && registry.Find<Panel>() == panel,
                "Duplicate rejection should preserve the original descriptors and indexes");
        const auto otherRegistration = registry.Register<Other>("studio.renamed");
        Require(otherRegistration.HasValue(), "A failed registration should reserve neither key");

        Parity::TypeRegistry anotherRegistry;
        const auto otherWidget = anotherRegistry.Register<Widget>("studio.widget");
        const auto* separateDescriptor = anotherRegistry.Find<Widget>();
        Require(otherWidget.HasValue() && separateDescriptor && separateDescriptor != widget &&
                    !panel->IsA(*separateDescriptor),
                "Descriptors and ancestry should belong to one application registry");
    }

    void VerifyManagedObjectResolution()
    {
        struct Leading
        {
            virtual ~Leading() = default;
            int value = 0;
        };
        struct Widget : Parity::Object
        {
        };
        struct Panel : Leading, Widget
        {
        };
        struct Other : Widget
        {
        };

        Panel panel;
        Widget& widget = panel;
        int plain = 42;
        Parity::ObjectRegistry registry;
        const auto registration = registry.Register(widget);
        const auto plainRegistration = registry.Register(plain);
        const auto* ref = registration.TryValue();
        const auto* plainRef = plainRegistration.TryValue();
        Require(ref && plainRef, "Managed and plain borrowed objects should both register");
        Require(registry.Resolve(*ref) == &widget &&
                    registry.ResolveAs<Parity::Object>(*ref) ==
                        static_cast<Parity::Object*>(&panel) &&
                    registry.ResolveAs<Panel>(*ref) == &panel &&
                    registry.ResolveAs<Other>(*ref) == nullptr,
                "Managed lookup should adjust base and derived addresses and reject a wrong type");
        Require(registry.ResolveAs<int>(*ref) == nullptr &&
                    registry.ResolveAs<Widget>(*plainRef) == nullptr &&
                    registry.Resolve(*plainRef) == &plain,
                "Managed and plain slots should enforce their own checking paths");
        Require(registry.Unregister(*ref) && registry.ResolveAs<Panel>(*ref) == nullptr &&
                    registry.Unregister(*plainRef),
                "Unregistering a managed slot should make inheritance-aware lookup stale");
    }

#if defined(NDEBUG)
    void VerifyObjectRegistryWrongThread()
    {
        int first = 1;
        int other = 2;
        Parity::ObjectRegistry registry;
        const auto registration = registry.Register(first);
        const auto* ref = registration.TryValue();
        Require(ref != nullptr, "The owner thread should be able to register an object");

        bool rejected = false;
        std::jthread worker(
            [&]
            {
                const auto invalidRegistration = registry.Register(other);
                const auto* error = invalidRegistration.TryError();
                rejected = error && error->Code() == Parity::ErrorCode::PermissionDenied &&
                           registry.Resolve(*ref) == nullptr && !registry.Unregister(*ref);
            });
        worker.join();
        Require(rejected,
                "Release registry operations should reject a call from a different thread");
        Require(registry.Resolve(*ref) == &first && registry.Unregister(*ref),
                "A rejected call must leave the owner thread's slot intact");
    }

    void VerifyTypeRegistryWrongThread()
    {
        struct Widget : Parity::Object
        {
        };
        const Widget widget;
        Parity::TypeRegistry registry;
        bool rejected = false;
        std::jthread worker(
            [&]
            {
                const auto registration = registry.Register<Widget>("studio.widget");
                const auto* error = registration.TryError();
                rejected = error && error->Code() == Parity::ErrorCode::PermissionDenied &&
                           registry.Find<Parity::Object>() == nullptr &&
                           registry.Find("parity.object") == nullptr &&
                           registry.Find(widget) == nullptr;
            });
        worker.join();
        Require(rejected && registry.Register<Widget>("studio.widget").HasValue(),
                "Wrong-thread calls should leave the type registry unchanged");
    }
#endif

    void VerifyTestAssertions()
    {
        try
        {
            Require(false, "intentional failure");
        }
        catch (const CheckFailure& failure)
        {
            if (std::string_view(failure.what()) == "intentional failure")
            {
                return;
            }
            throw;
        }
        throw std::logic_error("Test assertion returned without a failure");
    }

    struct TestCase
    {
        std::string_view name;
        void (*run)();
    };

    constexpr std::array tests{
        TestCase{"metadata", VerifyMetadata},
        TestCase{"result_values", VerifyResultValues},
        TestCase{"result_errors", VerifyResultErrors},
        TestCase{"logging", VerifyLogging},
        TestCase{"assertions_enabled", VerifyTestAssertions},
        TestCase{"delegate", Parity::Testing::VerifyDelegate},
        TestCase{"event_arguments", Parity::Testing::VerifyEventArguments},
        TestCase{"event_connections", Parity::Testing::VerifyEventConnections},
        TestCase{"event_dispatch", Parity::Testing::VerifyEventDispatch},
        TestCase{"event_retirement", Parity::Testing::VerifyEventRetirement},
        TestCase{"managed_event_lifetime", Parity::Testing::VerifyManagedEventLifetime},
        TestCase{"managed_event_dispatch", Parity::Testing::VerifyManagedEventDispatch},
        TestCase{"object_handles", VerifyObjectHandles},
        TestCase{"object_refs", VerifyObjectRefs},
        TestCase{"object_registry_reuse", VerifyObjectRegistryReuse},
        TestCase{"object_registry_capacity", VerifyObjectRegistryCapacity},
        TestCase{"object_registry_identity_and_types", VerifyObjectRegistryIdentityAndTypes},
        TestCase{"type_registry", VerifyTypeRegistry},
        TestCase{"managed_object_resolution", VerifyManagedObjectResolution},
        TestCase{"object_manager_lifecycle", Parity::Testing::VerifyObjectManagerLifecycle},
        TestCase{"object_manager_reparent", Parity::Testing::VerifyObjectManagerReparent},
        TestCase{"object_manager_teardown", Parity::Testing::VerifyObjectManagerTeardown},
        TestCase{"deferred_destruction", Parity::Testing::VerifyDeferredDestruction},
        TestCase{"deferred_shutdown", Parity::Testing::VerifyDeferredShutdown},
        TestCase{"deep_deferred_destruction", Parity::Testing::VerifyDeepDeferredDestruction},
        TestCase{"borrowed_generation_retirement",
                 Parity::Testing::VerifyBorrowedGenerationRetirement},
        TestCase{"deferred_generation_retirement",
                 Parity::Testing::VerifyDeferredGenerationRetirement},
        TestCase{"object_registry_teardown_diagnostics",
                 Parity::Testing::VerifyRegistryTeardownDiagnostics},
#if defined(NDEBUG)
        TestCase{"event_wrong_thread", Parity::Testing::VerifyEventWrongThread},
        TestCase{"object_registry_wrong_thread", VerifyObjectRegistryWrongThread},
        TestCase{"type_registry_wrong_thread", VerifyTypeRegistryWrongThread},
        TestCase{"object_manager_wrong_thread", Parity::Testing::VerifyObjectManagerWrongThread},
#endif
    };
} // namespace

int main(int argc, char* argv[])
{
    if (argc != 2)
    {
        std::cerr << "Usage: parity_core_tests <case>\n";
        return EXIT_FAILURE;
    }

    const std::string_view name = argv[1];
    for (const auto& test : tests)
    {
        if (test.name != name)
        {
            continue;
        }
        try
        {
            test.run();
            return EXIT_SUCCESS;
        }
        catch (const CheckFailure& failure)
        {
            const auto location = failure.Location();
            std::cerr << location.file_name() << ':' << location.line() << ": " << name << ": "
                      << failure.what() << '\n';
        }
        catch (const std::exception& failure)
        {
            std::cerr << name << ": " << failure.what() << '\n';
        }
        catch (...)
        {
            std::cerr << name << ": unexpected exception\n";
        }
        return EXIT_FAILURE;
    }

    std::cerr << "Unknown Core test: " << name << '\n';
    return EXIT_FAILURE;
}
