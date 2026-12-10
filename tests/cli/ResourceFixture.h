#ifndef PARITY_TEST_RESOURCE_FIXTURE_H
#define PARITY_TEST_RESOURCE_FIXTURE_H

#include <Parity/Actions/ActionBindings.h>
#include <Parity/Resources/LocalResourceGrants.h>

#include <array>
#include <filesystem>

namespace Parity::Testing
{
    struct ResourceFixture
    {
        std::optional<LocalResourceGrants> grants;

        Result<void> Configure(ActionAuthority& authority, const ActionPrincipal& principal)
        {
            grants.emplace(authority);
            struct Declaration
            {
                ResourceId id;
                ResourcePurpose purpose;
                const char* directory;
            };
            constexpr std::array declarations{
                Declaration{{1}, ResourcePurpose::Read, "source"},
                Declaration{{2}, ResourcePurpose::RepositoryWrite, "repository"},
                Declaration{{3}, ResourcePurpose::RestoreWrite, "restore"},
                Declaration{{4}, ResourcePurpose::Read, "media"},
            };
            for (const auto& declaration : declarations)
            {
                const auto root = std::filesystem::absolute(declaration.directory).u8string();
                const auto granted =
                    grants->Grant(principal, declaration.id, declaration.purpose,
                                  {reinterpret_cast<const char*>(root.data()), root.size()});
                if (!granted)
                {
                    return granted;
                }
            }
            return Result<void>::Success();
        }

        Result<std::uint64_t> Read(const InvocationContext& context, std::stop_token stop,
                                   std::uint64_t id)
        {
            auto lease = grants->Acquire(context.principal, {id}, ResourcePurpose::Read);
            if (!lease)
            {
                return Result<std::uint64_t>::Failure(lease.GetError());
            }
            std::array<std::byte, 64> bytes{};
            const std::array<std::string, 1> path{"fixture.txt"};
            auto read = lease->Read(path, bytes, stop);
            return read ? Result<std::uint64_t>::Success(read.Value())
                        : Result<std::uint64_t>::Failure(read.GetError());
        }

        Result<void> Write(const InvocationContext& context, std::stop_token stop, std::uint64_t id,
                           ResourcePurpose purpose)
        {
            auto lease = grants->Acquire(context.principal, {id}, purpose);
            if (!lease)
            {
                return Result<void>::Failure(lease.GetError());
            }
            constexpr std::array bytes{std::byte{0x50}, std::byte{0x52}};
            const std::array<std::string, 1> path{"new.txt"};
            auto writing = lease->PrepareNew(path, bytes, stop);
            return writing ? writing->Publish(stop) : Result<void>::Failure(writing.GetError());
        }
    };

    inline constexpr auto resourceBindings = MakeActionBindings(
        BindContextAction(
            ActionDefinition<std::uint64_t(std::uint64_t)>{
                "resource.read",
                "Count bytes in the approved fixture resource",
                ActionRisk::Read,
                {ActionParameter{"resource"}},
                {ActionSemanticKind::Query}},
            &ResourceFixture::Read),
        BindContextAction(
            ActionDefinition<void(std::uint64_t)>{
                "resource.store",
                "Publish a new fixture file in the approved repository",
                ActionRisk::ExternalEffect,
                {ActionParameter{"resource"}}},
            [](ResourceFixture& receiver, const InvocationContext& context, std::stop_token stop,
               std::uint64_t id)
            {
                return receiver.Write(context, stop, id, ResourcePurpose::RepositoryWrite);
            }),
        BindContextAction(
            ActionDefinition<void(std::uint64_t)>{
                "resource.restore",
                "Publish a new fixture file in the approved restore root",
                ActionRisk::ExternalEffect,
                {ActionParameter{"resource"}}},
            [](ResourceFixture& receiver, const InvocationContext& context, std::stop_token stop,
               std::uint64_t id)
            {
                return receiver.Write(context, stop, id, ResourcePurpose::RestoreWrite);
            }));
} // namespace Parity::Testing

#endif
