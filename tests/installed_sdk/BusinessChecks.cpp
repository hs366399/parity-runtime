#include "BusinessModule.h"
#include "ExampleResult.h"
#include "SceneState.h"

#if !defined(PARITY_SDK_BUSINESS_STATIC)
#include <array>
#include <filesystem>
#include <windows.h>
#endif

#include <iostream>
#include <stdexcept>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void Exercise(ActionRegistry& registry, const InvocationContext& context, CreateBusiness create,
                  DestroyBusiness destroy)
    {
        const auto id = Take(ActionId::Parse(SetSceneMix.Declaration().id));
        float observed = -1;
        std::unique_ptr<BusinessModule, DestroyBusiness> module(nullptr, destroy);
        auto scope = Take(registry.CreateScope());
        module.reset(create(scope, observed));
        Require(module && observed == 0.5f, "Expected a fresh instance and action registration");
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        const auto action = Take(registry.Find<void(float)>(id));
        auto changed = Take(action.Submit(*dispatcher, context, 0.75f));
        Require(observed == 0.5f && Take(dispatcher->Drain()).processed == 1,
                "Expected the action to wait for owner dispatch");
        Check(changed.TakeFuture().get());
        Require(observed == 0.75f, "Static and DLL business effects must agree");

        auto pending = Take(action.Submit(*dispatcher, context, 0.25f));
        Check(dispatcher->Shutdown());
        const auto cancelled = pending.TakeFuture().get();
        Require(!cancelled && cancelled.TryError()->Code() == ErrorCode::Cancelled &&
                    observed == 0.75f && dispatcher->PendingCount() == 0,
                "Shutdown must cancel admitted work before module retirement");
        Check(scope.Close());
        const auto expired = action.Invoke(*dispatcher, context, 1.0f);
        Require(!expired && expired.TryError()->Code() == ErrorCode::NotFound &&
                    !registry.Find<void(float)>(id),
                "The old reference and registration must be retired");
        // Even an expired weak action reference can own a DLL-instantiated control block.
        // Destroy the references, tickets, dispatcher and the opaque instance in this scope.
    }

#if !defined(PARITY_SDK_BUSINESS_STATIC)
    constexpr wchar_t BusinessFile[] = L"parity_sdk_scene_business.dll";

    std::filesystem::path AppLocalModule()
    {
        std::array<wchar_t, 32768> executable{};
        const auto length =
            GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        Require(length != 0 && length < executable.size(), "Could not locate the executable");
        const auto path = std::filesystem::path(executable.data()).parent_path() / BusinessFile;
        Require(path.is_absolute(), "The app-local module path must be absolute");
        return path;
    }

    struct LoadedBusiness
    {
        explicit LoadedBusiness(const std::filesystem::path& path)
            : handle(
                  LoadLibraryExW(path.c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
        {
            Require(handle != nullptr, "Could not load the app-local business module");
        }

        ~LoadedBusiness()
        {
            if (handle)
            {
                FreeLibrary(handle);
            }
        }

        LoadedBusiness(const LoadedBusiness&) = delete;
        LoadedBusiness& operator=(const LoadedBusiness&) = delete;

        void Close()
        {
            Require(FreeLibrary(handle) != 0, "Could not unload the app-local business module");
            handle = nullptr;
        }

        HMODULE handle;
    };
#endif
} // namespace

int main()
{
    try
    {
        ActionRegistry registry(ActionPolicy{});
        InvocationContext context;
        context.origin = InvocationOrigin::Human;
        context.principal = Take(registry.Authority()->Issue("sdk.operator", {true, true}));
#if defined(PARITY_SDK_BUSINESS_STATIC)
        Exercise(registry, context, &ParitySdkCreateBusiness, &ParitySdkDestroyBusiness);
        std::cout << "Static business action and retirement passed\n";
#else
        const auto path = AppLocalModule();
        Require(GetModuleHandleW(path.c_str()) == nullptr, "Module was already loaded");
        for (int session = 0; session < 2; ++session)
        {
            LoadedBusiness module(path);
            Require(GetModuleHandleW(path.c_str()) == module.handle,
                    "The absolute path did not identify the loaded business module");
            const auto create = reinterpret_cast<CreateBusiness>(
                GetProcAddress(module.handle, "ParitySdkCreateBusiness"));
            const auto destroy = reinterpret_cast<DestroyBusiness>(
                GetProcAddress(module.handle, "ParitySdkDestroyBusiness"));
            Require(create && destroy, "The module did not export the two expected entry points");
            Exercise(registry, context, create, destroy);
            module.Close();
            Require(GetModuleHandleW(path.c_str()) == nullptr, "Business module remained loaded");
        }
        std::cout << "DLL business action, retirement, unload and reload passed\n";
#endif
        return 0;
    }
    catch (const Error& error)
    {
        std::cerr << error.Message() << ' ' << error.Details().value_or("") << '\n';
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
