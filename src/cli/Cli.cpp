#include <Parity/Cli/Cli.h>

#include "CliInput.h"
#include "CliInvocation.h"
#include <string>
#include <utility>

namespace Parity::Cli
{
    namespace
    {
        struct Invocation
        {
            NamedActionRef action;
            InvocationContext context;
            ActionValue::Record arguments;
            ActionValueKind result;
        };

        Result<Invocation> Prepare(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                                   std::span<const std::string_view> tokens, const Caller& caller,
                                   Detail::FailureSource& source)
        {
            using Out = Result<Invocation>;
            if (!runtime.UsesDispatcher(dispatcher))
            {
                return Out::Failure({ErrorCode::Conflict,
                                     "CLI dispatcher does not belong to the Runtime",
                                     {},
                                     "cli_wrong_dispatcher"});
            }
            if (!Parity::Detail::IsSafeActionIdentity(caller.invocationId))
            {
                return Out::Failure(
                    Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::InvalidInvocationKey));
            }
            const auto path = Detail::ParsePath(tokens);
            if (!path)
            {
                source = Detail::FailureSource::Input;
                return Out::Failure(path.GetError());
            }
            auto resolved = runtime.Registry().FindNamedForCaller(path->id, caller.principal);
            if (!resolved)
            {
                if (resolved.GetError().Code() == ErrorCode::NotFound)
                {
                    source = Detail::FailureSource::UnknownCommand;
                }
                return Out::Failure(resolved.GetError());
            }
            auto arguments = Detail::ParseArguments(resolved->descriptor, tokens, path->words);
            if (!arguments)
            {
                source = Detail::FailureSource::Input;
                return Out::Failure(arguments.GetError());
            }
            InvocationContext context{std::string(caller.invocationId),
                                      InvocationOrigin::Human,
                                      {},
                                      arguments->expectedRevision,
                                      {},
                                      caller.principal};
            return Out::Success(Invocation{std::move(resolved->reference), std::move(context),
                                           std::move(arguments->values),
                                           resolved->descriptor.result});
        }
    } // namespace

    Result<ActionValue> Invoke(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                               std::span<const std::string_view> tokens, const Caller& caller,
                               std::stop_token stop)
    {
        Detail::InvocationStatus status;
        return Detail::InvokeForOutput(runtime, dispatcher, tokens, caller, status,
                                       std::move(stop));
    }

    Result<ActionValue> Detail::InvokeForOutput(ActionRuntime& runtime,
                                                CommandDispatcher& dispatcher,
                                                std::span<const std::string_view> tokens,
                                                const Caller& caller, InvocationStatus& status,
                                                std::stop_token stop)
    {
        status = {};
        return Parity::Detail::GuardResult(
            [&]() -> Result<ActionValue>
            {
                const auto request = Prepare(runtime, dispatcher, tokens, caller, status.source);
                if (!request)
                {
                    return Result<ActionValue>::Failure(request.GetError());
                }
                status.result = request->result;
                return request->action.InvokeObserved(dispatcher, request->context,
                                                      request->arguments, status.actionCompleted,
                                                      std::move(stop));
            });
    }

    Result<CommandTicket<ActionValue>> Submit(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                                              std::span<const std::string_view> tokens,
                                              const Caller& caller)
    {
        using Ticket = Result<CommandTicket<ActionValue>>;
        return Parity::Detail::GuardResult(
            [&]() -> Ticket
            {
                auto source = Detail::FailureSource::Operation;
                auto request = Prepare(runtime, dispatcher, tokens, caller, source);
                if (!request)
                {
                    return Ticket::Failure(request.GetError());
                }
                return request->action.Submit(dispatcher, std::move(request->context),
                                              std::move(request->arguments));
            });
    }

    Result<CommandCancellation>
    Detail::SubmitForOutput(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                            std::span<const std::string_view> tokens, const Caller& caller,
                            InvocationStatus& status, std::stop_token stop,
                            Delegate<void(CommandOutcome<ActionValue>&)> completion)
    {
        using Admission = Result<CommandCancellation>;
        status = {};
        return Parity::Detail::GuardResult(
            [&]() -> Admission
            {
                auto request = Prepare(runtime, dispatcher, tokens, caller, status.source);
                if (!request)
                {
                    return Admission::Failure(request.GetError());
                }
                status.result = request->result;
                return request->action.SubmitObserved(
                    dispatcher, std::move(request->context), std::move(request->arguments),
                    status.actionCompleted, std::move(stop), std::move(completion));
            });
    }
} // namespace Parity::Cli
