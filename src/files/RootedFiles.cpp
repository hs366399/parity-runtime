#include <Parity/Files/RootedFiles.h>

#if defined(_WIN32)
#include <Parity/Core/Detail/Utf8.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <winternl.h>
#endif

#include <utility>

namespace Parity
{
    namespace
    {
        template <typename T> Result<T> FileError(ErrorCode code)
        {
            return Result<T>::Failure(Error::Builtin(code));
        }

#if defined(_WIN32)
        struct CloseFile
        {
            void operator()(void* handle) const noexcept
            {
                (void)CloseHandle(handle);
            }
        };

        using Handle = std::unique_ptr<void, CloseFile>;

        constexpr std::size_t MaxNameUnits = 255;
        constexpr std::size_t MaxPathUnits = 32767;
        // Holding directory handles without delete sharing also pins their names during a walk.
        constexpr ULONG FileShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
        constexpr ACCESS_MASK DirectoryAccess = FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
        constexpr ACCESS_MASK ListAccess = DirectoryAccess | FILE_LIST_DIRECTORY;
        constexpr ACCESS_MASK FileAccess = FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE;

        class NativeFiles final
        {
        public:
            using SetInformation = NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);

            NativeFiles()
            {
                const auto module = GetModuleHandleW(L"ntdll.dll");
                if (module)
                {
                    open = std::bit_cast<decltype(open)>(GetProcAddress(module, "NtCreateFile"));
                    status = std::bit_cast<decltype(status)>(
                        GetProcAddress(module, "RtlNtStatusToDosError"));
                    set = std::bit_cast<SetInformation>(
                        GetProcAddress(module, "NtSetInformationFile"));
                }
            }

            decltype(&NtCreateFile) open = nullptr;
            decltype(&RtlNtStatusToDosError) status = nullptr;
            SetInformation set = nullptr;
        };

        struct NativeRenameInfo
        {
            BOOLEAN replace;
            HANDLE directory;
            ULONG nameBytes;
            WCHAR name[1];
        };

        ErrorCode FromWin32(DWORD error) noexcept
        {
            switch (error)
            {
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND:
            case ERROR_INVALID_NAME:
            case ERROR_DIRECTORY:
            case ERROR_CANT_ACCESS_FILE:
            case ERROR_STOPPED_ON_SYMLINK:
                return ErrorCode::NotFound;
            case ERROR_ACCESS_DENIED:
                return ErrorCode::PermissionDenied;
            case ERROR_ALREADY_EXISTS:
            case ERROR_FILE_EXISTS:
                return ErrorCode::Conflict;
            case ERROR_NOT_READY:
            case ERROR_INVALID_DRIVE:
            case ERROR_DEVICE_NOT_CONNECTED:
            case ERROR_SHARING_VIOLATION:
            case ERROR_LOCK_VIOLATION:
                return ErrorCode::Unavailable;
            default:
                return ErrorCode::IoError;
            }
        }

        bool SameName(std::wstring_view left, std::wstring_view right) noexcept
        {
            return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                        static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
        }

        bool ReservedName(std::wstring_view name) noexcept
        {
            auto stem = name.substr(0, name.find(L'.'));
            while (!stem.empty() && stem.back() == L' ')
            {
                stem.remove_suffix(1);
            }
            if (stem.empty())
            {
                return false;
            }
            constexpr std::array<std::wstring_view, 6> reserved{L"CON", L"PRN",    L"AUX",
                                                                L"NUL", L"CONIN$", L"CONOUT$"};
            if (std::ranges::any_of(reserved,
                                    [&](auto candidate)
                                    {
                                        return SameName(stem, candidate);
                                    }))
            {
                return true;
            }
            if (stem.size() != 4 ||
                (!SameName(stem.substr(0, 3), L"COM") && !SameName(stem.substr(0, 3), L"LPT")))
            {
                return false;
            }
            const auto digit = stem.back();
            return (digit >= L'0' && digit <= L'9') || digit == L'\u00b9' || digit == L'\u00b2' ||
                   digit == L'\u00b3';
        }

        bool SafeName(std::wstring_view name) noexcept
        {
            return !name.empty() && name.size() <= MaxNameUnits && name.back() != L'.' &&
                   name.back() != L' ' &&
                   !std::ranges::any_of(name,
                                        [](wchar_t unit)
                                        {
                                            return unit < L' ' ||
                                                   std::wstring_view(L"/\\:<>\"?*|").find(unit) !=
                                                       std::wstring_view::npos;
                                        }) &&
                   !ReservedName(name);
        }

        Result<std::wstring> DecodeName(std::string_view name)
        {
            if (name.empty() || name.size() > MaxNameUnits * 3 || !Detail::IsValidUtf8(name))
            {
                return FileError<std::wstring>(ErrorCode::InvalidArguments);
            }
            std::array<wchar_t, MaxNameUnits> units;
            const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                                    static_cast<int>(name.size()), units.data(),
                                                    static_cast<int>(units.size()));
            if (length == 0 || !SafeName({units.data(), static_cast<std::size_t>(length)}))
            {
                return FileError<std::wstring>(ErrorCode::InvalidArguments);
            }
            return Result<std::wstring>::Success(units.data(), static_cast<std::size_t>(length));
        }

        std::string EncodeName(std::wstring_view name)
        {
            if (!SafeName(name))
            {
                return {};
            }
            std::array<char, MaxNameUnits * 3> bytes;
            const auto length = WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
                bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
            return {bytes.data(), static_cast<std::size_t>(length)};
        }

        Result<std::wstring> DriveDevice(char drive)
        {
            char upper = drive;
            if (drive >= 'a' && drive <= 'z')
            {
                upper = static_cast<char>(drive - 'a' + 'A');
            }
            const wchar_t name[]{static_cast<wchar_t>(upper), L':', L'\0'};
            // QueryDosDevice returns the current native mapping first. Accept only a direct
            // local volume device, then open that mapping so drive-alias changes cannot redirect
            // it.
            std::array<wchar_t, 4096> mapping;
            if (QueryDosDeviceW(name, mapping.data(), static_cast<DWORD>(mapping.size())) == 0)
            {
                return FileError<std::wstring>(FromWin32(GetLastError()));
            }
            const std::wstring_view device(mapping.data());
            constexpr std::wstring_view prefix = L"\\Device\\HarddiskVolume";
            if (!device.starts_with(prefix) || device.size() == prefix.size() ||
                !std::ranges::all_of(device.substr(prefix.size()),
                                     [](wchar_t unit)
                                     {
                                         return unit >= L'0' && unit <= L'9';
                                     }))
            {
                return FileError<std::wstring>(ErrorCode::Unavailable);
            }
            std::wstring root(device);
            root += L'\\';
            return Result<std::wstring>::Success(std::move(root));
        }

        Result<void> CheckType(HANDLE handle, bool directory)
        {
            if (GetFileType(handle) != FILE_TYPE_DISK)
            {
                return FileError<void>(ErrorCode::NotFound);
            }
            FILE_ATTRIBUTE_TAG_INFO info{};
            if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)))
            {
                return FileError<void>(FromWin32(GetLastError()));
            }
            if ((info.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) !=
                    0 ||
                ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory)
            {
                return FileError<void>(ErrorCode::NotFound);
            }
            return Result<void>::Success();
        }

        bool MatchesOpenedName(HANDLE handle, std::wstring_view expected)
        {
            constexpr DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_NONE;
            std::array<wchar_t, 512> local;
            auto length = GetFinalPathNameByHandleW(handle, local.data(),
                                                    static_cast<DWORD>(local.size()), flags);
            std::wstring expanded;
            auto* name = local.data();
            if (length >= local.size() && length <= MaxPathUnits + 1)
            {
                expanded.resize(length);
                length = GetFinalPathNameByHandleW(handle, expanded.data(),
                                                   static_cast<DWORD>(expanded.size()), flags);
                if (length >= expanded.size())
                {
                    return false;
                }
                name = expanded.data();
            }
            else if (length >= local.size())
            {
                return false;
            }
            const std::wstring_view full(name, length);
            const auto split = full.rfind(L'\\');
            return split != full.npos && SameName(full.substr(split + 1), expected);
        }

        Result<Handle> OpenRaw(HANDLE parent, std::wstring_view name, std::optional<bool> directory,
                               ACCESS_MASK access, ULONG disposition, ULONG share,
                               bool lock = false, bool strictMissing = false)
        {
            static const NativeFiles api;
            if (!api.open || !api.status)
            {
                return FileError<Handle>(ErrorCode::Unavailable);
            }
            const auto length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
            UNICODE_STRING nativeName{length, length, const_cast<wchar_t*>(name.data())};
            OBJECT_ATTRIBUTES attributes{};
            InitializeObjectAttributes(&attributes, &nativeName,
                                       OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, parent, nullptr);
            IO_STATUS_BLOCK io{};
            HANDLE handle = nullptr;
            const auto result = api.open(&handle, access, &attributes, &io, nullptr,
                                         FILE_ATTRIBUTE_NORMAL, share, disposition,
                                         FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT |
                                             (!directory   ? 0
                                              : *directory ? FILE_DIRECTORY_FILE
                                                           : FILE_NON_DIRECTORY_FILE),
                                         nullptr, 0);
            if (result < 0)
            {
                const auto error = api.status(result);
                const auto mapped = FromWin32(error);
                if ((lock && error == ERROR_SHARING_VIOLATION) ||
                    (strictMissing && mapped == ErrorCode::NotFound &&
                     error != ERROR_FILE_NOT_FOUND))
                {
                    return FileError<Handle>(ErrorCode::Conflict);
                }
                return FileError<Handle>(mapped);
            }
            return Result<Handle>::Success(Handle(handle));
        }

        Result<Handle> OpenNative(HANDLE parent, std::wstring_view name, bool directory,
                                  ACCESS_MASK access, ULONG share = FileShare)
        {
            auto opened = OpenRaw(parent, name, directory, access, FILE_OPEN, share);
            if (!opened)
            {
                return opened;
            }
            const auto checked = CheckType(opened.Value().get(), directory);
            if (const auto* error = checked.TryError())
            {
                return Result<Handle>::Failure(*error);
            }
            if (parent && !MatchesOpenedName(opened.Value().get(), name))
            {
                return FileError<Handle>(ErrorCode::NotFound);
            }
            return opened;
        }

        bool HasSingleLink(HANDLE handle) noexcept
        {
            FILE_STANDARD_INFO standard{};
            return GetFileInformationByHandleEx(handle, FileStandardInfo, &standard,
                                                sizeof(standard)) &&
                   standard.NumberOfLinks == 1 && !standard.DeletePending;
        }

        bool StandardCaseLookup(HANDLE directory) noexcept
        {
            FILE_CASE_SENSITIVE_INFO info{};
            return GetFileInformationByHandleEx(directory, FileCaseSensitiveInfo, &info,
                                                sizeof(info)) &&
                   info.Flags == 0;
        }

        Result<FILE_ID_INFO> FileId(HANDLE handle)
        {
            FILE_ID_INFO id{};
            return GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))
                       ? Result<FILE_ID_INFO>::Success(id)
                       : FileError<FILE_ID_INFO>(ErrorCode::Unavailable);
        }

        bool SameFile(const FILE_ID_INFO& left, const FILE_ID_INFO& right) noexcept
        {
            return left.VolumeSerialNumber == right.VolumeSerialNumber &&
                   std::ranges::equal(left.FileId.Identifier, right.FileId.Identifier);
        }

        using NativePath = std::vector<std::wstring>;

        Result<void> AppendName(NativePath& path, std::size_t& units, std::string_view name)
        {
            auto decoded = DecodeName(name);
            if (const auto* error = decoded.TryError())
            {
                return Result<void>::Failure(*error);
            }
            const auto consumed = decoded.Value().size() + 1;
            if (consumed > MaxPathUnits - units)
            {
                return FileError<void>(ErrorCode::InvalidArguments);
            }
            units += consumed;
            path.push_back(std::move(decoded).TakeValue());
            return Result<void>::Success();
        }

        Result<NativePath> DecodePath(std::span<const std::string> path, std::stop_token stop)
        {
            NativePath native;
            std::size_t units = 0;
            for (const auto& name : path)
            {
                if (stop.stop_requested())
                {
                    return FileError<NativePath>(ErrorCode::Cancelled);
                }
                const auto decoded = AppendName(native, units, name);
                if (const auto* error = decoded.TryError())
                {
                    return Result<NativePath>::Failure(*error);
                }
            }
            return Result<NativePath>::Success(std::move(native));
        }

        using OpenPath = std::vector<Handle>;

        Result<OpenPath> Walk(HANDLE root, const NativePath& path, bool directory,
                              ACCESS_MASK access, std::stop_token stop, bool strictCase = false,
                              ULONG leafShare = FileShare)
        {
            OpenPath handles;
            handles.reserve(path.size());
            for (std::size_t index = 0; index < path.size(); ++index)
            {
                if (stop.stop_requested())
                {
                    return FileError<OpenPath>(ErrorCode::Cancelled);
                }
                const bool last = index + 1 == path.size();
                if (strictCase && !StandardCaseLookup(root))
                {
                    return FileError<OpenPath>(ErrorCode::Unavailable);
                }
                auto opened =
                    OpenNative(root, path[index], directory || !last,
                               last ? access : DirectoryAccess, last ? leafShare : FileShare);
                if (const auto* error = opened.TryError())
                {
                    return Result<OpenPath>::Failure(*error);
                }
                handles.push_back(std::move(opened).TakeValue());
                root = handles.back().get();
            }
            if (stop.stop_requested())
            {
                return FileError<OpenPath>(ErrorCode::Cancelled);
            }
            return Result<OpenPath>::Success(std::move(handles));
        }

        Result<void> ReadDirectoryBatch(std::span<const std::byte> bytes,
                                        std::vector<FileEntry>& entries, std::stop_token stop,
                                        std::optional<std::size_t> limit)
        {
            constexpr auto nameOffset = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
            for (;;)
            {
                if (stop.stop_requested())
                {
                    return FileError<void>(ErrorCode::Cancelled);
                }
                if (bytes.size() < nameOffset)
                {
                    return FileError<void>(ErrorCode::IoError);
                }
                const auto& record = *reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(bytes.data());
                const auto next = record.NextEntryOffset;
                const auto recordSize = next == 0 ? bytes.size() : next;
                if (recordSize < nameOffset || recordSize > bytes.size() ||
                    next % alignof(FILE_ID_BOTH_DIR_INFO) != 0 ||
                    record.FileNameLength % sizeof(wchar_t) != 0 ||
                    record.FileNameLength > recordSize - nameOffset)
                {
                    return FileError<void>(ErrorCode::IoError);
                }
                const auto* name = reinterpret_cast<const wchar_t*>(bytes.data() + nameOffset);
                const std::wstring_view leaf(name, record.FileNameLength / sizeof(wchar_t));
                const bool supported = (record.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT |
                                                                 FILE_ATTRIBUTE_DEVICE)) == 0;
                if (leaf != L"." && leaf != L"..")
                {
                    auto encoded = supported ? EncodeName(leaf) : std::string{};
                    if (limit && (encoded.empty() || entries.size() == *limit))
                    {
                        return FileError<void>(ErrorCode::Unavailable);
                    }
                    if (!encoded.empty())
                    {
                        entries.push_back({std::move(encoded), (record.FileAttributes &
                                                                FILE_ATTRIBUTE_DIRECTORY) != 0});
                    }
                }
                if (next == 0)
                {
                    return Result<void>::Success();
                }
                bytes = bytes.subspan(next);
            }
        }

        Result<std::vector<FileEntry>> Enumerate(HANDLE directory, std::stop_token stop,
                                                 std::optional<std::size_t> limit = {})
        {
            using Out = Result<std::vector<FileEntry>>;
            alignas(FILE_ID_BOTH_DIR_INFO) std::array<std::byte, 32 * 1024> buffer;
            auto query = FileIdBothDirectoryRestartInfo;
            std::vector<FileEntry> entries;
            while (!stop.stop_requested())
            {
                if (!GetFileInformationByHandleEx(directory, query, buffer.data(),
                                                  static_cast<DWORD>(buffer.size())))
                {
                    const auto error = GetLastError();
                    if (stop.stop_requested())
                    {
                        return FileError<std::vector<FileEntry>>(ErrorCode::Cancelled);
                    }
                    return error == ERROR_NO_MORE_FILES
                               ? Out::Success(std::move(entries))
                               : FileError<std::vector<FileEntry>>(FromWin32(error));
                }
                const auto read = ReadDirectoryBatch(buffer, entries, stop, limit);
                if (const auto* error = read.TryError())
                {
                    return Out::Failure(*error);
                }
                query = FileIdBothDirectoryInfo;
            }
            return FileError<std::vector<FileEntry>>(ErrorCode::Cancelled);
        }
#endif
    } // namespace

#if defined(_WIN32)
    struct RootedFiles::Root
    {
        explicit Root(Handle opened) noexcept : handle(std::move(opened))
        {
        }

        Handle handle;
        // Granted roots retain their complete ancestry and physical file identifiers.
        OpenPath ancestors;
        std::vector<FILE_ID_INFO> ids;
        bool fixedVolume = false;
        // Windows stores the directory cursor on this handle. Each enumeration restarts it.
        std::mutex enumeration;
    };
#endif

    struct RootedFiles::StagedFile::State
    {
#if defined(_WIN32)
        ~State()
        {
            if (file && !published)
            {
                FILE_DISPOSITION_INFO remove{TRUE};
                (void)SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove,
                                                 sizeof(remove));
            }
        }

        std::shared_ptr<Root> root;
        OpenPath parents;
        Handle file;
        std::wstring target;
        bool published = false;
        bool durable = false;
        bool flushed = false;
        bool failed = false;

        HANDLE Parent() const noexcept
        {
            return parents.empty() ? root->handle.get() : parents.back().get();
        }
#endif
    };

    RootedFiles::StagedFile::StagedFile(std::unique_ptr<State> state) noexcept
        : state_(std::move(state))
    {
    }

    RootedFiles::StagedFile::StagedFile(StagedFile&&) noexcept = default;
    RootedFiles::StagedFile::~StagedFile() = default;

    Result<void> RootedFiles::StagedFile::Append(std::span<const std::byte> bytes)
    {
#if defined(_WIN32)
        if (!state_ || !state_->file || state_->failed || bytes.size() > 64 * 1024)
        {
            return FileError<void>(ErrorCode::InvalidArguments);
        }
        state_->flushed = false;
        while (!bytes.empty())
        {
            const auto count = static_cast<DWORD>(bytes.size());
            DWORD written = 0;
            if (!::WriteFile(state_->file.get(), bytes.data(), count, &written, nullptr))
            {
                return FileError<void>(FromWin32(GetLastError()));
            }
            if (written == 0 || written > count)
            {
                return FileError<void>(ErrorCode::IoError);
            }
            bytes = bytes.subspan(written);
        }
        return Result<void>::Success();
#else
        (void)bytes;
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }

    Result<void> RootedFiles::StagedFile::Flush()
    {
#if defined(_WIN32)
        if (!state_ || !state_->file || state_->failed)
        {
            return FileError<void>(ErrorCode::InvalidArguments);
        }
        state_->flushed = FlushFileBuffers(state_->file.get()) != 0;
        return state_->flushed ? Result<void>::Success()
                               : FileError<void>(FromWin32(GetLastError()));
#else
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }

    Result<void> RootedFiles::StagedFile::SetLastWrite(std::int64_t ticks)
    {
#if defined(_WIN32)
        if (!state_ || !state_->file || state_->failed || ticks <= 0)
        {
            return FileError<void>(ErrorCode::InvalidArguments);
        }
        state_->flushed = false;
        const auto bits = static_cast<std::uint64_t>(ticks);
        const FILETIME time{static_cast<DWORD>(bits), static_cast<DWORD>(bits >> 32)};
        return SetFileTime(state_->file.get(), nullptr, nullptr, &time)
                   ? Result<void>::Success()
                   : FileError<void>(FromWin32(GetLastError()));
#else
        (void)ticks;
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }

    bool RootedFiles::StagedFile::IsStreaming() const noexcept
    {
#if defined(_WIN32)
        return state_ && state_->durable;
#else
        return false;
#endif
    }

    void RootedFiles::StagedFile::Invalidate() noexcept
    {
#if defined(_WIN32)
        if (state_)
        {
            state_->failed = true;
        }
#endif
    }

    Result<void> RootedFiles::StagedFile::Publish()
    {
#if defined(_WIN32)
        if (!state_ || state_->published || !HasSingleLink(state_->file.get()) ||
            !StandardCaseLookup(state_->Parent()))
        {
            return FileError<void>(ErrorCode::Unavailable);
        }
        if (state_->failed || (state_->durable && !state_->flushed))
        {
            return FileError<void>(ErrorCode::Conflict);
        }
        static const NativeFiles api;
        if (!api.set || !api.status)
        {
            return FileError<void>(ErrorCode::Unavailable);
        }
        constexpr auto offset = offsetof(NativeRenameInfo, name);
        alignas(NativeRenameInfo)
            std::array<std::byte, sizeof(NativeRenameInfo) + MaxNameUnits * sizeof(wchar_t)>
                buffer{};
        auto* rename = ::new (buffer.data()) NativeRenameInfo{};
        const auto nameBytes = state_->target.size() * sizeof(wchar_t);
        // FileRenameInformation with a simple name and null RootDirectory renames within
        // the existing file handle's directory. No Win32 pathname conversion occurs.
        constexpr ULONG fileRenameInformation = 10;
        rename->nameBytes = static_cast<ULONG>(nameBytes);
        std::memcpy(buffer.data() + offset, state_->target.data(), nameBytes);
        IO_STATUS_BLOCK io{};
        const auto result = api.set(state_->file.get(), &io, rename,
                                    static_cast<ULONG>(sizeof(NativeRenameInfo) + nameBytes),
                                    fileRenameInformation);
        if (result < 0)
        {
            return FileError<void>(FromWin32(api.status(result)));
        }
        state_->published = true;
        state_->file.reset();
        return Result<void>::Success();
#else
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }

    ReadFile::ReadFile(ReadFile&& other) noexcept : handle_(std::exchange(other.handle_, nullptr))
    {
    }

    ReadFile& ReadFile::operator=(ReadFile&& other) noexcept
    {
        if (this != &other)
        {
#if defined(_WIN32)
            if (handle_)
            {
                CloseFile{}(handle_);
            }
#endif
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    ReadFile::~ReadFile()
    {
#if defined(_WIN32)
        if (handle_)
        {
            CloseFile{}(handle_);
        }
#endif
    }

    Result<std::size_t> ReadFile::Read(std::span<std::byte> destination, std::stop_token stop)
    {
        if (stop.stop_requested())
        {
            return FileError<std::size_t>(ErrorCode::Cancelled);
        }
#if defined(_WIN32)
        if (!handle_)
        {
            return FileError<std::size_t>(ErrorCode::Unavailable);
        }
        if (destination.empty())
        {
            return Result<std::size_t>::Success(0);
        }
        const auto size = (std::min)(destination.size(),
                                     static_cast<std::size_t>((std::numeric_limits<DWORD>::max)()));
        DWORD read = 0;
        if (!::ReadFile(handle_, destination.data(), static_cast<DWORD>(size), &read, nullptr))
        {
            const auto error = GetLastError();
            if (error != ERROR_HANDLE_EOF)
            {
                return FileError<std::size_t>(FromWin32(error));
            }
        }
        return Result<std::size_t>::Success(read);
#else
        (void)destination;
        return FileError<std::size_t>(ErrorCode::Unavailable);
#endif
    }

    Result<RootedFiles> RootedFiles::Open(std::string_view absoluteLocalRoot)
    {
        return OpenRoot(absoluteLocalRoot, false, false);
    }

    Result<RootedFiles> RootedFiles::OpenGrantRoot(std::string_view absoluteLocalRoot,
                                                   bool writable)
    {
        return OpenRoot(absoluteLocalRoot, true, writable);
    }

    Result<RootedFiles> RootedFiles::OpenRoot(std::string_view absoluteLocalRoot, bool forGrant,
                                              bool writable)
    {
#if defined(_WIN32)
        using Out = Result<RootedFiles>;
        const auto drive = absoluteLocalRoot.empty() ? '\0' : absoluteLocalRoot.front();
        const bool letter = (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
        if (!letter || absoluteLocalRoot.size() < 3 || absoluteLocalRoot[1] != ':' ||
            absoluteLocalRoot[2] != '\\')
        {
            return FileError<RootedFiles>(ErrorCode::InvalidArguments);
        }
        return Detail::GuardResult(
            [&]() -> Out
            {
                NativePath path;
                std::size_t units = 3;
                auto remaining = absoluteLocalRoot.substr(3);
                while (!remaining.empty())
                {
                    const auto separator = remaining.find('\\');
                    const auto appended = AppendName(path, units, remaining.substr(0, separator));
                    if (const auto* error = appended.TryError())
                    {
                        return Out::Failure(*error);
                    }
                    remaining = separator == remaining.npos ? std::string_view{}
                                                            : remaining.substr(separator + 1);
                }
                auto device = DriveDevice(drive);
                if (const auto* error = device.TryError())
                {
                    return Out::Failure(*error);
                }
                auto volume = OpenNative(nullptr, device.Value(), true,
                                         path.empty() ? ListAccess : DirectoryAccess);
                if (const auto* error = volume.TryError())
                {
                    return Out::Failure(*error);
                }
                if (forGrant)
                {
                    wchar_t filesystem[16]{};
                    if (path.empty() ||
                        !GetVolumeInformationByHandleW(volume.Value().get(), nullptr, 0, nullptr,
                                                       nullptr, nullptr, filesystem,
                                                       static_cast<DWORD>(std::size(filesystem))) ||
                        std::wstring_view(filesystem) != L"NTFS")
                    {
                        return FileError<RootedFiles>(ErrorCode::Unavailable);
                    }
                }
                const ACCESS_MASK rootAccess = writable ? ListAccess | FILE_ADD_FILE : ListAccess;
                auto walked = Walk(volume.Value().get(), path, true, rootAccess, {}, forGrant);
                if (const auto* error = walked.TryError())
                {
                    return Out::Failure(*error);
                }
                auto& leaf = path.empty() ? volume.Value() : walked.Value().back();
                if (forGrant && !StandardCaseLookup(leaf.get()))
                {
                    return FileError<RootedFiles>(ErrorCode::Unavailable);
                }
                auto root = std::make_shared<Root>(std::move(leaf));
                if (forGrant)
                {
                    auto ancestry = std::move(walked).TakeValue();
                    const wchar_t driveRoot[]{static_cast<wchar_t>(drive), L':', L'\\', L'\0'};
                    root->fixedVolume = GetDriveTypeW(driveRoot) == DRIVE_FIXED;
                    ancestry.pop_back();
                    ancestry.insert(ancestry.begin(), std::move(volume).TakeValue());
                    root->ids.reserve(ancestry.size() + 1);
                    for (const auto& parent : ancestry)
                    {
                        const auto id = FileId(parent.get());
                        if (!id)
                        {
                            return Out::Failure(id.GetError());
                        }
                        root->ids.push_back(id.Value());
                    }
                    const auto id = FileId(root->handle.get());
                    if (!id)
                    {
                        return Out::Failure(id.GetError());
                    }
                    root->ids.push_back(id.Value());
                    root->ancestors = std::move(ancestry);
                }
                return Out::Success(RootedFiles(std::move(root)));
            });
#else
        (void)absoluteLocalRoot;
        (void)forGrant;
        (void)writable;
        return FileError<RootedFiles>(ErrorCode::Unavailable);
#endif
    }

    bool RootedFiles::Overlaps(const RootedFiles& other) const noexcept
    {
#if defined(_WIN32)
        if (!pin_ || !other.pin_ || pin_->ids.empty() || other.pin_->ids.empty())
        {
            return true;
        }
        const auto contains = [](const auto& ancestors, const auto& leaf)
        {
            return std::ranges::any_of(ancestors,
                                       [&](const auto& id)
                                       {
                                           return SameFile(id, leaf);
                                       });
        };
        return contains(pin_->ids, other.pin_->ids.back()) ||
               contains(other.pin_->ids, pin_->ids.back());
#else
        (void)other;
        return true;
#endif
    }

    bool RootedFiles::SameGrantRoot(const RootedFiles& other) const noexcept
    {
#if defined(_WIN32)
        return pin_ && other.pin_ && !pin_->ids.empty() && !other.pin_->ids.empty() &&
               SameFile(pin_->ids.back(), other.pin_->ids.back());
#else
        (void)other;
        return false;
#endif
    }

    Result<std::vector<FileEntry>> RootedFiles::List(std::span<const std::string> path,
                                                     std::stop_token stop) const
    {
        if (stop.stop_requested())
        {
            return FileError<std::vector<FileEntry>>(ErrorCode::Cancelled);
        }
#if defined(_WIN32)
        using Out = Result<std::vector<FileEntry>>;
        if (!pin_)
        {
            return FileError<std::vector<FileEntry>>(ErrorCode::Unavailable);
        }
        return Detail::GuardResult(
            [&]() -> Out
            {
                auto native = DecodePath(path, stop);
                if (const auto* error = native.TryError())
                {
                    return Out::Failure(*error);
                }
                if (native.Value().empty())
                {
                    const std::scoped_lock lock(pin_->enumeration);
                    const auto checked = CheckType(pin_->handle.get(), true);
                    return checked ? Enumerate(pin_->handle.get(), stop)
                                   : Out::Failure(*checked.TryError());
                }
                auto walked = Walk(pin_->handle.get(), native.Value(), true, ListAccess, stop);
                if (const auto* error = walked.TryError())
                {
                    return Out::Failure(*error);
                }
                return Enumerate(walked.Value().back().get(), stop);
            });
#else
        (void)path;
        return FileError<std::vector<FileEntry>>(ErrorCode::Unavailable);
#endif
    }

    Result<ReadFile> RootedFiles::OpenRead(std::span<const std::string> path,
                                           std::stop_token stop) const
    {
        return OpenReadChecked(path, stop, false);
    }

    Result<std::vector<FileEntry>> RootedFiles::ListGranted(std::span<const std::string> path,
                                                            std::size_t limit,
                                                            std::stop_token stop) const
    {
        using Out = Result<std::vector<FileEntry>>;
#if defined(_WIN32)
        if (!pin_->fixedVolume)
        {
            return FileError<std::vector<FileEntry>>(ErrorCode::Unavailable);
        }
        return Detail::GuardResult(
            [&]() -> Out
            {
                auto native = DecodePath(path, stop);
                if (!native)
                {
                    return Out::Failure(native.GetError());
                }
                auto walked =
                    Walk(pin_->handle.get(), native.Value(), true, ListAccess, stop, true);
                if (!walked)
                {
                    return Out::Failure(walked.GetError());
                }
                const auto directory = walked->empty() ? pin_->handle.get() : walked->back().get();
                if (!StandardCaseLookup(directory))
                {
                    return FileError<std::vector<FileEntry>>(ErrorCode::Unavailable);
                }
                const std::scoped_lock lock(pin_->enumeration);
                return Enumerate(directory, stop, limit);
            });
#else
        (void)path;
        (void)limit;
        (void)stop;
        return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
#endif
    }

    Result<ReadFile> RootedFiles::LockGrantedRepository(std::string_view leaf,
                                                        bool initialize) const
    {
#if defined(_WIN32)
        if (!pin_->fixedVolume || !StandardCaseLookup(pin_->handle.get()))
        {
            return FileError<ReadFile>(ErrorCode::Unavailable);
        }
        const auto name = DecodeName(leaf);
        if (!name)
        {
            return Result<ReadFile>::Failure(name.GetError());
        }
        auto file = OpenRaw(pin_->handle.get(), name.Value(), false, FileAccess,
                            initialize ? FILE_OPEN_IF : FILE_OPEN, 0, true);
        if (!file)
        {
            return Result<ReadFile>::Failure(file.GetError());
        }
        if (!CheckType(file->get(), false) || !HasSingleLink(file->get()) ||
            !MatchesOpenedName(file->get(), name.Value()))
        {
            return FileError<ReadFile>(ErrorCode::Unavailable);
        }
        return Result<ReadFile>::Success(ReadFile(file->release()));
#else
        (void)leaf;
        (void)initialize;
        return FileError<ReadFile>(ErrorCode::Unavailable);
#endif
    }

    Result<FileReadInfo> ReadFile::Inspect() const
    {
#if defined(_WIN32)
        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        if (!handle_ ||
            !GetFileInformationByHandleEx(handle_, FileBasicInfo, &basic, sizeof(basic)) ||
            !GetFileInformationByHandleEx(handle_, FileStandardInfo, &standard, sizeof(standard)))
        {
            return FileError<FileReadInfo>(ErrorCode::IoError);
        }
        if (standard.NumberOfLinks != 1 || standard.DeletePending ||
            standard.EndOfFile.QuadPart < 0)
        {
            return FileError<FileReadInfo>(ErrorCode::NotFound);
        }
        return Result<FileReadInfo>::Success(
            FileReadInfo{static_cast<std::uint64_t>(standard.EndOfFile.QuadPart),
                         basic.LastWriteTime.QuadPart, basic.ChangeTime.QuadPart});
#else
        return FileError<FileReadInfo>(ErrorCode::Unavailable);
#endif
    }

    Result<FileReadInfo>
    RootedFiles::StreamGranted(std::span<const std::string> path,
                               const Delegate<Result<void>(ReadFile&)>& consume,
                               std::stop_token stop) const
    {
#if defined(_WIN32)
        if (!pin_->fixedVolume)
        {
            return FileError<FileReadInfo>(ErrorCode::Unavailable);
        }
        if (path.empty())
        {
            return FileError<FileReadInfo>(ErrorCode::InvalidArguments);
        }
        return Detail::GuardResult(
            [&]() -> Result<FileReadInfo>
            {
                auto native = DecodePath(path, stop);
                if (!native)
                {
                    return Result<FileReadInfo>::Failure(native.GetError());
                }
                auto walked = Walk(pin_->handle.get(), native.Value(), false, FileAccess, stop,
                                   true, FILE_SHARE_READ);
                if (!walked)
                {
                    return Result<FileReadInfo>::Failure(walked.GetError());
                }
                ReadFile file(walked->back().release());
                const auto before = file.Inspect();
                if (!before)
                {
                    return before;
                }
                const auto read = consume(file);
                if (!read)
                {
                    return Result<FileReadInfo>::Failure(read.GetError());
                }
                const auto after = file.Inspect();
                return after && after.Value() != before.Value()
                           ? FileError<FileReadInfo>(ErrorCode::Conflict)
                           : after;
            });
#else
        (void)path;
        (void)consume;
        (void)stop;
        return FileError<FileReadInfo>(ErrorCode::Unavailable);
#endif
    }

    Result<ReadFile> RootedFiles::OpenGrantedRead(std::span<const std::string> path,
                                                  std::stop_token stop) const
    {
        return OpenReadChecked(path, stop, true);
    }

    Result<ReadFile> RootedFiles::OpenReadChecked(std::span<const std::string> path,
                                                  std::stop_token stop, bool singleLink) const
    {
        if (stop.stop_requested())
        {
            return FileError<ReadFile>(ErrorCode::Cancelled);
        }
#if defined(_WIN32)
        if (!pin_ || path.empty())
        {
            return FileError<ReadFile>(pin_ ? ErrorCode::InvalidArguments : ErrorCode::Unavailable);
        }
        return Detail::GuardResult(
            [&]() -> Result<ReadFile>
            {
                auto native = DecodePath(path, stop);
                if (const auto* error = native.TryError())
                {
                    return Result<ReadFile>::Failure(*error);
                }
                auto walked =
                    Walk(pin_->handle.get(), native.Value(), false, FileAccess, stop, singleLink);
                if (const auto* error = walked.TryError())
                {
                    return Result<ReadFile>::Failure(*error);
                }
                auto& file = walked.Value().back();
                if (singleLink && !HasSingleLink(file.get()))
                {
                    return FileError<ReadFile>(ErrorCode::NotFound);
                }
                return Result<ReadFile>::Success(ReadFile(file.release()));
            });
#else
        (void)path;
        (void)singleLink;
        return FileError<ReadFile>(ErrorCode::Unavailable);
#endif
    }

    Result<RootedFiles::StagedFile> RootedFiles::StageNew(std::span<const std::string> path,
                                                          std::span<const std::byte> bytes,
                                                          std::stop_token revoked,
                                                          const Delegate<bool()>& active) const
    {
        if (!active())
        {
            return FileError<StagedFile>(ErrorCode::Cancelled);
        }
        auto stage = BeginStage(path, revoked, active, false);
        if (!stage)
        {
            return stage;
        }
        constexpr std::size_t chunk = 64 * 1024;
        while (!bytes.empty() && active())
        {
            const auto count = (std::min)(bytes.size(), chunk);
            const auto written = stage->Append(bytes.first(count));
            if (!written)
            {
                return Result<StagedFile>::Failure(written.GetError());
            }
            bytes = bytes.subspan(count);
        }
        if (!active())
        {
            return FileError<StagedFile>(ErrorCode::Cancelled);
        }
        return stage;
    }

    Result<RootedFiles::StagedFile> RootedFiles::BeginStage(std::span<const std::string> path,
                                                            std::stop_token revoked,
                                                            const Delegate<bool()>& active,
                                                            bool durable) const
    {
#if defined(_WIN32)
        if (!pin_ || pin_->ids.empty() || path.empty())
        {
            return FileError<StagedFile>(ErrorCode::InvalidArguments);
        }
        if (durable && !pin_->fixedVolume)
        {
            return FileError<StagedFile>(ErrorCode::Unavailable);
        }
        return Detail::GuardResult(
            [&]() -> Result<StagedFile>
            {
                auto native = DecodePath(path, revoked);
                if (!native)
                {
                    return Result<StagedFile>::Failure(native.GetError());
                }
                auto components = std::move(native).TakeValue();
                auto target = std::move(components.back());
                components.pop_back();
                constexpr std::wstring_view prefix = L".parity-stage-";
                if (SameName(std::wstring_view(target).substr(0, prefix.size()), prefix))
                {
                    return FileError<StagedFile>(ErrorCode::InvalidArguments);
                }
                auto parents = Walk(pin_->handle.get(), components, true,
                                    DirectoryAccess | FILE_ADD_FILE, revoked, true);
                if (!parents)
                {
                    return Result<StagedFile>::Failure(parents.GetError());
                }
                if (!active())
                {
                    return FileError<StagedFile>(ErrorCode::Cancelled);
                }
                auto staged = std::make_unique<StagedFile::State>();
                staged->root = pin_;
                staged->durable = durable;
                staged->parents = std::move(parents).TakeValue();
                staged->target = std::move(target);
                if (!StandardCaseLookup(staged->Parent()))
                {
                    return FileError<StagedFile>(ErrorCode::Unavailable);
                }
                static std::atomic_uint64_t stageId = 0;
                for (int attempt = 0; attempt < 32; ++attempt)
                {
                    if (!active())
                    {
                        return FileError<StagedFile>(ErrorCode::Cancelled);
                    }
                    const auto name = std::wstring(prefix) +
                                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                                      std::to_wstring(stageId.fetch_add(1));
                    const ACCESS_MASK access =
                        durable ? FILE_GENERIC_WRITE : FILE_WRITE_DATA | SYNCHRONIZE;
                    auto opened = OpenRaw(staged->Parent(), name, false,
                                          access | FILE_READ_ATTRIBUTES | DELETE, FILE_CREATE, 0);
                    if (!opened)
                    {
                        if (opened.GetError().Code() == ErrorCode::Conflict)
                        {
                            continue;
                        }
                        return Result<StagedFile>::Failure(opened.GetError());
                    }
                    staged->file = std::move(opened).TakeValue();
                    const auto checked = CheckType(staged->file.get(), false);
                    if (!checked || !HasSingleLink(staged->file.get()) ||
                        !MatchesOpenedName(staged->file.get(), name))
                    {
                        return FileError<StagedFile>(ErrorCode::NotFound);
                    }
                    return Result<StagedFile>::Success(StagedFile(std::move(staged)));
                }
                return FileError<StagedFile>(ErrorCode::Conflict);
            });
#else
        (void)path;
        (void)revoked;
        (void)active;
        (void)durable;
        return FileError<StagedFile>(ErrorCode::Unavailable);
#endif
    }

    Result<void> RootedFiles::CheckRestoreTarget(std::span<const std::string> path,
                                                 std::stop_token stop) const
    {
#if defined(_WIN32)
        if (!pin_ || !pin_->fixedVolume || path.empty())
        {
            return FileError<void>(ErrorCode::InvalidArguments);
        }
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                auto names = DecodePath(path, stop);
                if (!names)
                {
                    return Result<void>::Failure(names.GetError());
                }
                constexpr std::wstring_view stagePrefix = L".parity-stage-";
                if (SameName(std::wstring_view(names->back()).substr(0, stagePrefix.size()),
                             stagePrefix))
                {
                    return FileError<void>(ErrorCode::InvalidArguments);
                }
                OpenPath parents;
                parents.reserve(names->size());
                auto parent = pin_->handle.get();
                for (std::size_t index = 0; index < names->size(); ++index)
                {
                    if (stop.stop_requested())
                    {
                        return FileError<void>(ErrorCode::Cancelled);
                    }
                    if (!StandardCaseLookup(parent))
                    {
                        return FileError<void>(ErrorCode::Conflict);
                    }
                    const auto& name = (*names)[index];
                    auto opened = OpenRaw(parent, name, std::nullopt, DirectoryAccess, FILE_OPEN,
                                          FileShare, false, true);
                    if (!opened)
                    {
                        return opened.GetError().Code() == ErrorCode::NotFound
                                   ? Result<void>::Success()
                                   : Result<void>::Failure(opened.GetError());
                    }
                    if (index + 1 == names->size() || !CheckType(opened->get(), true) ||
                        !MatchesOpenedName(opened->get(), name))
                    {
                        return FileError<void>(ErrorCode::Conflict);
                    }
                    parents.push_back(std::move(opened).TakeValue());
                    parent = parents.back().get();
                }
                return FileError<void>(ErrorCode::InvalidArguments);
            });
#else
        (void)path;
        (void)stop;
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }

    Result<void> RootedFiles::CreateRestoreDirectories(std::span<const std::string> path,
                                                       bool createLeaf, std::stop_token stop) const
    {
#if defined(_WIN32)
        if (!pin_ || !pin_->fixedVolume || (createLeaf && path.empty()))
        {
            return FileError<void>(ErrorCode::InvalidArguments);
        }
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                auto names = DecodePath(path, stop);
                if (!names)
                {
                    return Result<void>::Failure(names.GetError());
                }
                OpenPath parents;
                parents.reserve(names->size());
                auto parent = pin_->handle.get();
                for (std::size_t index = 0; index < names->size(); ++index)
                {
                    if (stop.stop_requested())
                    {
                        return FileError<void>(ErrorCode::Cancelled);
                    }
                    if (!StandardCaseLookup(parent))
                    {
                        return FileError<void>(ErrorCode::Conflict);
                    }
                    const auto& name = (*names)[index];
                    const bool last = index + 1 == names->size();
                    auto opened = OpenRaw(parent, name, true, DirectoryAccess,
                                          last && createLeaf ? FILE_CREATE : FILE_OPEN_IF,
                                          FileShare, false, true);
                    if (!opened)
                    {
                        return Result<void>::Failure(opened.GetError());
                    }
                    if (!CheckType(opened->get(), true) || !MatchesOpenedName(opened->get(), name))
                    {
                        return FileError<void>(ErrorCode::Conflict);
                    }
                    parents.push_back(std::move(opened).TakeValue());
                    parent = parents.back().get();
                }
                return Result<void>::Success();
            });
#else
        (void)path;
        (void)createLeaf;
        (void)stop;
        return FileError<void>(ErrorCode::Unavailable);
#endif
    }
} // namespace Parity
