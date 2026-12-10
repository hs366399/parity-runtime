# Public headers

Public headers will use this include root, with modules under `Parity/`. For example, the Core module will expose headers as `<Parity/Core/Header.h>`. Use the same include spellings in a source-tree build and in an installed package.

Each exported header should be self-contained. Keep platform, renderer, and other implementation-only headers in their owning source modules. Build targets that export headers should use `parity_configure_library` to set the build and install include paths.

## Core

In a source-tree build, link `Parity::Core` and include `<Parity/Parity.h>` or select the specific `<Parity/Core/...>` headers. CMake generates `Version.h` and supplies its include path through the Core target.

- Use `CurrentPlatform` and `CurrentCompiler` for compile-time host and compiler checks.
- Use `PR_LOG_TRACE`, `PR_LOG_DEBUG`, `PR_LOG_INFO`, `PR_LOG_WARN`, `PR_LOG_ERROR`, and `PR_LOG_CRITICAL` with one message. The macros pass the text literally and use spdlog console output on standard error by default.
- To route macros to custom output, keep the binding returned by `Logger::BindCallback()` alive on the calling thread. A nested binding replaces the current callback in its scope. Destruction restores the previous callback or default console output. Logging inside a callback and messages whose callback throws go to the console. Copy a message if it needs to survive the call.
- Construct a `Logger` with an `ILogSink` that outlives it for explicit instance-based logging. A sink receives the severity and message synchronously. Synchronize shared sinks where necessary.
- Use `PARITY_ASSERT` for debug programmer checks. Keep required effects outside the assertion because Release builds omit its condition under `NDEBUG`.
- Construct `Result<T>` or `Result<void>` with `Success` or `Failure`. Inspect it with `HasValue`, `TryValue` for value results, and `TryError`. The pointer observers borrow from a live result. Create a new result to represent a new outcome.
- Use `Delegate<R(Args...)>` for one typed callable. Assign a free function or copyable lambda, or use `Delegate::Bind(object, method)` for a borrowed member. Keep the object and any returned references alive through use.
- Use `Event<Args...>` for synchronous notifications. Keep the `Connection` from a successful `Connect()` to stay subscribed. Use the event and live connections on the owner's thread.
- Use `ConnectManaged(manager, ref, method)` for a managed member. The event resolves the reference on delivery and disconnects a target it finds unavailable. Inspect `Broadcast()` for dispatch errors.

```cpp
void WriteToTheApplicationLog(Parity::LogSeverity severity, std::string_view message);

void Run() {
    const auto binding = Parity::Logger::BindCallback(WriteToTheApplicationLog);
    PR_LOG_WARN("Warning message");
}
```

## Actions

Link `Parity::Actions` and include `<Parity/Actions/CommandDispatcher.h>`. Create the dispatcher on the thread that runs domain commands. Give it a thread-safe wake hook that schedules owner work, such as a call to `AppContext::Wake()` from application composition. An SDK-free host supplies its own scheduler.

- Pass the same `Result<T>(const InvocationContext&, std::stop_token)` callable to `Invoke<T>()` or `Submit<T>()`. The context owns its invocation ID and carries origin, optional deadline, and optional expected revision. Registry validation is scheduled for later tasks.
- Move the future out of a successful submission ticket once with `TakeFuture()`. Keep the owner draining while work is queued. `Drain()` handles up to 64 entries by default and its `workRemaining` flag indicates that the next tick should continue.
- Call `RequestCancellation()` to request a skip before execution or cooperation from an active callable. Caller wait timeouts and dispatch deadlines have separate semantics. See the ADR for wake failure, result delivery, and shutdown behavior.

Use `<Parity/Actions/ActionRegistry.h>` to register typed service actions. Parse an ID with `ActionId::Parse()`, create a service scope with `ActionRegistry::CreateScope()`, and use `scope.Register<Signature>()` to bind a handler and optional validator. Resolve an existing action with `registry.Find<Signature>()`. The registry rejects a duplicate ID across every signature.

- Keep the scope on the registry owner thread. Close it before releasing a service that its handler borrows. A running handler can finish while its registration is retired.
- Invoke the `ActionRef` with a dispatcher owned by the registry thread. Direct `Invoke()` accepts an optional stop token after the typed arguments. Queued `Submit()` accepts owned values and returns a cancelable ticket. Keep any data borrowed inside those values alive through completion.
- Both paths resolve the exact registration before validation, and a successful validator receives the same metadata as the handler. If a scope closes during validation, the handler does not start. The optional principal ID is caller-supplied metadata.

To declare an external-facing action contract, pass an `ActionDescriptor` to `scope.RegisterDescribed<Signature>()` with the same typed handler and optional validator. Give each parameter a unique name and a value kind that matches its C++ type in declaration order. Supply a positive schema revision and an explicit risk class. On the owner thread, `CopyDescriptor()` returns an owning snapshot and `CheckAvailability(context)` queries the optional domain hook. Dispatch-time policy enforcement follows in M13.04. Rebuild Actions and its C++ consumers together after this update.

Use `registry.Query()` for internal discovery. It returns described actions in lexical order, with optional prefix and risk filters and up to 64 descriptors per page. Pass the returned `next` cursor with the same filters. On a catalog-change conflict, restart the query. Use `scope.Unregister(id)` to remove one action or `scope.UpdateDescribed<Signature>()` to publish a replacement in the same scope. Obtain a new reference after replacement.

Use `<Parity/Actions/ActionCodec.h>` for native conversion to and from owned `ActionValue` trees. `DescribeActionType<T>()` supplies the details for a composite argument or result. Specialize `ActionEnumTraits<T>` with a qualified ID and a symbol array, or `ActionRecordTraits<T>` with a qualified ID and a tuple of `ActionMember` declarations. The codecs support explicit null for optional values, ordered lists and exact record keys. Rebuild Actions and its C++ consumers together for the expanded descriptor layout.

Use `<Parity/Actions/InvocationLedger.h>` to de-duplicate explicitly admitted requests. Authenticate and authorize each request before calling `Admit()`, then pass the principal, invocation ID, action ID and canonical argument bytes. Submit only after obtaining an `InvocationClaim`, and complete the claim with its terminal result. Handle replay and rejection directly. Dispatcher admission errors use `Error::reason` to distinguish full and closed states.
