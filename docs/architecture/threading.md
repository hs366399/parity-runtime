# Threading and shutdown

## Owners and handoffs

| Component | Owner and handoff |
| --- | --- |
| Application, platform, and windows | The application loop runs on its owner thread. The owner starts, ticks and stops the session, pumps native events, opens windows and releases them. A worker may call the live `AppContext::Wake()`. The hosting thread schedules its own tick when it owns the loop. |
| Core managed objects and events | Registries, managers, events and connection tokens are owner-thread objects. Managed bindings resolve on that thread. Deferred destruction hides pending objects immediately and releases them at the owning dispatch safe point. |
| Actions | The owner registers actions and runs validators and handlers. Workers can copy stable `ActionRef` values and submit owned arguments through the bounded dispatcher. Borrowed data inside those values must remain valid through completion. Workers may cancel their tickets and wait for their results. The owner keeps draining while work remains. |
| Invocation ledger | Admission, replay, claim completion and closure synchronize on the ledger mutex. Each claim has one owner and completes once. The application checks the caller's current authority before each admission or replay. |
| Logging | Callback bindings are thread-local. A sink shared by callers provides its own synchronization. Keep logging outside locks that would make its callbacks reentrant. |

Owner-only APIs use the existing Debug affinity assertions and their documented Release error behavior. Tests exercise Release rejection where supported. Keep domain and widget pointers on the owner thread. Carry values, stable IDs, or supported weak references across threads.

## Lock ordering

- Keep the dispatcher queue mutex, ledger mutex and headless wake mutex in separate lock domains. Release one before entering another. Do not execute callbacks, handlers, validation, wake hooks, or result publication under the dispatcher queue lock. The ledger stores bounded bytes or immutable results and calls its clock before taking its mutex.
- The headless wake mutex guards the pending-wake predicate. The loop registers its stop callback before taking the mutex and destroys that callback after releasing it. A platform-backed wake uses the platform hook. Publish work before signaling. The application can remember an early headless wake.
- A stop request may run registered stop callbacks synchronously on the requesting thread. Request stop outside locks those callbacks could acquire. Worker waits on futures or joins occur outside queue, ledger, wake and application state locks.

## Shutdown order

1. On the owner, stop admitting invocation work and close ledger admission and replay. Ask producers to stop. Keep their wake target, dispatcher and borrowed state alive.
2. Finish active owner work and terminally complete or cancel queued work. Complete each outstanding ledger claim once, including abandoned or indeterminate work. Keep driving a producer's pending dependencies until it can exit.
3. Quiesce and join producers before destroying the dispatcher or its wake target. Close service action scopes before releasing borrowed service state. Keep that state alive until any active validation and handler return.
4. App stops and releases started services in reverse order, then releases the module and its windows, then the platform. A failed service start owns cleanup of its own partial startup.

## Real-time audio handoff

The audio integration will use one preallocated single-producer, single-consumer ring per real-time producer for fixed-size telemetry samples. Publish the write cursor with release ordering and observe it with acquire ordering. Apply the same ownership ordering to the read cursor before slot reuse. When full, the producer drops the newest sample and increments a drop counter. Verify that required atomics are lock-free on each supported real-time target.

The audio callback uses no memory allocation, locks, throwing operations, logging, dispatcher submission, native wake, or GUI mutation. The owner consumes telemetry on its tick. Any wake relay runs outside the audio callback. Quiesce the callback before releasing storage. Ordinary workers continue using the bounded dispatcher. M27.03 and M27.08 own implementation and hardware evidence carried from R3.1:M19.02 and R3.1:M19.12.
