#include <Parity/Application/Application.h>

#include <cstdlib>
#include <string_view>
#include <utility>

namespace
{
    using namespace Parity;
    constexpr std::string_view utf8 = "launch-\xE2\x98\x83";
    int composed = 0;
    int stopped = 0;
    int ticks = 0;

    bool ValidArgs(const AppContext& context) noexcept
    {
        const auto arguments = context.GetArguments();
        return arguments.size() == 2 && arguments[0] == utf8 && arguments[1].empty();
    }

    class ArgumentService final : public AppService
    {
    public:
        explicit ArgumentService(const AppContext& context) : context_(context)
        {
        }

        Result<void> Start(AppContext&) override
        {
            return ValidArgs(context_)
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }

        void Stop() noexcept override
        {
            if (ValidArgs(context_))
            {
                ++stopped;
            }
        }

    private:
        const AppContext& context_;
    };

    class Module final : public ApplicationModule
    {
        Result<void> Compose(AppContext& context) override
        {
            ++composed;
            return context.AddService(std::make_unique<ArgumentService>(context));
        }

        Result<ApplicationWork> OnTick(AppContext& context) override
        {
            ++ticks;
            return ValidArgs(context) ? Result<ApplicationWork>::Success(ApplicationWork::Stop)
                                      : Result<ApplicationWork>::Failure(
                                            Error::Builtin(ErrorCode::InvalidArguments));
        }
    };

    Result<ApplicationDefinition> Create()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity SDK custom main"}, std::make_unique<Module>()});
    }

    class UnusedLoop final : public ApplicationLoop
    {
        Result<void> Pump() override
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InternalError));
        }

        Result<void> Wait(std::optional<SchedulingTime>) override
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InternalError));
        }

        Result<ApplicationWork> DispatchReady(const bool&) override
        {
            return Result<ApplicationWork>::Failure(Error::Builtin(ErrorCode::InternalError));
        }

        Result<void> Wake() override
        {
            return Result<void>::Success();
        }
    };

    Result<ApplicationDefinition> CreateAdapted()
    {
        auto definition = Create();
        definition->loop = std::make_unique<UnusedLoop>();
        return definition;
    }
} // namespace

int main()
{
    const auto ran =
        RunApplication(Create, ApplicationLaunchMode::Headless, {std::string(utf8), ""});
    std::stop_source stop;
    stop.request_stop();
    const auto skipped = RunApplication(Create, ApplicationLaunchMode::Default,
                                        {std::string(utf8), ""}, stop.get_token());
    const auto invalid = RunApplication(Create, ApplicationLaunchMode::Headless, {"invalid-\xff"});
    const auto adapted = RunApplication(CreateAdapted, ApplicationLaunchMode::Default,
                                        {std::string(utf8), ""}, stop.get_token());
    return ran && skipped && !invalid && invalid.GetError().Code() == ErrorCode::InvalidArguments &&
                   !adapted && adapted.GetError().Code() == ErrorCode::InvalidArguments &&
                   composed == 3 && stopped == 3 && ticks == 1
               ? EXIT_SUCCESS
               : EXIT_FAILURE;
}
