#include <Parity/Parity.h>

#include <string_view>

int main()
{
    struct ConsumerObject : Parity::Object
    {
    };
    Parity::TypeRegistry types;
    if (!types.Register<ConsumerObject>("consumer.object").HasValue())
    {
        return 1;
    }
    Parity::ObjectManager manager(types);
    const auto result = manager.CreateRoot<ConsumerObject>();
    const auto* ref = result.TryValue();
    if (!ref || !manager.Resolve(*ref))
    {
        return 1;
    }
    const auto dispatch = manager.RunInDispatch(
        [&]
        {
            return manager.RequestDestroy(*ref);
        });
    if (!dispatch.HasValue() || manager.Resolve(*ref) ||
        !manager.FlushPendingDestruction().HasValue())
    {
        return 1;
    }

    constexpr std::string_view message = "Core consumer";
    bool received = false;
    const auto binding = Parity::Logger::BindCallback(
        [&](Parity::LogSeverity severity, std::string_view text)
        {
            received = severity == Parity::LogSeverity::Warning && text == message;
        });
    PR_LOG_WARN(message);

    return received && !Parity::VersionString.empty() ? 0 : 1;
}
