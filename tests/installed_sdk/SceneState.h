#ifndef PARITY_EXAMPLES_EXTERNAL_RENDERER_SCENE_STATE_H
#define PARITY_EXAMPLES_EXTERNAL_RENDERER_SCENE_STATE_H

#include <Parity/Actions/ActionDefinition.h>

namespace Parity::Examples
{
    inline constexpr ActionDefinition<void(float)> SetSceneMix{
        "preview.set_mix",
        "Set the scene texture intensity",
        ActionRisk::MutateReversible,
        {ActionParameter{"mix", ActionNumericRange{0.0f, 1.0f}}}};

    class SceneState final
    {
    public:
        [[nodiscard]] float Mix() const noexcept
        {
            return mix_;
        }

        [[nodiscard]] Result<void> SetMix(float value) noexcept;

    private:
        float mix_ = 0.5f;
    };
} // namespace Parity::Examples

#endif
