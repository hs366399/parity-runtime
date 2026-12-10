#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Resources/LocalResourceGrants.h>

#include "Test.h"
#include <array>
#include <filesystem>
#include <future>
#include <iostream>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;

    template <class T> T Take(Result<T> result)
    {
        if (!result)
        {
            throw std::runtime_error("Expected native success, error " +
                                     std::to_string(static_cast<int>(result.GetError().Code())));
        }
        return std::move(result).TakeValue();
    }

    std::string Absolute(const char* relative)
    {
        const auto path = std::filesystem::absolute(relative).u8string();
        return {reinterpret_cast<const char*>(path.data()), path.size()};
    }

    void Verify()
    {
        auto commands = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        ActionRuntime runtime(*commands, {});
        auto& authority = *runtime.Registry().Authority();
        LocalResourceGrants grants(authority);
        const auto agent = Take(authority.Issue("fixture.agent", {}));
        const auto other = Take(authority.Issue("fixture.other", {}));
        using Purpose = ResourcePurpose;
        Require(grants.Grant(agent, {1}, Purpose::Read, Absolute("source")).HasValue(),
                "Source grant failed");
        Require(
            grants.Grant(agent, {2}, Purpose::RepositoryWrite, Absolute("repository")).HasValue(),
            "Repository grant failed");
        Require(grants.Grant(agent, {3}, Purpose::RestoreWrite, Absolute("restore")).HasValue(),
                "Restore grant failed");
        Require(!grants.Grant(agent, {4}, Purpose::RepositoryWrite, Absolute("SOURCE/nested")) &&
                    !grants.Grant(agent, {5}, Purpose::Read, Absolute("repository/nested")) &&
                    !grants.Grant(agent, {6}, Purpose::RestoreWrite, Absolute("repository")),
                "Overlapping or aliased roots were admitted");
        Require(!grants.Acquire(other, {1}, Purpose::Read) &&
                    !grants.Acquire(agent, {1}, Purpose::RestoreWrite) &&
                    !grants.Acquire(agent, {99}, Purpose::Read),
                "Resource identity or purpose bypassed its grant");

        auto read = Take(grants.Acquire(agent, {1}, Purpose::Read));
        auto repo = Take(grants.Acquire(agent, {2}, Purpose::RepositoryWrite));
        auto restore = Take(grants.Acquire(agent, {3}, Purpose::RestoreWrite));
        std::array<std::byte, 16> buffer{};
        const std::array<std::string, 1> source{"ok.txt"};
        Require(Take(read.Read(source, buffer)) == 4 && buffer[0] == std::byte{'s'},
                "Read did not return the source bytes");
        Require(!repo.Read(source, buffer) && !restore.Read(source, buffer),
                "Write-only authority allowed data reads");
        constexpr std::array data{std::byte{'N'}, std::byte{'T'}};
        Require(!read.PrepareNew(source, data), "Read-only source allowed a write");
        for (const auto* unsafe : {".", "..", "bad/name", "bad\\name", "x:alt", "NUL.txt",
                                   "COM1.txt", "name.", "name ", "C:relative", "\\\\host"})
        {
            const std::array<std::string, 1> path{unsafe};
            Require(!read.Read(path, buffer) && !repo.PrepareNew(path, data),
                    "An unsupported Windows name was admitted");
        }
        const std::array<std::string, 1> alias{"linked.txt"};
        const std::array<std::string, 2> readJunction{"junction", "outside.txt"};
        const std::array<std::string, 2> writeJunction{"junction", "unauthorized.txt"};
        Require(!read.Read(alias, buffer) && !read.Read(readJunction, buffer) &&
                    !repo.PrepareNew(writeJunction, data),
                "A linked file or junction crossed a grant boundary");

        const std::array<std::string, 2> nested{"nested", "new.txt"};
        auto result = Take(repo.PrepareNew(nested, data));
        Require(!std::filesystem::exists("repository/nested/new.txt"), "Staging published early");
        Require(result.Publish().HasValue() && std::filesystem::exists("repository/nested/new.txt"),
                "Repository staged publication failed");
        auto collision = Take(repo.PrepareNew(nested, data));
        const auto rejected = collision.Publish();
        Require(!rejected && rejected.GetError().Code() == ErrorCode::Conflict,
                "No-replacement publication did not reject collision");

        const std::array<std::string, 1> revokedPath{"revoked.txt"};
        auto worker = std::async(std::launch::async,
                                 [&]
                                 {
                                     return restore.PrepareNew(revokedPath, data);
                                 });
        auto revoked = Take(worker.get());
        auto wrongThread = std::async(std::launch::async,
                                      [&]
                                      {
                                          return revoked.Publish();
                                      });
        Require(!wrongThread.get(), "Worker published without owner authorization");
        Require(grants.Revoke(agent, {3}) && restore.Revocation().stop_requested() &&
                    !grants.Acquire(agent, {3}, Purpose::RestoreWrite),
                "Revocation failed to close admission");
        Require(!revoked.Publish() && !std::filesystem::exists("restore/revoked.txt"),
                "Revocation allowed a staged effect");

        const std::array<std::string, 1> retiredPath{"retired.txt"};
        auto retired = Take(repo.PrepareNew(retiredPath, data));
        Require(authority.Revoke(agent), "Could not retire the action principal");
        const auto reissued = Take(authority.Issue("fixture.agent", {}));
        Require(!grants.Acquire(reissued, {1}, Purpose::Read) &&
                    !grants.Acquire(agent, {1}, Purpose::Read) && !retired.Publish() &&
                    !std::filesystem::exists("repository/retired.txt"),
                "A revoked proof or reused principal name retained resource authority");

        auto closing = std::make_unique<LocalResourceGrants>(authority);
        Require(closing->Grant(reissued, {1}, Purpose::Read, Absolute("source")).HasValue() &&
                    closing->Grant(reissued, {2}, Purpose::RestoreWrite, Absolute("restore"))
                        .HasValue(),
                "Could not establish teardown fixture");
        auto first = Take(closing->Acquire(reissued, {1}, Purpose::Read));
        auto second = Take(closing->Acquire(reissued, {2}, Purpose::RestoreWrite));
        const std::array<std::string, 1> closingPath{"closing.txt"};
        auto staged = Take(second.PrepareNew(closingPath, data));
        bool closed = false;
        auto* table = closing.get();
        const std::stop_callback checkShutdown(
            first.Revocation(),
            [&]
            {
                closed = !table->Acquire(reissued, {2}, Purpose::RestoreWrite) &&
                         !table->Grant(reissued, {3}, Purpose::Read, Absolute("media")) &&
                         !staged.Publish();
            });
        closing.reset();
        Require(closed && !std::filesystem::exists("restore/closing.txt"),
                "A stop callback reopened admission or published during teardown");
    }
} // namespace

int main()
{
    try
    {
        Verify();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
