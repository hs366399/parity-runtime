#include <Parity/Parity.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace
{
    using Parity::LogSeverity;

    bool VerifyMetadata()
    {
        std::string version = std::to_string(Parity::VersionMajor) + "." +
                              std::to_string(Parity::VersionMinor) + "." +
                              std::to_string(Parity::VersionPatch);
        if (!Parity::VersionPrerelease.empty())
        {
            version += '-';
            version += Parity::VersionPrerelease;
        }
        return version == Parity::VersionString &&
               Parity::CurrentPlatform != Parity::Platform::Unknown &&
               Parity::CurrentCompiler != Parity::Compiler::Unknown;
    }

    bool VerifyResults()
    {
        const auto value = Parity::Result<int>::Success(42);
        const auto failed = Parity::Result<int>::Failure(
            {Parity::ErrorCode::NotFound, "smoke error", "safe diagnostic details"});
        const auto emptyValue = Parity::Result<void>::Success();
        const auto emptyFailed = Parity::Result<void>::Failure(
            {Parity::ErrorCode::IoError, "smoke I/O error", std::nullopt});

        const auto* error = failed.TryError();
        const auto* emptyError = emptyFailed.TryError();
        return value.HasValue() && value.TryValue() && *value.TryValue() == 42 &&
               !value.TryError() && !failed.HasValue() && !failed.TryValue() && error &&
               error->Code() == Parity::ErrorCode::NotFound && error->Message() == "smoke error" &&
               error->Details() == "safe diagnostic details" && emptyValue.HasValue() &&
               !emptyValue.TryError() && !emptyFailed.HasValue() && emptyError &&
               emptyError->Code() == Parity::ErrorCode::IoError && !emptyError->Details();
    }

    bool VerifyAssertions()
    {
        int evaluations = 0;
        PARITY_ASSERT(++evaluations == 1);
#if defined(NDEBUG)
        return evaluations == 0;
#else
        return evaluations == 1;
#endif
    }

    bool VerifyObjectHandles()
    {
        const Parity::ObjectHandle invalid;
        const Parity::ObjectHandle first{0, 1};
        const Parity::ObjectHandle reused{0, 2};
        const Parity::ObjectRef<int> empty;
        return !invalid.IsValid() && first.IsValid() && first != reused && empty.IsNull() &&
               !empty.HasLiveRegistry() && empty.GetHandle() == invalid;
    }

    bool VerifyObjectRegistry()
    {
        int first = 17;
        int next = 42;
        const auto created = Parity::ObjectRegistry::Create(0);
        const auto* instance = created.TryValue();
        if (!instance || !*instance)
        {
            return false;
        }
        auto& registry = **instance;
        const auto firstRegistration = registry.Register(first);
        const auto* firstRef = firstRegistration.TryValue();
        if (!firstRef || registry.Resolve(*firstRef) != &first || !registry.Unregister(*firstRef))
        {
            return false;
        }

        const auto nextRegistration = registry.Register(next);
        const auto* nextRef = nextRegistration.TryValue();
        return nextRef && firstRef->GetHandle().index == nextRef->GetHandle().index &&
               firstRef->GetHandle().generation != nextRef->GetHandle().generation &&
               registry.Resolve(*firstRef) == nullptr && registry.Resolve(*nextRef) == &next &&
               registry.Unregister(*nextRef);
    }

    bool VerifyTypeRegistry()
    {
        struct Sample : Parity::Object
        {
        };
        const Sample sample;
        Parity::TypeRegistry registry;
        const auto registration = registry.Register<Sample>("parity.smoke.sample");
        const auto* info = registry.Find(sample);
        const auto* root = registry.Find<Parity::Object>();
        return registration.TryValue() && info && root && *registration.TryValue() == info &&
               registry.Find("parity.smoke.sample") == info && info->IsA(*root);
    }

    bool VerifyObjectManager()
    {
        struct Sample : Parity::Object
        {
        };
        Parity::TypeRegistry types;
        if (!types.Register<Sample>("parity.smoke.owned").HasValue())
        {
            return false;
        }
        Parity::ObjectManager manager(types);
        const auto root = manager.CreateRoot<Sample>();
        const auto* rootRef = root.TryValue();
        if (!rootRef)
        {
            return false;
        }
        const auto child = manager.CreateChild<Sample>(*rootRef);
        const auto* childRef = child.TryValue();
        if (!childRef || !manager.Resolve(*childRef) ||
            manager.ResolveAs<Sample>(manager.GetOwner(*childRef)) != manager.Resolve(*rootRef) ||
            manager.Reparent(*rootRef, *childRef).HasValue() ||
            !manager.DetachToRoot(*childRef).HasValue() || !manager.GetOwner(*childRef).IsNull())
        {
            return false;
        }
        const auto dispatched = manager.RunInDispatch(
            [&]
            {
                return manager.RequestDestroy(*childRef);
            });
        return dispatched.HasValue() && !manager.Resolve(*childRef) && manager.Resolve(*rootRef);
    }

    bool VerifyLogging()
    {
        struct Entry
        {
            LogSeverity severity;
            std::string_view text;
        };

        constexpr std::array expected{
            Entry{LogSeverity::Trace, "Trace"},
            Entry{LogSeverity::Debug, "Debug"},
            Entry{LogSeverity::Info, "Info"},
            Entry{LogSeverity::Warning, "Warning {literal}"},
            Entry{LogSeverity::Error, "Error"},
            Entry{LogSeverity::Critical, "Critical"},
            Entry{LogSeverity::Info, "Outer callback restored"},
        };
        std::size_t count = 0;
        bool matches = true;
        const auto binding = Parity::Logger::BindCallback(
            [&](auto severity, auto message)
            {
                if (count >= expected.size() || severity != expected[count].severity ||
                    message != expected[count].text)
                {
                    matches = false;
                }
                ++count;
            });

        PR_LOG_TRACE("Trace");
        PR_LOG_DEBUG("Debug");
        PR_LOG_INFO("Info");
        PR_LOG_WARN("Warning {literal}");
        PR_LOG_ERROR("Error");
        PR_LOG_CRITICAL("Critical");

        bool nestedMatches = false;
        {
            const auto nested = Parity::Logger::BindCallback(
                [&](auto severity, auto message)
                {
                    nestedMatches = severity == LogSeverity::Info && message == "Nested callback";
                    PR_LOG_DEBUG("Nested logging uses the console");
                });
            PR_LOG_INFO("Nested callback");
        }

        std::jthread worker(
            []
            {
                PR_LOG_INFO("Unbound worker uses the console");
            });
        worker.join();

        {
            const auto throwing = Parity::Logger::BindCallback(
                [](auto, auto)
                {
                    throw std::runtime_error("smoke callback failure");
                });
            PR_LOG_INFO("Logging falls back to the console after a callback exception");
        }
        PR_LOG_INFO("Outer callback restored");
        return matches && nestedMatches && count == expected.size();
    }
} // namespace

int main()
{
    PR_LOG_INFO("Parity Core smoke check");
    if (!VerifyMetadata() || !VerifyResults() || !VerifyAssertions() || !VerifyObjectHandles() ||
        !VerifyObjectRegistry() || !VerifyTypeRegistry() || !VerifyObjectManager() ||
        !VerifyLogging())
    {
        PR_LOG_ERROR("Parity Core smoke check failed");
        return EXIT_FAILURE;
    }
    PR_LOG_INFO("Parity Core smoke check passed");
    return EXIT_SUCCESS;
}
