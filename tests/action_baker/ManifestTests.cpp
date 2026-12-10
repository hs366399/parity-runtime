#include "Manifest.h"
#include "Provider.h"
#include "Test.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
    using namespace Parity;
    using namespace Parity::Tools::ActionBaker;
    using Parity::Testing::Require;

    template <typename T> T Take(Result<T> result)
    {
        if (const auto* error = result.TryError())
        {
            throw std::runtime_error(std::string(error->Reason().value_or(error->Message())));
        }
        return std::move(result).TakeValue();
    }

    void Reject(const std::vector<ActionDescriptor>& catalog, ErrorCode code,
                std::string_view reason)
    {
        const auto result = BuildManifest(catalog);
        const auto* error = result.TryError();
        Require(error && error->Code() == code && error->Reason() == reason,
                "Manifest validation accepted a bad schema or used the wrong diagnostic");
    }

    void Validate()
    {
        const auto good = Take(DescribeApplicationActions());
        Require(good.size() == 4, "Missing fixture actions");
        const auto expected = Take(BuildManifest(good));
        auto changed = good;
        std::ranges::reverse(changed);
        Require(Take(BuildManifest(changed)) == expected, "Storage order affected manifest bytes");
        Require(Take(BuildManifest({})) == "{\"actions\":[]}\n", "Empty manifest layout changed");
        changed.push_back(good.front());
        Reject(changed, ErrorCode::Conflict, "duplicate_action_id");

        changed = good;
        changed[0].result = static_cast<ActionValueKind>(1234);
        Reject(changed, ErrorCode::InvalidArguments, "invalid_manifest_schema");
        changed[0] = good[0];
        changed[0].description.push_back(static_cast<char>(0xff));
        Reject(changed, ErrorCode::InvalidArguments, "invalid_manifest_schema");
        changed[0] = good[0];
        changed[0].arguments[0].typeDetails.emplace(ActionValueKind::UInt64);
        Reject(changed, ErrorCode::InvalidArguments, "invalid_manifest_schema");
        changed[0] = good[0];
        Require(changed[2].resultDetails.has_value(), "Missing fixture record type");
        changed[2].resultDetails->names[0] = "different_mode";
        Reject(changed, ErrorCode::InvalidArguments, "invalid_manifest_schema");
        changed[2] = good[2];
        changed[2].resultDetails->children.clear();
        Reject(changed, ErrorCode::InvalidArguments, "invalid_manifest_schema");
    }

    void Benchmark()
    {
        const auto inventory = Take(DescribeApplicationActions());
        constexpr unsigned repetitions = 8192;
        std::size_t bytes = 0;
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < repetitions; ++i)
        {
            bytes += Take(BuildManifest(inventory)).size();
        }
        const auto elapsed =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
        std::cout << "manifest_ns\t" << elapsed.count() / repetitions << "\tbytes\t"
                  << bytes / repetitions << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const auto mode = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
        if (mode == "benchmark")
        {
            Benchmark();
        }
        else
        {
            Require(mode.empty(), "Invalid manifest test mode");
            Validate();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
