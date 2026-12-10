#ifndef PARITY_TESTS_APPLICATION_LOOP_FIXTURE_H
#define PARITY_TESTS_APPLICATION_LOOP_FIXTURE_H

#include <Parity/Application/Application.h>

#include "Test.h"
#include <array>
#include <functional>
#include <string_view>

namespace Parity::Testing::ApplicationLoopFixture
{
    using namespace std::chrono_literals;
    using Work = Result<ApplicationWork>;

    inline const Error TestError{ErrorCode::IoError, "Injected loop failure", "original details"};

    struct Probe
    {
        std::function<Work(AppContext&)> onTick;
        std::function<void(AppContext&)> onCompose;
        std::array<char, 16> cleanup{};
        std::size_t cleanupCount = 0;
        std::size_t ticks = 0;
        bool withLoop = false;
        bool failComposition = false;

        void Trace(char marker) noexcept
        {
            cleanup[cleanupCount++] = marker;
        }

        [[nodiscard]] std::string_view Cleanup() const noexcept
        {
            return {cleanup.data(), cleanupCount};
        }
    };

    class TestService final : public AppService
    {
    public:
        TestService(Probe& probe, char started) : probe_(probe), started_(started)
        {
        }

        ~TestService() override
        {
            probe_.Trace(static_cast<char>(started_ - 'A' + 'a'));
        }

        Result<void> Start(AppContext&) override
        {
            return Result<void>::Success();
        }

        void Stop() noexcept override
        {
            probe_.Trace(started_);
        }

    private:
        Probe& probe_;
        char started_;
    };

    class TestModule final : public ApplicationModule
    {
    public:
        explicit TestModule(Probe& probe) : probe_(probe)
        {
        }

        ~TestModule() override
        {
            probe_.Trace('m');
        }

        Result<void> Compose(AppContext& context) override
        {
            Require((context.GetLoop() != nullptr) == probe_.withLoop,
                    "Loop adapter must be available to composition");
            if (probe_.onCompose)
            {
                probe_.onCompose(context);
            }
            auto first = context.AddService(std::make_unique<TestService>(probe_, 'A'));
            if (!first.HasValue())
            {
                return first;
            }
            if (probe_.failComposition)
            {
                return Result<void>::Failure(TestError);
            }
            return context.AddService(std::make_unique<TestService>(probe_, 'B'));
        }

        Work OnTick(AppContext& context) override
        {
            ++probe_.ticks;
            return probe_.onTick ? probe_.onTick(context) : Work::Success(ApplicationWork::Idle);
        }

    private:
        Probe& probe_;
    };

    inline void CheckWork(Work result, ApplicationWork expected)
    {
        Require(result.TryValue() && *result.TryValue() == expected, "Unexpected tick result");
    }
} // namespace Parity::Testing::ApplicationLoopFixture

#endif
