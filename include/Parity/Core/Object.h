#ifndef PARITY_CORE_OBJECT_H
#define PARITY_CORE_OBJECT_H

#include <Parity/Core/Export.h>
#include <Parity/Core/Result.h>

namespace Parity
{
    class PARITY_CORE_API Object
    {
    public:
        virtual ~Object();

        Object(const Object&) = delete;
        Object& operator=(const Object&) = delete;

    protected:
        Object() = default;

        // The manager calls these on its owner thread with structural mutations blocked.
        // Initialization runs before the object can be resolved. OnCreated runs after activation.
        virtual Result<void> OnInitialize();
        virtual void OnCreated() noexcept;
        // The manager has released the object's slot before this final cleanup hook.
        virtual void OnDestroy() noexcept;

    private:
        friend class ObjectManager;
    };
} // namespace Parity

#endif
