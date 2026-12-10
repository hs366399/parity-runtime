#ifndef PARITY_FILES_ROOTED_FILES_H
#define PARITY_FILES_ROOTED_FILES_H

#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>
#include <Parity/Files/Export.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Parity
{
    class LocalResourceGrants;
    class ResourceLease;
    class PreparedResourceWrite;
    // An owning sequence of root-relative UTF-8 names.
    using FilePath = std::vector<std::string>;

    struct FileEntry
    {
        std::string name;
        bool directory = false;
    };

    struct FileReadInfo
    {
        std::uint64_t size = 0;
        std::int64_t lastWrite = 0;
        std::int64_t changeTime = 0;
        bool operator==(const FileReadInfo&) const noexcept = default;
    };

    // An opened regular file. One consumer uses its sequential read position.
    class ReadFile final
    {
    public:
        PARITY_FILES_API ReadFile(ReadFile&& other) noexcept;
        PARITY_FILES_API ReadFile& operator=(ReadFile&& other) noexcept;
        PARITY_FILES_API ~ReadFile();

        // Returns the bytes placed in destination. Zero denotes EOF for a nonempty destination.
        // Cancellation is checked before starting the synchronous read.
        [[nodiscard]] PARITY_FILES_API Result<std::size_t> Read(std::span<std::byte> destination,
                                                                std::stop_token stop = {});

    private:
        friend class RootedFiles;
        [[nodiscard]] PARITY_FILES_API Result<FileReadInfo> Inspect() const;
        explicit ReadFile(void* handle) noexcept : handle_(handle)
        {
        }

        void* handle_;
    };

    // Copies share a pinned root. Operations are synchronous and may run on independent workers.
    // Caller paths and returned names are relative to that root.
    class RootedFiles final
    {
    public:
        // Configures an absolute local Windows drive path in UTF-8.
        [[nodiscard]] static PARITY_FILES_API Result<RootedFiles>
        Open(std::string_view absoluteLocalRoot);

        // An empty path lists the root. Entries are returned in filesystem order.
        [[nodiscard]] PARITY_FILES_API Result<std::vector<FileEntry>>
        List(std::span<const std::string> path, std::stop_token stop = {}) const;

        [[nodiscard]] PARITY_FILES_API Result<ReadFile> OpenRead(std::span<const std::string> path,
                                                                 std::stop_token stop = {}) const;

    private:
        friend class LocalResourceGrants;
        friend class ResourceLease;
        friend class PreparedResourceWrite;
        struct Root;
        class StagedFile
        {
        public:
            PARITY_FILES_API StagedFile(StagedFile&&) noexcept;
            PARITY_FILES_API ~StagedFile();

        private:
            friend class RootedFiles;
            friend class PreparedResourceWrite;
            struct State;
            explicit StagedFile(std::unique_ptr<State> state) noexcept;
            [[nodiscard]] PARITY_FILES_API Result<void> Publish();
            [[nodiscard]] PARITY_FILES_API Result<void> Append(std::span<const std::byte> bytes);
            [[nodiscard]] PARITY_FILES_API Result<void> Flush();
            [[nodiscard]] PARITY_FILES_API Result<void> SetLastWrite(std::int64_t ticks);
            [[nodiscard]] PARITY_FILES_API bool IsStreaming() const noexcept;
            PARITY_FILES_API void Invalidate() noexcept;
            std::unique_ptr<State> state_;
        };

        [[nodiscard]] static Result<RootedFiles> OpenRoot(std::string_view absoluteLocalRoot,
                                                          bool forGrant, bool writable);
        [[nodiscard]] PARITY_FILES_API static Result<RootedFiles>
        OpenGrantRoot(std::string_view absoluteLocalRoot, bool writable);
        [[nodiscard]] PARITY_FILES_API bool Overlaps(const RootedFiles& other) const noexcept;
        [[nodiscard]] PARITY_FILES_API bool SameGrantRoot(const RootedFiles& other) const noexcept;
        [[nodiscard]] Result<ReadFile> OpenReadChecked(std::span<const std::string> path,
                                                       std::stop_token stop, bool singleLink) const;
        [[nodiscard]] PARITY_FILES_API Result<ReadFile>
        OpenGrantedRead(std::span<const std::string> path, std::stop_token stop) const;
        [[nodiscard]] PARITY_FILES_API Result<std::vector<FileEntry>>
        ListGranted(std::span<const std::string> path, std::size_t limit,
                    std::stop_token stop) const;
        [[nodiscard]] PARITY_FILES_API Result<ReadFile>
        LockGrantedRepository(std::string_view leaf, bool initialize) const;
        [[nodiscard]] PARITY_FILES_API Result<FileReadInfo>
        StreamGranted(std::span<const std::string> path,
                      const Delegate<Result<void>(ReadFile&)>& consume, std::stop_token stop) const;
        [[nodiscard]] PARITY_FILES_API Result<StagedFile>
        StageNew(std::span<const std::string> path, std::span<const std::byte> bytes,
                 std::stop_token revoked, const Delegate<bool()>& active) const;
        [[nodiscard]] PARITY_FILES_API Result<StagedFile>
        BeginStage(std::span<const std::string> path, std::stop_token revoked,
                   const Delegate<bool()>& active, bool durable) const;
        [[nodiscard]] PARITY_FILES_API Result<void>
        CheckRestoreTarget(std::span<const std::string> path, std::stop_token stop) const;
        [[nodiscard]] PARITY_FILES_API Result<void>
        CreateRestoreDirectories(std::span<const std::string> path, bool createLeaf,
                                 std::stop_token stop) const;
        explicit RootedFiles(std::shared_ptr<Root> pin) noexcept : pin_(std::move(pin))
        {
        }

        std::shared_ptr<Root> pin_;
    };
} // namespace Parity

#endif
