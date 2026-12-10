#include <Parity/Core/Log.h>
#include <Parity/Core/Object.h>
#include <Parity/Core/ObjectManager.h>
#include <Parity/Core/ObjectRef.h>
#include <Parity/Core/ObjectRegistry.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/TypeRegistry.h>

#include "Test.h"
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <random>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    using Parity::ErrorCode;
    using Parity::ObjectManager;
    using Parity::ObjectRef;
    using Parity::ObjectRegistry;
    using Parity::Result;
    using Parity::Testing::Require;

    constexpr std::size_t CellCount = 32;
    constexpr std::size_t NoOwner = CellCount;
    constexpr std::size_t Steps = 4096;
    constexpr std::array<std::uint32_t, 4> Seeds{0, 1, 0x50415249, UINT32_MAX};

    struct Replay
    {
        std::uint32_t seed;
        std::string_view model;
        std::string_view operation = "setup";
        std::size_t step = 0;
        std::size_t target = 0;
        std::size_t other = 0;
    };

    std::size_t Pick(std::mt19937& random, std::size_t count)
    {
        // Scale the standardized raw draw to keep replay independent of library distributions.
        return static_cast<std::size_t>((static_cast<std::uint64_t>(random()) * count) >> 32);
    }

    void RunBorrowed(Replay& replay)
    {
        struct Cell
        {
            std::size_t value = 0;
            ObjectRef<std::size_t> ref;
            bool occupied = false;
        };
        constexpr std::array<std::string_view, 3> names{"register", "unregister", "resolve"};
        std::mt19937 random(replay.seed);
        std::array<Cell, CellCount> cells;
        std::vector<ObjectRef<std::size_t>> stale;
        stale.reserve(Steps);
        auto created = ObjectRegistry::Create(0);
        const auto* registry = created.TryValue();
        Require(registry, "Borrowed registry creation failed");
        std::size_t foreignValue = 0;
        ObjectRegistry foreignRegistry;
        const auto issuedElsewhere = foreignRegistry.Register(foreignValue);
        const auto* foreign = issuedElsewhere.TryValue();
        Require(foreign, "Foreign reference creation failed");

        for (replay.step = 1; replay.step <= Steps; ++replay.step)
        {
            const auto operation = Pick(random, names.size());
            replay.operation = names[operation];
            replay.target = Pick(random, CellCount);
            auto& cell = cells[replay.target];
            if (operation == 0 && !cell.occupied)
            {
                cell.value = replay.step;
                const auto registered = (*registry)->Register(cell.value);
                const auto* ref = registered.TryValue();
                Require(ref, "A vacant logical cell must register");
                Require(!(*registry)->Resolve(cell.ref), "A replacement revived its old reference");
                if (!cell.ref.IsNull())
                {
                    stale.push_back(cell.ref);
                }
                cell.ref = *ref;
                cell.occupied = true;
            }
            else if (operation == 1)
            {
                Require((*registry)->Unregister(cell.ref) == cell.occupied,
                        "Unregister disagrees with the borrowed model");
                cell.occupied = false;
            }

            for (const auto& expected : cells)
            {
                Require((*registry)->Resolve(expected.ref) ==
                            (expected.occupied ? &expected.value : nullptr),
                        "Borrowed resolution disagrees with the logical registration");
            }
            Require(!(*registry)->ResolveAs<bool>(cell.ref), "A wrong-type borrow resolved");
            Require(!(*registry)->Resolve(*foreign) && !(*registry)->Unregister(*foreign),
                    "A foreign-registry reference was accepted");
            if (!stale.empty())
            {
                const auto& old = stale[Pick(random, stale.size())];
                Require(!(*registry)->Resolve(old) && !(*registry)->Unregister(old),
                        "A historical reference became usable");
            }
        }

        replay.operation = "shutdown";
        for (const auto& cell : cells)
        {
            Require((*registry)->Unregister(cell.ref) == cell.occupied,
                    "Borrowed cleanup disagrees with the model");
        }
        Require(foreignRegistry.Unregister(*foreign), "Foreign fixture cleanup failed");
        created.TryValue()->reset();
        for (const auto& cell : cells)
        {
            Require(!cell.ref.HasLiveRegistry(), "A borrowed reference survived registry teardown");
        }
    }

    struct Cleanup
    {
        std::array<std::size_t, Steps + 1> position{};
        std::array<bool, Steps + 1> destroyed{};
        std::size_t hookCount = 0;
        std::size_t inHook = 0;
        bool invalid = false;
    };

    class Node final : public Parity::Object
    {
    public:
        Node(Cleanup& cleanup, std::size_t objectIdentity) noexcept
            : identity(objectIdentity), cleanup_(cleanup)
        {
        }

        ~Node() override
        {
            cleanup_.invalid |= cleanup_.inHook != identity || cleanup_.destroyed[identity];
            cleanup_.destroyed[identity] = true;
            cleanup_.inHook = 0;
        }

        const std::size_t identity;

    private:
        void OnDestroy() noexcept override
        {
            cleanup_.invalid |= cleanup_.inHook != 0 || cleanup_.position[identity] != 0;
            cleanup_.position[identity] = ++cleanup_.hookCount;
            cleanup_.inHook = identity;
        }

        Cleanup& cleanup_;
    };

    enum class State
    {
        Dead,
        Active,
        Pending,
    };

    struct ManagedCell
    {
        ObjectRef<Node> ref;
        std::size_t identity = 0;
        std::size_t parent = NoOwner;
        std::size_t batch = 0;
        State state = State::Dead;
    };

    using Forest = std::array<ManagedCell, CellCount>;

    bool DescendsFrom(const Forest& forest, std::size_t child, std::size_t ancestor)
    {
        for (auto parent = child; parent != NoOwner; parent = forest[parent].parent)
        {
            if (parent == ancestor)
            {
                return true;
            }
        }
        return false;
    }

    void Schedule(Forest& forest, std::size_t target, std::size_t batch)
    {
        if (forest[target].state != State::Active)
        {
            return;
        }
        for (std::size_t index = 0; index < forest.size(); ++index)
        {
            auto& cell = forest[index];
            if (cell.state == State::Active && DescendsFrom(forest, index, target))
            {
                cell.state = State::Pending;
                cell.batch = batch;
            }
        }
        forest[target].parent = NoOwner;
    }

    void VerifyAndClearPending(Forest& forest, const Cleanup& cleanup)
    {
        for (const auto& cell : forest)
        {
            if (cell.state != State::Pending)
            {
                continue;
            }
            const auto position = cleanup.position[cell.identity];
            Require(cleanup.destroyed[cell.identity] && position != 0,
                    "A pending object was missed at the safe point");
            if (cell.parent != NoOwner)
            {
                Require(position < cleanup.position[forest[cell.parent].identity],
                        "A child was destroyed after its parent");
            }
            for (const auto& earlier : forest)
            {
                if (earlier.state == State::Pending && earlier.batch < cell.batch)
                {
                    Require(cleanup.position[earlier.identity] < position,
                            "Queued subtrees did not flush in request order");
                }
            }
        }
        for (auto& cell : forest)
        {
            if (cell.state == State::Pending)
            {
                cell.state = State::Dead;
            }
        }
    }

    void VerifyForest(const Forest& forest, const ObjectManager& manager, const Cleanup& cleanup)
    {
        Require(!cleanup.invalid && cleanup.inHook == 0, "A hook and destructor did not pair once");
        for (const auto& cell : forest)
        {
            const auto* object = manager.Resolve(cell.ref);
            Require((object != nullptr) == (cell.state == State::Active),
                    "Managed visibility disagrees with the model");
            Require(cleanup.destroyed[cell.identity] ==
                        (cell.state == State::Dead && cell.identity != 0),
                    "Managed lifetime disagrees with the model");
            if (object)
            {
                Require(object->identity == cell.identity,
                        "A reference resolved to a different object");
            }
            const auto owner = manager.GetOwner(cell.ref);
            if (!object || cell.parent == NoOwner)
            {
                Require(owner.IsNull(), "A root or unavailable object exposed an owner");
            }
            else
            {
                const auto* parent = manager.ResolveAs<Node>(owner);
                Require(parent && parent->identity == forest[cell.parent].identity,
                        "Managed owner disagrees with the model");
            }
        }
    }

    void CheckStatus(const Result<void>& result, bool success, ErrorCode failure)
    {
        const auto* error = result.TryError();
        Require(success ? result.HasValue() : error && error->Code() == failure,
                "Mutation status disagrees with the managed model");
    }

    void CreateNode(ObjectManager& manager, ManagedCell& cell, const ManagedCell* owner,
                    Cleanup& cleanup, std::size_t identity, std::size_t parent,
                    std::vector<ObjectRef<Node>>& stale)
    {
        if (cell.state != State::Dead)
        {
            return;
        }
        const auto result = owner ? manager.CreateChild<Node>(owner->ref, cleanup, identity)
                                  : manager.CreateRoot<Node>(cleanup, identity);
        if (owner && owner->state != State::Active)
        {
            const auto* error = result.TryError();
            Require(error && error->Code() == ErrorCode::NotFound,
                    "Creation accepted an inactive owner");
            return;
        }

        const auto* ref = result.TryValue();
        Require(ref, "Creation with an active owner must succeed");
        Require(!manager.Resolve(cell.ref), "A replacement revived its old reference");
        if (!cell.ref.IsNull())
        {
            stale.push_back(cell.ref);
        }
        cell = {*ref, identity, parent, 0, State::Active};
    }

    void RunManaged(Replay& replay)
    {
        enum Operation
        {
            Root,
            Child,
            Reparent,
            Detach,
            Destroy,
            Flush,
            Dispatch,
            Resolve
        };
        constexpr std::array<std::string_view, 8> names{"create-root", "create-child", "reparent",
                                                        "detach",      "destroy",      "flush",
                                                        "dispatch",    "resolve"};
        std::mt19937 random(replay.seed);
        Forest forest;
        Cleanup cleanup;
        std::vector<ObjectRef<Node>> stale;
        stale.reserve(Steps);
        Parity::TypeRegistry types;
        Require(types.Register<Node>("test.model_node").HasValue(),
                "Model type registration failed");
        {
            ObjectManager manager(types);
            for (replay.step = 1; replay.step <= Steps; ++replay.step)
            {
                const auto operation = static_cast<Operation>(Pick(random, names.size()));
                replay.operation = names[operation];
                replay.target = Pick(random, CellCount);
                replay.other = Pick(random, CellCount);
                auto& target = forest[replay.target];
                const auto& other = forest[replay.other];
                switch (operation)
                {
                case Root:
                    CreateNode(manager, target, nullptr, cleanup, replay.step, NoOwner, stale);
                    break;
                case Child:
                    CreateNode(manager, target, &other, cleanup, replay.step, replay.other, stale);
                    break;
                case Reparent:
                {
                    const bool active =
                        target.state == State::Active && other.state == State::Active;
                    const bool cycle = active && DescendsFrom(forest, replay.other, replay.target);
                    CheckStatus(manager.Reparent(target.ref, other.ref), active && !cycle,
                                cycle ? ErrorCode::Conflict : ErrorCode::NotFound);
                    if (active && !cycle)
                    {
                        target.parent = replay.other;
                    }
                    break;
                }
                case Detach:
                    CheckStatus(manager.DetachToRoot(target.ref), target.state == State::Active,
                                ErrorCode::NotFound);
                    if (target.state == State::Active)
                    {
                        target.parent = NoOwner;
                    }
                    break;
                case Destroy:
                    CheckStatus(manager.RequestDestroy(target.ref), target.state != State::Dead,
                                ErrorCode::NotFound);
                    Schedule(forest, replay.target, replay.step);
                    break;
                case Flush:
                    Require(manager.FlushPendingDestruction().HasValue(),
                            "Explicit safe point failed");
                    VerifyAndClearPending(forest, cleanup);
                    break;
                case Dispatch:
                {
                    const bool exists = target.state != State::Dead;
                    const auto hooksBefore = cleanup.hookCount;
                    bool deferred = false;
                    const auto result = manager.RunInDispatch(
                        [&]
                        {
                            auto nested = manager.RunInDispatch(
                                [&]
                                {
                                    return manager.RequestDestroy(target.ref);
                                });
                            deferred =
                                !manager.Resolve(target.ref) && cleanup.hookCount == hooksBefore;
                            return nested;
                        });
                    Require(deferred,
                            "Nested dispatch flushed early or left a pending object visible");
                    CheckStatus(result, exists, ErrorCode::NotFound);
                    Schedule(forest, replay.target, replay.step);
                    VerifyAndClearPending(forest, cleanup);
                    break;
                }
                case Resolve:
                    break;
                }

                VerifyForest(forest, manager, cleanup);
                if (!stale.empty())
                {
                    const auto& old = stale[Pick(random, stale.size())];
                    Require(!manager.Resolve(old), "A historical managed reference resolved");
                    CheckStatus(manager.RequestDestroy(old), false, ErrorCode::NotFound);
                }
            }
            replay.operation = "shutdown";
        }

        Require(!cleanup.invalid && cleanup.inHook == 0, "Shutdown cleanup callbacks were invalid");
        for (const auto& cell : forest)
        {
            Require(!cell.ref.HasLiveRegistry(), "A managed reference survived manager teardown");
            if (cell.identity != 0)
            {
                Require(cleanup.destroyed[cell.identity], "Shutdown missed a managed object");
            }
            if (cell.state != State::Dead && cell.parent != NoOwner)
            {
                Require(cleanup.position[cell.identity] <
                            cleanup.position[forest[cell.parent].identity],
                        "Shutdown destroyed a parent before a child");
            }
        }
    }

    bool RunSeed(std::uint32_t seed)
    {
        Replay replay{seed, "borrowed"};
        std::cout << "object-model seed=" << seed << std::endl;
        try
        {
            RunBorrowed(replay);
            replay = {seed, "managed"};
            RunManaged(replay);
            return true;
        }
        catch (const std::exception& error)
        {
            std::cerr << "seed=" << replay.seed << " model=" << replay.model
                      << " step=" << replay.step << " operation=" << replay.operation
                      << " target=" << replay.target << " other=" << replay.other << ": "
                      << error.what() << '\n';
            return false;
        }
    }

    void PrepareStaticTeardown()
    {
        static int value = 1;
        static ObjectRegistry registry;
        Require(registry.Register(value).HasValue(), "Static teardown fixture failed to register");
        PR_LOG_DEBUG("Initialized console before static registry teardown");
#if defined(NDEBUG)
        std::cout << "expect-silent-teardown\n";
#else
        std::cout << "expect-debug-warning\n";
#endif
    }
} // namespace

int main(int argc, char* argv[])
{
    if (argc == 1)
    {
        for (const auto seed : Seeds)
        {
            if (!RunSeed(seed))
            {
                return EXIT_FAILURE;
            }
        }
        return EXIT_SUCCESS;
    }
    if (argc == 2)
    {
        const std::string_view argument = argv[1];
        if (argument == "--static-teardown")
        {
            PrepareStaticTeardown();
            return EXIT_SUCCESS;
        }
        std::uint32_t seed = 0;
        const auto end = argument.data() + argument.size();
        const auto result = std::from_chars(argument.data(), end, seed);
        if (result.ptr == end && result.ec == std::errc{})
        {
            return RunSeed(seed) ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    std::cerr << "Usage: parity_object_model [decimal uint32 seed|--static-teardown]\n";
    return EXIT_FAILURE;
}
