#include "ObjectManagerTests.h"

#include <Parity/Core/ObjectManager.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <new>
#include <source_location>
#include <stdexcept>
#include <thread>

namespace Parity::Testing
{
    namespace
    {
        template <typename T>
        T ReadValue(const Result<T>& result,
                    std::source_location location = std::source_location::current())
        {
            if (const auto* value = result.TryValue())
            {
                return *value;
            }
            const auto* error = result.TryError();
            throw CheckFailure(error ? error->Message() : "Missing result value", location);
        }

        template <typename T> bool HasError(const Result<T>& result, ErrorCode code)
        {
            const auto* error = result.TryError();
            return error && error->Code() == code;
        }

        struct Node : Object
        {
        };

        struct OffsetBase
        {
            virtual ~OffsetBase() = default;
            int payload = 0;
        };

        struct VirtualBase : virtual Object
        {
        };

        struct AdjustedNode final : OffsetBase, VirtualBase
        {
        };

        enum class Outcome
        {
            Success,
            RejectInitialization,
            ThrowInitialization,
            ThrowConstruction
        };

        struct LifecycleState
        {
            Outcome outcome;
            std::array<bool, 3> observed{};
            int destroyed = 0;
            int destroyHooks = 0;

            void Observe(std::size_t phase, ObjectManager& manager, const ObjectRef<Node>& existing)
            {
                observed[phase] =
                    manager.Resolve(existing) &&
                    HasError(manager.CreateRoot<Node>(), ErrorCode::Conflict) &&
                    HasError(manager.DetachToRoot(existing), ErrorCode::Conflict) &&
                    HasError(manager.RequestDestroy(existing), ErrorCode::Conflict) &&
                    HasError(manager.FlushPendingDestruction(), ErrorCode::Conflict) &&
                    HasError(manager.RunInDispatch(
                                 []
                                 {
                                 }),
                             ErrorCode::Conflict);
            }
        };

        class ObservedNode final : public Node
        {
        public:
            ObservedNode(ObjectManager& manager, const ObjectRef<Node>& existing,
                         LifecycleState& state)
                : manager_(manager), existing_(existing), state_(state)
            {
                state_.Observe(0, manager_, existing_);
                if (state_.outcome == Outcome::ThrowConstruction)
                {
                    throw std::bad_alloc{};
                }
            }
            ~ObservedNode() override
            {
                ++state_.destroyed;
            }

        private:
            Result<void> OnInitialize() override
            {
                state_.Observe(1, manager_, existing_);
                if (state_.outcome == Outcome::RejectInitialization)
                {
                    return Result<void>::Failure(
                        {ErrorCode::Cancelled, "Initializer rejected the object", {}});
                }
                if (state_.outcome == Outcome::ThrowInitialization)
                {
                    throw std::runtime_error("initializer test");
                }
                return Result<void>::Success();
            }

            void OnCreated() noexcept override
            {
                state_.Observe(2, manager_, existing_);
            }
            void OnDestroy() noexcept override
            {
                ++state_.destroyHooks;
            }

            ObjectManager& manager_;
            ObjectRef<Node> existing_;
            LifecycleState& state_;
        };

        struct CleanupTrace
        {
            std::array<int, 16> events{};
            std::size_t count = 0;
            ObjectRef<Node> observer;
            bool observerShouldResolve = true;
            bool visibleStateCorrect = true;
            bool writesBlocked = true;

            void Record(int event) noexcept
            {
                if (count < events.size())
                {
                    events[count] = event;
                }
                ++count;
            }
        };

        class Tracked final : public Object
        {
        public:
            Tracked(ObjectManager& manager, CleanupTrace& trace, int id)
                : manager_(manager), trace_(trace), id_(id)
            {
            }

            ~Tracked() override
            {
                trace_.Record(-id_);
                trace_.writesBlocked &=
                    HasError(manager_.RequestDestroy(trace_.observer), ErrorCode::Conflict);
            }

            ObjectRef<Tracked> self;

        private:
            void OnDestroy() noexcept override
            {
                trace_.Record(id_);
                trace_.visibleStateCorrect &= !manager_.Resolve(self) && self.HasLiveRegistry() &&
                                              ((manager_.Resolve(trace_.observer) != nullptr) ==
                                               trace_.observerShouldResolve);
                trace_.writesBlocked &=
                    HasError(manager_.RequestDestroy(trace_.observer), ErrorCode::Conflict) &&
                    HasError(manager_.FlushPendingDestruction(), ErrorCode::Conflict) &&
                    HasError(manager_.RunInDispatch(
                                 []
                                 {
                                 }),
                             ErrorCode::Conflict);
            }

            ObjectManager& manager_;
            CleanupTrace& trace_;
            int id_;
        };

        ObjectRef<Tracked> Track(ObjectManager& manager, const Result<ObjectRef<Tracked>>& result)
        {
            const auto ref = ReadValue(result);
            if (auto* object = manager.Resolve(ref))
            {
                object->self = ref;
                return ref;
            }
            throw std::logic_error("Tracked object failed to resolve");
        }
    } // namespace

    void VerifyObjectManagerLifecycle()
    {
        TypeRegistry types;
        Require(types.Register<Node>("studio.node").HasValue(), "Node registration should succeed");
        std::array records{
            LifecycleState{Outcome::RejectInitialization},
            LifecycleState{Outcome::ThrowInitialization},
            LifecycleState{Outcome::ThrowConstruction},
            LifecycleState{Outcome::Success},
        };
        ObjectRef<ObservedNode> retained;
        {
            ObjectManager manager(types);
            const auto root = ReadValue(manager.CreateRoot<Node>());
            const auto createChild = [&](const ObjectRef<Node>& owner, LifecycleState& state)
            {
                return manager.CreateChild<ObservedNode>(owner, manager, root, state);
            };

            const auto unregistered = createChild(root, records[0]);
            Require(HasError(unregistered, ErrorCode::NotFound) && !records[0].observed[0],
                    "An unregistered type must be rejected before construction");
            Require(types.Register<ObservedNode, Node>("studio.observed_node").HasValue(),
                    "Derived type registration should succeed");
            const ObjectRef<Node> noOwner;
            Require(HasError(createChild(noOwner, records[0]), ErrorCode::NotFound) &&
                        !records[0].observed[0],
                    "An invalid owner must be rejected before construction");

            Require(HasError(createChild(root, records[0]), ErrorCode::Cancelled),
                    "A failed initializer must preserve its error");
            Require(HasError(createChild(root, records[1]), ErrorCode::InternalError),
                    "A throwing initializer must return an error");
            Require(HasError(createChild(root, records[2]), ErrorCode::Unavailable),
                    "A constructor allocation failure must return an error");
            for (std::size_t index = 0; index < 2; ++index)
            {
                Require(
                    records[index].observed == std::array{true, true, false} &&
                        records[index].destroyed == 1 && records[index].destroyHooks == 0,
                    "A failed initializer must destroy its candidate without calling OnCreated");
            }
            Require(records[2].observed == std::array{true, false, false},
                    "A throwing constructor must skip both lifecycle hooks");

            retained = ReadValue(createChild(root, records[3]));
            const auto handle = retained.GetHandle();
            const auto rootHandle = root.GetHandle();
            Require(handle.index == rootHandle.index + 1 &&
                        handle.generation == rootHandle.generation + 2,
                    "Failed initialization should release the slot and advance its generation");
            Require(records[3].observed == std::array{true, true, true} &&
                        manager.ResolveAs<Node>(retained) &&
                        manager.ResolveAs<Node>(manager.GetOwner(retained)) ==
                            manager.Resolve(root),
                    "A successful factory must activate the object with its owner and both hooks");

            Require(types.Register<VirtualBase>("test.virtualbase").HasValue() &&
                        types.Register<AdjustedNode, VirtualBase>("test.adjusted").HasValue(),
                    "Virtual managed hierarchy registration failed");
            const auto adjusted = ReadValue(manager.CreateChild<AdjustedNode>(root));
            const auto* derived = manager.Resolve(adjusted);
            Require(derived &&
                        manager.ResolveAs<VirtualBase>(adjusted) ==
                            static_cast<const VirtualBase*>(derived) &&
                        manager.ResolveAs<Object>(adjusted) ==
                            static_cast<const Object*>(derived) &&
                        !manager.ResolveAs<Node>(adjusted),
                    "Manager lookup must preserve checked virtual and offset pointer adjustment");
            Require(manager.RequestDestroy(adjusted).HasValue() && !manager.Resolve(adjusted) &&
                        !manager.ResolveAs<VirtualBase>(adjusted) &&
                        manager.FlushPendingDestruction().HasValue(),
                    "Pending and retired slots must reject every typed view");
        }
        Require(!retained.HasLiveRegistry() && records[3].destroyed == 1 &&
                    records[3].destroyHooks == 1,
                "The successful object must be destroyed once when the manager leaves scope");
    }

    void VerifyObjectManagerReparent()
    {
        TypeRegistry types;
        Require(types.Register<Node>("studio.node").HasValue(), "Node registration should succeed");
        ObjectManager manager(types);
        ObjectManager other(types);
        const auto root = ReadValue(manager.CreateRoot<Node>());
        const auto olderSibling = ReadValue(manager.CreateChild<Node>(root));
        const auto child = ReadValue(manager.CreateChild<Node>(root));
        const auto grandchild = ReadValue(manager.CreateChild<Node>(child));
        const auto sibling = ReadValue(manager.CreateChild<Node>(root));
        const auto newRoot = ReadValue(manager.CreateRoot<Node>());
        const auto foreign = ReadValue(other.CreateRoot<Node>());
        const auto handle = child.GetHandle();
        auto* const address = manager.Resolve(child);

        Require(root.GetHandle() == foreign.GetHandle() && manager.Resolve(foreign) == nullptr,
                "Managers must reject refs from another registry even when their handles match");
        Require(HasError(manager.Reparent(root, grandchild), ErrorCode::Conflict) &&
                    HasError(manager.Reparent(child, child), ErrorCode::Conflict) &&
                    HasError(manager.Reparent(child, foreign), ErrorCode::NotFound) &&
                    HasError(manager.CreateChild<Node>(foreign), ErrorCode::NotFound),
                "Cycles and foreign owners must be rejected");
        Require(manager.ResolveAs<Node>(manager.GetOwner(child)) == manager.Resolve(root),
                "Rejected edits must leave ownership intact");

        for (std::size_t count = 0; count < ObjectRegistry::DefaultInitialCapacity + 7; ++count)
        {
            Require(manager.CreateChild<Node>(grandchild).HasValue(),
                    "Child growth should succeed");
        }
        Require(manager.Reparent(child, newRoot).HasValue() &&
                    manager.Reparent(child, newRoot).HasValue() &&
                    manager.ResolveAs<Node>(manager.GetOwner(child)) == manager.Resolve(newRoot) &&
                    manager.ResolveAs<Node>(manager.GetOwner(grandchild)) == address &&
                    manager.ResolveAs<Node>(manager.GetOwner(sibling)) == manager.Resolve(root) &&
                    manager.ResolveAs<Node>(manager.GetOwner(olderSibling)) ==
                        manager.Resolve(root),
                "Reparenting must preserve descendants and sibling ownership after storage growth");
        Require(manager.DetachToRoot(child).HasValue() && manager.DetachToRoot(child).HasValue() &&
                    manager.GetOwner(child).IsNull() && child.GetHandle() == handle &&
                    manager.Resolve(child) == address,
                "Detaching to root must preserve object address and handle");
        Require(manager.Reparent(child, root).HasValue() &&
                    manager.ResolveAs<Node>(manager.GetOwner(child)) == manager.Resolve(root) &&
                    manager.DetachToRoot(olderSibling).HasValue() &&
                    manager.ResolveAs<Node>(manager.GetOwner(grandchild)) == address,
                "Moving a root or a tail sibling must preserve the remaining edges");
    }

    void VerifyObjectManagerTeardown()
    {
        struct LastReader final : Object
        {
            LastReader(ObjectManager& manager, ObjectRef<Node> earlier, bool& blocked)
                : manager(manager), earlier(earlier), blocked(blocked)
            {
            }
            ~LastReader() override
            {
                blocked = !manager.Resolve(earlier) &&
                          HasError(manager.CreateRoot<Node>(), ErrorCode::Conflict) &&
                          HasError(manager.DetachToRoot(earlier), ErrorCode::Conflict);
            }
            ObjectManager& manager;
            ObjectRef<Node> earlier;
            bool& blocked;
        };

        TypeRegistry types;
        Require(types.Register<Node>("studio.node").HasValue() &&
                    types.Register<LastReader>("studio.last_reader").HasValue(),
                "Teardown fixture types should register");
        bool blocked = false;
        ObjectRef<Node> retained;
        {
            ObjectManager manager(types);
            retained = ReadValue(manager.CreateRoot<Node>());
            Require(
                manager.CreateChild<LastReader>(retained, manager, retained, blocked).HasValue(),
                "Teardown fixture should activate");
        }
        Require(blocked && !retained.HasLiveRegistry(),
                "Teardown must invalidate borrows before calling destructors and then expire the "
                "registry");
    }

    void VerifyDeferredDestruction()
    {
        TypeRegistry types;
        Require(types.Register<Node>("studio.pending_observer").HasValue() &&
                    types.Register<Tracked>("studio.tracked").HasValue(),
                "Deferred fixture types should register");
        CleanupTrace trace;
        ObjectManager manager(types);
        ObjectManager other(types);
        const auto foreign = ReadValue(other.CreateRoot<Node>());
        trace.observer = ReadValue(manager.CreateRoot<Node>());
        const auto root = Track(manager, manager.CreateRoot<Tracked>(manager, trace, 1));
        const auto branch = Track(manager, manager.CreateChild<Tracked>(root, manager, trace, 2));
        const auto leaf = Track(manager, manager.CreateChild<Tracked>(branch, manager, trace, 3));
        const auto sibling = Track(manager, manager.CreateChild<Tracked>(root, manager, trace, 4));
        const auto secondRoot = Track(manager, manager.CreateRoot<Tracked>(manager, trace, 5));
        const auto fork = Track(manager, manager.CreateChild<Tracked>(branch, manager, trace, 6));
        const auto forkLeaf = Track(manager, manager.CreateChild<Tracked>(fork, manager, trace, 7));
        Require(foreign.GetHandle() == trace.observer.GetHandle() &&
                    HasError(manager.RequestDestroy(foreign), ErrorCode::NotFound) &&
                    HasError(manager.RequestDestroy(ObjectRef<Node>{}), ErrorCode::NotFound),
                "Null and foreign references must not change the manager");

        bool firstBranchHidden = false;
        bool allSubtreesHidden = false;
        bool nestedDidNotFlush = false;
        bool pendingSlotRetained = false;
        const auto dispatched = manager.RunInDispatch(
            [&]() -> Result<void>
            {
                firstBranchHidden = manager.RequestDestroy(branch).HasValue() &&
                                    !manager.Resolve(branch) && !manager.Resolve(leaf) &&
                                    !manager.Resolve(fork) && !manager.Resolve(forkLeaf) &&
                                    leaf.HasLiveRegistry() && manager.GetOwner(leaf).IsNull() &&
                                    manager.Resolve(root) && manager.Resolve(sibling) &&
                                    trace.count == 0;
                const auto nested = manager.RunInDispatch(
                    [&]() -> Result<void>
                    {
                        allSubtreesHidden =
                            manager.RequestDestroy(root).HasValue() &&
                            manager.RequestDestroy(leaf).HasValue() &&
                            manager.RequestDestroy(sibling).HasValue() &&
                            manager.RequestDestroy(secondRoot).HasValue() &&
                            !manager.Resolve(root) && !manager.Resolve(sibling) &&
                            !manager.Resolve(secondRoot) && manager.Resolve(trace.observer) &&
                            HasError(manager.CreateChild<Node>(root), ErrorCode::NotFound) &&
                            HasError(manager.Reparent(trace.observer, root), ErrorCode::NotFound) &&
                            HasError(manager.FlushPendingDestruction(), ErrorCode::Conflict);
                        return Result<void>::Failure(
                            {ErrorCode::Cancelled, "Nested dispatch result", {}});
                    });
                nestedDidNotFlush = HasError(nested, ErrorCode::Cancelled) && trace.count == 0;
                const auto newNode = manager.CreateRoot<Node>();
                if (const auto* ref = newNode.TryValue())
                {
                    pendingSlotRetained = ref->GetHandle().index > secondRoot.GetHandle().index;
                }
                return Result<void>::Failure({ErrorCode::Cancelled, "Outer dispatch result", {}});
            });
        Require(firstBranchHidden && allSubtreesHidden && nestedDidNotFlush &&
                    pendingSlotRetained && HasError(dispatched, ErrorCode::Cancelled),
                "Scheduling hides promptly, holds slots, and drains only after outermost dispatch");
        constexpr std::array expected{7, -7, 6, -6, 3, -3, 2, -2, 4, -4, 1, -1, 5, -5};
        Require(trace.count == expected.size() &&
                    std::equal(expected.begin(), expected.end(), trace.events.begin()) &&
                    trace.writesBlocked && trace.visibleStateCorrect,
                "FIFO roots must destroy child-first, with protected hooks and destructors");

        const auto reused = ReadValue(manager.CreateRoot<Node>());
        Require(reused.GetHandle().index == secondRoot.GetHandle().index &&
                    reused.GetHandle().generation == secondRoot.GetHandle().generation + 1 &&
                    HasError(manager.RequestDestroy(secondRoot), ErrorCode::NotFound) &&
                    !manager.Resolve(secondRoot) && manager.Resolve(reused),
                "A flush releases the slot and rejects its old generation on reuse");

        const auto throwing = manager.RunInDispatch(
            [&]
            {
                (void)manager.RequestDestroy(reused);
                throw std::runtime_error("dispatch failure");
            });
        Require(HasError(throwing, ErrorCode::InternalError) &&
                    HasError(manager.RequestDestroy(reused), ErrorCode::NotFound),
                "A throwing callback must still flush at exit");
        const auto outside = ReadValue(manager.CreateRoot<Node>());
        Require(manager.RequestDestroy(outside).HasValue() && !manager.Resolve(outside) &&
                    manager.RequestDestroy(outside).HasValue() &&
                    manager.FlushPendingDestruction().HasValue() &&
                    HasError(manager.RequestDestroy(outside), ErrorCode::NotFound),
                "Outside dispatch, duplicate requests must remain pending until an explicit flush");
    }

    void VerifyDeferredShutdown()
    {
        TypeRegistry types;
        Require(types.Register<Node>("studio.shutdown_observer").HasValue() &&
                    types.Register<Tracked>("studio.shutdown_tracked").HasValue(),
                "Shutdown fixture types should register");
        CleanupTrace trace;
        trace.observerShouldResolve = false;
        ObjectRef<Tracked> retained;
        {
            ObjectManager manager(types);
            trace.observer = ReadValue(manager.CreateRoot<Node>());
            const auto pending = Track(manager, manager.CreateRoot<Tracked>(manager, trace, 1));
            retained = Track(manager, manager.CreateRoot<Tracked>(manager, trace, 2));
            (void)Track(manager, manager.CreateChild<Tracked>(retained, manager, trace, 3));
            Require(manager.RequestDestroy(pending).HasValue() && trace.count == 0 &&
                        manager.Resolve(trace.observer) && retained.HasLiveRegistry(),
                    "Unrelated roots must remain live until shutdown begins");
        }
        constexpr std::array expected{1, -1, 3, -3, 2, -2};
        Require(trace.count == expected.size() &&
                    std::equal(expected.begin(), expected.end(), trace.events.begin()) &&
                    trace.writesBlocked && trace.visibleStateCorrect &&
                    !retained.HasLiveRegistry() && !trace.observer.HasLiveRegistry(),
                "Shutdown must hide every root before callbacks and expire the registry on exit");
    }

    void VerifyDeepDeferredDestruction()
    {
        constexpr std::size_t depth = 8'192;
        TypeRegistry types;
        Require(types.Register<Node>("studio.deep_node").HasValue(),
                "Deep node type should register");
        ObjectManager manager(types);
        const auto root = ReadValue(manager.CreateRoot<Node>());
        auto leaf = root;
        for (std::size_t level = 1; level < depth; ++level)
        {
            leaf = ReadValue(manager.CreateChild<Node>(leaf));
        }
        Require(manager.RequestDestroy(root).HasValue() && !manager.Resolve(leaf) &&
                    manager.RequestDestroy(leaf).HasValue() &&
                    manager.FlushPendingDestruction().HasValue() &&
                    HasError(manager.RequestDestroy(leaf), ErrorCode::NotFound),
                "A deep hierarchy must become pending and drain through its final leaf");
    }

#if defined(NDEBUG)
    void VerifyObjectManagerWrongThread()
    {
        TypeRegistry types;
        Require(types.Register<Node>("studio.node").HasValue(), "Node registration should succeed");
        ObjectManager manager(types);
        const auto root = ReadValue(manager.CreateRoot<Node>());
        bool rejected = false;
        bool callbackRan = false;
        std::jthread worker(
            [&]
            {
                rejected =
                    !manager.Resolve(root) && manager.GetOwner(root).IsNull() &&
                    HasError(manager.CreateRoot<Node>(), ErrorCode::PermissionDenied) &&
                    HasError(manager.CreateChild<Node>(root), ErrorCode::PermissionDenied) &&
                    HasError(manager.Reparent(root, root), ErrorCode::PermissionDenied) &&
                    HasError(manager.DetachToRoot(root), ErrorCode::PermissionDenied) &&
                    HasError(manager.RequestDestroy(root), ErrorCode::PermissionDenied) &&
                    HasError(manager.FlushPendingDestruction(), ErrorCode::PermissionDenied) &&
                    HasError(manager.RunInDispatch(
                                 [&]
                                 {
                                     callbackRan = true;
                                 }),
                             ErrorCode::PermissionDenied);
            });
        worker.join();
        Require(rejected && !callbackRan && manager.Resolve(root),
                "Off-thread access must leave the manager unchanged");
    }
#endif
} // namespace Parity::Testing
