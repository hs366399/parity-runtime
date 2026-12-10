#ifndef PARITY_RESOURCES_LOCAL_RESOURCE_GRANTS_H
#define PARITY_RESOURCES_LOCAL_RESOURCE_GRANTS_H

#include <Parity/Actions/ActionAuthority.h>
#include <Parity/Files/RootedFiles.h>

#include <cstdint>
#include <thread>

namespace Parity
{
    enum class ResourcePurpose
    {
        Read,
        RepositoryWrite,
        RestoreWrite
    };

    struct ResourceId
    {
        std::uint64_t value;
        bool operator==(const ResourceId&) const noexcept = default;
    };

    namespace Detail
    {
        struct LocalGrant;
    }

    class ResourceRepositoryLock final
    {
    public:
        ResourceRepositoryLock(ResourceRepositoryLock&&) noexcept = default;

    private:
        friend class ResourceLease;
        ResourceRepositoryLock(std::shared_ptr<Detail::LocalGrant> grant, ReadFile file) noexcept;

        std::shared_ptr<Detail::LocalGrant> grant_;
        ReadFile file_;
    };

    class PreparedResourceWrite final
    {
    public:
        PreparedResourceWrite(PreparedResourceWrite&&) noexcept = default;
        // Consumes a publication attempt on the owner. Existing files are preserved.
        [[nodiscard]] Result<void> Publish(std::stop_token stop = {});
        // A streaming stage receives at most one 64 KiB chunk per call. Prepare it on one worker.
        [[nodiscard]] Result<void> Append(std::span<const std::byte> bytes,
                                          std::stop_token stop = {});
        [[nodiscard]] Result<void> Flush(std::stop_token stop = {});
        [[nodiscard]] Result<void> SetRestoreLastWrite(std::int64_t ticks,
                                                       std::stop_token stop = {});

    private:
        friend class ResourceLease;
        PreparedResourceWrite(std::shared_ptr<Detail::LocalGrant> grant,
                              RootedFiles::StagedFile file) noexcept;
        std::shared_ptr<Detail::LocalGrant> grant_;
        RootedFiles::StagedFile file_;
    };

    // Borrow scoped authority for one purpose. Move or copy an owned lease to a worker.
    // Only trusted application code supplies the vetted root-relative names.
    class ResourceLease final
    {
    public:
        [[nodiscard]] std::stop_token Revocation() const noexcept;
        [[nodiscard]] bool Active() const noexcept;
        [[nodiscard]] bool Allows(ResourcePurpose purpose) const noexcept;
        [[nodiscard]] bool Permits(ResourceId id, ResourcePurpose purpose) const noexcept;
        [[nodiscard]] bool SharesAuthority(const ResourceLease& other) const noexcept;
        [[nodiscard]] bool SharesRepository(const ResourceLease& other) const noexcept;
        // Operations for fixed local NTFS roots. RepositoryWrite allows inspection of its
        // catalog and objects. RestoreWrite does not authorize listing or reading.
        [[nodiscard]] Result<std::vector<FileEntry>>
        List(std::span<const std::string> path, std::size_t limit, std::stop_token stop = {}) const;
        [[nodiscard]] Result<FileReadInfo>
        Stream(std::span<const std::string> path,
               const Delegate<Result<void>(std::span<const std::byte>)>& consume,
               std::stop_token stop = {}) const;
        [[nodiscard]] Result<FileReadInfo> InspectRepositoryFile(std::span<const std::string> path,
                                                                 std::stop_token stop = {}) const;
        // The opaque lock pins the root and releases process ownership on destruction.
        [[nodiscard]] Result<ResourceRepositoryLock> LockRepository(std::string_view leaf,
                                                                    bool initialize) const;
        [[nodiscard]] Result<PreparedResourceWrite>
        BeginRepositoryFile(std::span<const std::string> path, std::stop_token stop = {}) const;
        [[nodiscard]] Result<void> CheckRestoreTarget(std::span<const std::string> path,
                                                      std::stop_token stop = {}) const;
        [[nodiscard]] Result<void> CreateRestoreDirectories(std::span<const std::string> path,
                                                            bool createLeaf,
                                                            std::stop_token stop = {}) const;
        [[nodiscard]] Result<PreparedResourceWrite>
        BeginRestoreFile(std::span<const std::string> path, std::stop_token stop = {}) const;
        // Reads one prefix, up to 64 KiB. Recheck authority before later external publication.
        [[nodiscard]] Result<std::size_t> Read(std::span<const std::string> path,
                                               std::span<std::byte> buffer,
                                               std::stop_token stop = {}) const;
        [[nodiscard]] Result<PreparedResourceWrite> PrepareNew(std::span<const std::string> path,
                                                               std::span<const std::byte> bytes,
                                                               std::stop_token stop = {}) const;

    private:
        friend class LocalResourceGrants;
        explicit ResourceLease(std::shared_ptr<Detail::LocalGrant> grant) noexcept;
        [[nodiscard]] Result<PreparedResourceWrite> BeginStream(std::span<const std::string> path,
                                                                ResourcePurpose purpose,
                                                                std::stop_token stop) const;
        std::shared_ptr<Detail::LocalGrant> grant_;
    };

    // Owner-thread policy. The session authority outlives this table. Register and revoke via
    // trusted local administration. Applications keep their transport Path exclusions enabled.
    class LocalResourceGrants final
    {
    public:
        explicit LocalResourceGrants(ActionAuthority& authority);
        ~LocalResourceGrants();
        LocalResourceGrants(const LocalResourceGrants&) = delete;
        LocalResourceGrants& operator=(const LocalResourceGrants&) = delete;

        [[nodiscard]] Result<void> Grant(const ActionPrincipal& principal, ResourceId id,
                                         ResourcePurpose purpose, std::string_view absoluteRoot);
        [[nodiscard]] Result<ResourceLease> Acquire(const ActionPrincipal& principal, ResourceId id,
                                                    ResourcePurpose purpose) const;
        [[nodiscard]] bool Revoke(const ActionPrincipal& principal, ResourceId id) noexcept;

    private:
        const std::thread::id owner_ = std::this_thread::get_id();
        ActionAuthority& authority_;
        std::stop_source closing_;
        std::vector<std::shared_ptr<Detail::LocalGrant>> grants_;
    };
} // namespace Parity

#endif
