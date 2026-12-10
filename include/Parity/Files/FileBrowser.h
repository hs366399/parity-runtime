#ifndef PARITY_FILES_FILE_BROWSER_H
#define PARITY_FILES_FILE_BROWSER_H

#include <Parity/Files/RootedFiles.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

namespace Parity
{
    namespace Testing
    {
        struct FileBrowserAccess;
    }
    struct FileBrowserListing
    {
        FilePath directory;
        std::vector<FileEntry> entries;
    };

    struct FileBrowserSelection
    {
        std::vector<FilePath> paths;
    };

    using FileBrowserResult = std::variant<FileBrowserListing, FileBrowserSelection, Error>;
    enum class FileBrowserRequest : std::uint64_t
    {
        None,
    };

    // A session supports one active request and one replaceable pending request. Its
    // owner supplies a thread-safe wake callback, which may run on the worker.
    // The application owns the session and joins it at shutdown outside GUI dispatch.
    class FileBrowser final
    {
    public:
        PARITY_FILES_API explicit FileBrowser(RootedFiles files, std::function<void()> wake = {});
        PARITY_FILES_API ~FileBrowser();
        FileBrowser(const FileBrowser&) = delete;
        FileBrowser& operator=(const FileBrowser&) = delete;

        [[nodiscard]] PARITY_FILES_API FileBrowserRequest
        List(FilePath directory, std::vector<std::string> extensions = {});
        [[nodiscard]] PARITY_FILES_API FileBrowserRequest Validate(std::vector<FilePath> paths);
        PARITY_FILES_API void Cancel(FileBrowserRequest request) noexcept;
        // A superseded or cancelled request reports Cancelled. A pending request has no result.
        [[nodiscard]] PARITY_FILES_API std::optional<FileBrowserResult>
        Take(FileBrowserRequest request);

    private:
        friend struct Testing::FileBrowserAccess;
        PARITY_FILES_API
        FileBrowser(RootedFiles files, std::function<void()> wake,
                    std::function<std::optional<FileBrowserResult>(std::stop_token)> beforeIo);
        struct Session;
        std::unique_ptr<Session> session_;
    };
} // namespace Parity

#endif
