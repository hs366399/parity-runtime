#include <Parity/Core/Object.h>
#include <Parity/Core/ObjectHandle.h>
#include <Parity/Core/ObjectManager.h>
#include <Parity/Core/ObjectRef.h>
#include <Parity/Core/ObjectRegistry.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/TypeRegistry.h>

#include "PeakMemory.h"
#if defined(PARITY_COUNT_SCALAR_ALLOCATIONS)
#include "ScalarAllocations.h"
#endif
#include "Test.h"
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <random>
#include <ratio>
#include <source_location>
#include <string_view>
#include <system_error>
#include <vector>

namespace Parity::Testing
{
    // Defined only in this standalone test. It exposes storage size without writing registry state.
    struct ObjectRegistryStressAccess
    {
        static constexpr std::size_t SlotSize = sizeof(ObjectRegistry::Slot);
    };
} // namespace Parity::Testing

namespace
{
    using Parity::ObjectHandle;
    using Parity::ObjectManager;
    using Parity::ObjectRef;
    using Parity::Result;
    using Parity::Testing::CheckFailure;
    using Parity::Testing::Require;

    constexpr std::uint32_t DefaultSeed = 0x50415249;
    constexpr std::size_t CheckObjects = 32'768;
    constexpr std::size_t BenchmarkObjects = 1'000'000;
    using Milliseconds = std::chrono::duration<double, std::milli>;

    struct CleanupCounts
    {
        std::size_t hooks = 0;
        std::size_t destructors = 0;
    };

    class Node final : public Parity::Object
    {
    public:
        Node(CleanupCounts& counts, std::uint64_t value) noexcept : counts_(counts), value_(value)
        {
        }
        ~Node() override
        {
            ++counts_.destructors;
        }

        [[nodiscard]] std::uint64_t Value() const noexcept
        {
            return value_;
        }

    private:
        void OnDestroy() noexcept override
        {
            ++counts_.hooks;
        }

        CleanupCounts& counts_;
        std::uint64_t value_;
    };

    template <typename T>
    T ReadValue(const Result<T>& result,
                std::source_location location = std::source_location::current())
    {
        if (const auto* value = result.TryValue())
        {
            return *value;
        }
        const auto* error = result.TryError();
        throw CheckFailure(error ? error->Message() : "Missing object stress result", location);
    }

    struct PhaseMeasurement
    {
        Milliseconds time{};
        std::size_t scalarAllocations = 0;
    };

    template <typename Work> PhaseMeasurement RunPhase(bool measure, Work work)
    {
        if (!measure)
        {
            work();
            return {};
        }
#ifdef PARITY_COUNT_SCALAR_ALLOCATIONS
        const auto start = Parity::Testing::ScalarAllocations();
        work();
        return {{}, Parity::Testing::ScalarAllocations() - start};
#else
        const auto start = std::chrono::steady_clock::now();
        work();
        return {std::chrono::steady_clock::now() - start, 0};
#endif
    }

    std::size_t RandomLeaf(std::mt19937& random, std::size_t leafCount)
    {
        // Scale a raw 32-bit draw so the same seed selects the same leaves across libraries.
        return static_cast<std::size_t>((static_cast<std::uint64_t>(random()) * leafCount) >> 32);
    }

    std::uint64_t Payload(std::size_t ordinal, std::uint32_t generation)
    {
        return (static_cast<std::uint64_t>(ordinal) << 32) | generation;
    }

    void CheckValue(const ObjectManager& manager, const ObjectRef<Node>& ref, std::size_t ordinal)
    {
        const auto* node = manager.Resolve(ref);
        Require(node && node->Value() == Payload(ordinal, ref.GetHandle().generation),
                "A live reference must resolve to its expected object and value");
    }

    void CheckCleanup(const CleanupCounts& counts, std::size_t expected)
    {
        Require(counts.hooks == expected && counts.destructors == expected,
                "Each released object must run one hook and one destructor");
    }

    void RunWorkload(std::size_t objects, std::uint32_t seed, bool measure)
    {
        const auto lookups = objects / 4;
        const auto replacements = objects / 8;
        const auto leafCount = objects - 1;
        std::mt19937 random(seed);
        CleanupCounts counts;
        Parity::TypeRegistry types;
        (void)ReadValue(types.Register<Node>("stress.node"));
        ObjectManager manager(types);
        ObjectRef<Node> root;
        std::vector<ObjectRef<Node>> leaves;

        const auto creation =
            RunPhase(measure,
                     [&]
                     {
                         root = ReadValue(manager.CreateRoot<Node>(counts, Payload(0, 1)));
                         Require(root.GetHandle() == ObjectHandle{0, 1},
                                 "The root must use the first fresh slot");
                         leaves.reserve(leafCount);
                         for (std::size_t ordinal = 1; ordinal < objects; ++ordinal)
                         {
                             const auto child = ReadValue(
                                 manager.CreateChild<Node>(root, counts, Payload(ordinal, 1)));
                             Require(child.GetHandle() ==
                                         ObjectHandle{static_cast<std::uint32_t>(ordinal), 1},
                                     "Each fresh leaf must have a distinct first-generation slot");
                             leaves.push_back(child);
                         }
                         CheckCleanup(counts, 0);
                     });
        const auto lookup =
            RunPhase(measure,
                     [&]
                     {
                         for (std::size_t iteration = 0; iteration < lookups; ++iteration)
                         {
                             const auto index = RandomLeaf(random, leafCount);
                             CheckValue(manager, leaves[index], index + 1);
                         }
                     });
        const auto reuse = RunPhase(
            measure,
            [&]
            {
                for (std::size_t iteration = 0; iteration < replacements; ++iteration)
                {
                    const auto index = RandomLeaf(random, leafCount);
                    const auto previous = leaves[index];
                    const auto handle = previous.GetHandle();
                    CheckValue(manager, previous, index + 1);
                    Require(manager.RequestDestroy(previous).HasValue() &&
                                !manager.Resolve(previous),
                            "A pending leaf must become unavailable immediately");
                    CheckCleanup(counts, iteration);
                    Require(manager.FlushPendingDestruction().HasValue(),
                            "The pending leaf must flush");
                    CheckCleanup(counts, iteration + 1);

                    const auto generation = handle.generation + 1;
                    const auto next = ReadValue(
                        manager.CreateChild<Node>(root, counts, Payload(index + 1, generation)));
                    Require(
                        next.GetHandle() == ObjectHandle{handle.index, generation} &&
                            !manager.Resolve(previous),
                        "A reused slot must advance its generation and reject the stale reference");
                    CheckValue(manager, next, index + 1);
                    leaves[index] = next;
                }
            });
        const auto cleanup = RunPhase(
            measure,
            [&]
            {
                CheckValue(manager, root, 0);
                Require(manager.RequestDestroy(root).HasValue() && !manager.Resolve(root) &&
                            !manager.Resolve(leaves.front()) && !manager.Resolve(leaves.back()),
                        "A pending root must hide its subtree before the flush");
                CheckCleanup(counts, replacements);
                Require(manager.FlushPendingDestruction().HasValue(), "The entire tree must flush");
                CheckCleanup(counts, objects + replacements);
            });
        for (const auto& ref : leaves)
        {
            Require(!manager.Resolve(ref),
                    "Each final leaf reference must remain stale after cleanup");
        }
        Require(!manager.Resolve(root), "The final root reference must remain stale after cleanup");

        if (measure)
        {
            const auto peak = Parity::Testing::PeakResidentBytes();
#if defined(_WIN32) || defined(__linux__)
            Require(peak.has_value() && *peak > 0, "The OS peak process memory reading failed");
#endif
#ifdef PARITY_COUNT_SCALAR_ALLOCATIONS
            std::cout << "scalar_allocations create=" << creation.scalarAllocations
                      << " lookup=" << lookup.scalarAllocations
                      << " reuse=" << reuse.scalarAllocations
                      << " cleanup=" << cleanup.scalarAllocations << '\n';
#else
            std::cout << std::fixed << std::setprecision(3)
                      << "phase_ms create=" << creation.time.count()
                      << " lookup=" << lookup.time.count() << " reuse=" << reuse.time.count()
                      << " cleanup=" << cleanup.time.count() << " total="
                      << (creation.time + lookup.time + reuse.time + cleanup.time).count()
                      << " lookups_per_second="
                      << static_cast<double>(lookups) * 1000.0 / lookup.time.count() << '\n';
#endif
            std::cout << "slot_bytes=" << Parity::Testing::ObjectRegistryStressAccess::SlotSize
                      << " node_bytes=" << sizeof(Node) << " ref_bytes=" << sizeof(ObjectRef<Node>)
                      << " peak_resident_bytes=";
            if (peak)
            {
                std::cout << *peak;
            }
            else
            {
                std::cout << "unavailable";
            }
            std::cout << '\n';
        }
        std::cout << "PASS hooks=" << counts.hooks << " destructors=" << counts.destructors << '\n';
    }
} // namespace

int main(int argc, char* argv[])
{
    const std::string_view mode = argc >= 2 ? argv[1] : "--check";
    if (argc > 3 || (mode != "--check" && mode != "--benchmark"))
    {
        std::cerr << "Usage: parity_object_stress [--check|--benchmark] [seed]\n";
        return EXIT_FAILURE;
    }
    const bool measure = mode == "--benchmark";
#if !defined(PARITY_OBJECT_STRESS_TIMING)
    if (measure)
    {
        std::cerr << "The benchmark requires an unsanitized Release build.\n";
        return EXIT_FAILURE;
    }
#endif
    auto seed = DefaultSeed;
    if (argc == 3)
    {
        const std::string_view argument = argv[2];
        const auto* end = argument.data() + argument.size();
        const auto parsed = std::from_chars(argument.data(), end, seed);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
        {
            std::cerr << "The seed must be a decimal unsigned 32-bit integer.\n";
            return EXIT_FAILURE;
        }
    }

    const auto objects = measure ? BenchmarkObjects : CheckObjects;
    std::cout << "profile=" << (measure ? "benchmark" : "check") << " seed=" << seed
              << " objects=" << objects << " lookups=" << objects / 4
              << " replacements=" << objects / 8 << '\n'
              << std::flush;
    try
    {
        RunWorkload(objects, seed, measure);
        return EXIT_SUCCESS;
    }
    catch (const CheckFailure& error)
    {
        std::cerr << error.Location().file_name() << ':' << error.Location().line()
                  << ": seed=" << seed << ' ' << error.what() << '\n';
    }
    catch (const std::exception& error)
    {
        std::cerr << "seed=" << seed << ' ' << error.what() << '\n';
    }
    return EXIT_FAILURE;
}
