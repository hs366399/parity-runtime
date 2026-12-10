#include "BusinessModule.h"

#include "SceneState.h"

namespace Parity::Examples
{
    class BusinessModule final
    {
    public:
        explicit BusinessModule(float& observation) noexcept : observation_(observation)
        {
            observation_ = scene_.Mix();
        }

        Result<void> SetMix(float value) noexcept
        {
            auto result = scene_.SetMix(value);
            observation_ = scene_.Mix();
            return result;
        }

    private:
        SceneState scene_;
        float& observation_;
    };

    BusinessModule* ParitySdkCreateBusiness(ActionScope& scope, float& observation) noexcept
    {
        try
        {
            auto module = std::make_unique<BusinessModule>(observation);
            auto registered = RegisterAction(scope, SetSceneMix, *module, &BusinessModule::SetMix);
            return registered ? module.release() : nullptr;
        }
        catch (...)
        {
            return nullptr;
        }
    }

    void ParitySdkDestroyBusiness(BusinessModule* module) noexcept
    {
        delete module;
    }
} // namespace Parity::Examples
