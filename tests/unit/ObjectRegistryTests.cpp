#include "ObjectRegistryTests.h"

#include <Parity/Core/Log.h>
#include <Parity/Core/Object.h>
#include <Parity/Core/ObjectHandle.h>
#include <Parity/Core/ObjectManager.h>
#include <Parity/Core/ObjectRef.h>
#include <Parity/Core/ObjectRegistry.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/TypeRegistry.h>

#include "Test.h"
#include <cstdint>
#include <limits>
#include <source_location>
#include <string_view>

namespace Parity::Testing
{
    namespace
    {
        constexpr auto LastGeneration = (std::numeric_limits<std::uint32_t>::max)();
        constexpr auto PenultimateGeneration = LastGeneration - 1;

        template <typename T>
        ObjectRef<T> ReadRef(const Result<ObjectRef<T>>& result,
                             std::source_location location = std::source_location::current())
        {
            if (const auto* ref = result.TryValue())
            {
                return *ref;
            }
            const auto* error = result.TryError();
            throw CheckFailure(error ? error->Message() : "Missing object reference", location);
        }

        bool IsNotFound(const Result<void>& result)
        {
            const auto* error = result.TryError();
            return error && error->Code() == ErrorCode::NotFound;
        }

        struct ManagedNode final : Object
        {
        };
    } // namespace

    // Defined only in the unit-test executable. Normal lookup validates the ref before seeding.
    struct ObjectRegistryTestAccess
    {
        template <Detail::RegistryObject T>
        static ObjectRef<T> SeedNearExhaustion(ObjectRegistry& registry, const ObjectRef<T>& ref)
        {
            const auto handle = ref.GetHandle();
            if (handle.generation != 1 || !registry.Resolve(ref))
            {
                return {};
            }
            registry.slots_[handle.index].generation = PenultimateGeneration;
            return registry.identity_.MakeRef<T>({handle.index, PenultimateGeneration});
        }

        template <Detail::ManagedObject T>
        static ObjectRef<T> SeedNearExhaustion(ObjectManager& manager, const ObjectRef<T>& ref)
        {
            return SeedNearExhaustion(manager.registry_, ref);
        }
    };

    void VerifyBorrowedGenerationRetirement()
    {
        int initialValue = 1;
        int spareValue = 2;
        int terminalValue = 3;
        int replacementValue = 4;
        int appendedValue = 5;
        ObjectRegistry registry;
        const auto initial = ReadRef(registry.Register(initialValue));
        const auto spare = ReadRef(registry.Register(spareValue));
        const auto index = initial.GetHandle().index;
        const auto seeded = ObjectRegistryTestAccess::SeedNearExhaustion(registry, initial);
        Require(seeded.GetHandle() == ObjectHandle{index, PenultimateGeneration} &&
                    registry.Resolve(seeded) == &initialValue && !registry.Resolve(initial) &&
                    !registry.Unregister(initial),
                "The seeded reference must retain registry identity and invalidate the initial "
                "generation");

        Require(registry.Unregister(seeded), "Releasing the penultimate generation must succeed");
        const auto terminal = ReadRef(registry.Register(terminalValue));
        Require(terminal.GetHandle() == ObjectHandle{index, LastGeneration} &&
                    registry.Resolve(terminal) == &terminalValue && !registry.Resolve(seeded) &&
                    !registry.Unregister(seeded),
                "The maximum generation must be live for exactly one final use of the slot");

        Require(registry.Unregister(spare) && registry.Unregister(terminal) &&
                    !registry.Unregister(terminal) && !registry.Resolve(terminal),
                "Retirement must invalidate the terminal reference and preserve the existing free "
                "list");
        const auto replacement = ReadRef(registry.Register(replacementValue));
        const auto appended = ReadRef(registry.Register(appendedValue));
        const auto spareHandle = spare.GetHandle();
        Require(replacement.GetHandle() ==
                        ObjectHandle{spareHandle.index, spareHandle.generation + 1} &&
                    appended.GetHandle() == ObjectHandle{spareHandle.index + 1, 1} &&
                    registry.Resolve(replacement) == &replacementValue &&
                    registry.Resolve(appended) == &appendedValue && !registry.Resolve(initial) &&
                    !registry.Resolve(seeded) && !registry.Resolve(terminal),
                "A retired index must stay out of the free list and all its refs must stay stale");
        Require(registry.Unregister(replacement) && registry.Unregister(appended),
                "The preserved and appended slots must still support normal release");
    }

    void VerifyDeferredGenerationRetirement()
    {
        TypeRegistry types;
        Require(types.Register<ManagedNode>("studio.retirement_node").HasValue(),
                "Retirement fixture type should register");
        ObjectManager manager(types);
        const auto initial = ReadRef(manager.CreateRoot<ManagedNode>());
        const auto spare = ReadRef(manager.CreateRoot<ManagedNode>());
        const auto index = initial.GetHandle().index;
        const auto seeded = ObjectRegistryTestAccess::SeedNearExhaustion(manager, initial);
        Require(seeded.GetHandle() == ObjectHandle{index, PenultimateGeneration} &&
                    manager.Resolve(seeded) && !manager.Resolve(initial) &&
                    IsNotFound(manager.RequestDestroy(initial)) &&
                    manager.RequestDestroy(seeded).HasValue() &&
                    manager.FlushPendingDestruction().HasValue(),
                "The seeded manager slot must flush successfully while rejecting the original "
                "reference");

        const auto terminal = ReadRef(manager.CreateRoot<ManagedNode>());
        Require(terminal.GetHandle() == ObjectHandle{index, LastGeneration} &&
                    manager.Resolve(terminal) && !manager.Resolve(seeded) &&
                    IsNotFound(manager.RequestDestroy(seeded)),
                "The deferred release path must permit one final live generation");
        Require(manager.RequestDestroy(spare).HasValue() &&
                    manager.RequestDestroy(terminal).HasValue() &&
                    manager.RequestDestroy(terminal).HasValue() && !manager.Resolve(terminal),
                "The terminal generation must become pending once and stop resolving immediately");

        const auto beforeFlush = ReadRef(manager.CreateRoot<ManagedNode>());
        const auto spareHandle = spare.GetHandle();
        Require(beforeFlush.GetHandle() == ObjectHandle{spareHandle.index + 1, 1} &&
                    manager.FlushPendingDestruction().HasValue() &&
                    IsNotFound(manager.RequestDestroy(terminal)),
                "Pending slots must stay reserved until flush, then the terminal ref must become "
                "stale");

        const auto replacement = ReadRef(manager.CreateRoot<ManagedNode>());
        const auto appended = ReadRef(manager.CreateRoot<ManagedNode>());
        Require(replacement.GetHandle() ==
                        ObjectHandle{spareHandle.index, spareHandle.generation + 1} &&
                    appended.GetHandle() == ObjectHandle{beforeFlush.GetHandle().index + 1, 1} &&
                    manager.Resolve(replacement) && manager.Resolve(appended) &&
                    !manager.Resolve(initial) && !manager.Resolve(seeded) &&
                    !manager.Resolve(terminal),
                "Deferred cleanup must preserve earlier free indices and permanently retire the "
                "terminal slot");
    }

    void VerifyRegistryTeardownDiagnostics()
    {
        int firstValue = 1;
        int secondValue = 2;
        int removedValue = 3;
        ObjectRef<int> first;
        ObjectRef<int> second;
        std::size_t warningCount = 0;
        bool sawExpiredRefsAndCount = false;
        const auto binding = Logger::BindCallback(
            [&](LogSeverity severity, std::string_view message)
            {
                ++warningCount;
                sawExpiredRefsAndCount =
                    severity == LogSeverity::Warning &&
                    message == "ObjectRegistry teardown with occupied slots: 2" &&
                    !first.HasLiveRegistry() && !second.HasLiveRegistry();
            });

        {
            ObjectRegistry empty;
            auto created = ObjectRegistry::Create(0);
            const auto* registry = created.TryValue();
            Require(registry && *registry,
                    "The borrowed teardown fixture must create a capacity-zero registry");
            const auto removed = ReadRef((*registry)->Register(removedValue));
            first = ReadRef((*registry)->Register(firstValue));
            second = ReadRef((*registry)->Register(secondValue));
            Require((*registry)->Unregister(removed) && first.HasLiveRegistry() &&
                        second.HasLiveRegistry() && warningCount == 0,
                    "Diagnostics belong to teardown and should skip released slots");
        }
        Require(!first.HasLiveRegistry() && !second.HasLiveRegistry(),
                "Registry shutdown must expire outstanding references in every configuration");
#if defined(NDEBUG)
        Require(warningCount == 0, "Release teardown must omit borrowed diagnostics");
#else
        Require(warningCount == 1 && sawExpiredRefsAndCount,
                "Debug teardown must report the occupied count once after expiring references");
#endif

        const auto priorWarnings = warningCount;
        {
            ObjectRegistry clean;
            const auto reused = ReadRef(clean.Register(firstValue));
            Require(clean.Unregister(reused), "The clean borrowed fixture must release its slot");

            TypeRegistry types;
            Require(types.Register<ManagedNode>("studio.teardown_node").HasValue(),
                    "The managed teardown fixture must register its type");
            ObjectManager manager(types);
            const auto pending = ReadRef(manager.CreateRoot<ManagedNode>());
            const auto active = ReadRef(manager.CreateRoot<ManagedNode>());
            Require(manager.RequestDestroy(pending).HasValue() && manager.Resolve(active),
                    "The managed fixture must have active and pending objects before shutdown");
        }
        Require(warningCount == priorWarnings, "Clean borrowed and managed shutdown must be quiet");
    }
} // namespace Parity::Testing
