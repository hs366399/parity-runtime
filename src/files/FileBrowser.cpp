#include <Parity/Files/FileBrowser.h>

#include <algorithm>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Parity
{
    namespace
    {
        char LowerAscii(char character) noexcept
        {
            return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                        : character;
        }

        bool Visible(const FileEntry& entry, const std::vector<std::string>& extensions) noexcept
        {
            if (entry.directory || extensions.empty())
            {
                return true;
            }
            const auto dot = entry.name.rfind('.');
            const auto suffix =
                std::string_view(entry.name)
                    .substr(dot == 0 || dot == std::string::npos ? entry.name.size() : dot);
            return std::ranges::any_of(extensions,
                                       [&](std::string_view extension)
                                       {
                                           return std::ranges::equal(extension, suffix, {},
                                                                     LowerAscii, LowerAscii);
                                       });
        }
    } // namespace

    struct FileBrowser::Session
    {
        struct ListRequest
        {
            FilePath path;
            std::vector<std::string> extensions;
        };
        using Request = std::variant<ListRequest, std::vector<FilePath>>;
        struct Pending
        {
            Request request;
            std::stop_source stop;
        };

        Session(RootedFiles root, std::function<void()> signal,
                std::function<std::optional<FileBrowserResult>(std::stop_token)> intercept)
            : files(std::move(root)), wake(std::move(signal)), beforeIo(std::move(intercept)),
              worker(
                  [this](std::stop_token stop)
                  {
                      Run(stop);
                  })
        {
        }

        ~Session()
        {
            worker.request_stop();
            Cancel(static_cast<FileBrowserRequest>(generation));
            ready.notify_one();
        }

        FileBrowserRequest Submit(Request request)
        {
            Pending next{std::move(request), {}};
            FileBrowserRequest id;
            std::optional<FileBrowserResult> retired;
            {
                const std::scoped_lock lock(mutex);
                if (generation == (std::numeric_limits<std::uint64_t>::max)())
                {
                    throw std::overflow_error("File browser request counter exhausted");
                }
                id = static_cast<FileBrowserRequest>(++generation);
                active.request_stop();
                active = next.stop;
                pending.emplace(std::move(next));
                retired = std::exchange(result, {});
            }
            ready.notify_one();
            return id;
        }

        void Cancel(FileBrowserRequest request) noexcept
        {
            std::optional<FileBrowserResult> retired;
            {
                const std::scoped_lock lock(mutex);
                if (request == static_cast<FileBrowserRequest>(generation))
                {
                    active.request_stop();
                    pending.reset();
                    retired = std::exchange(result, {});
                }
            }
        }

        [[nodiscard]] FileBrowserResult Execute(Pending& job)
        {
            const auto stop = job.stop.get_token();
            if (beforeIo)
            {
                if (auto simulated = beforeIo(stop))
                {
                    return std::move(*simulated);
                }
            }
            if (auto* request = std::get_if<ListRequest>(&job.request))
            {
                auto listed = files.List(request->path, stop);
                if (!listed)
                {
                    return *listed.TryError();
                }
                auto entries = std::move(listed).TakeValue();
                std::erase_if(entries,
                              [&](const FileEntry& entry)
                              {
                                  return !Visible(entry, request->extensions);
                              });
                if (stop.stop_requested())
                {
                    return Error::Builtin(ErrorCode::Cancelled);
                }
                std::ranges::sort(entries,
                                  [](const FileEntry& left, const FileEntry& right)
                                  {
                                      return left.directory != right.directory
                                                 ? left.directory
                                                 : left.name < right.name;
                                  });
                return FileBrowserListing{std::move(request->path), std::move(entries)};
            }
            auto& paths = std::get<std::vector<FilePath>>(job.request);
            if (paths.empty())
            {
                return Error::Builtin(ErrorCode::InvalidArguments);
            }
            for (const auto& path : paths)
            {
                auto opened = files.OpenRead(path, stop);
                if (!opened)
                {
                    return *opened.TryError();
                }
            }
            return FileBrowserSelection{std::move(paths)};
        }

        void Run(std::stop_token stop)
        {
            while (!stop.stop_requested())
            {
                std::optional<Pending> job;
                {
                    std::unique_lock lock(mutex);
                    if (!ready.wait(lock, stop,
                                    [this]
                                    {
                                        return pending.has_value();
                                    }))
                    {
                        return;
                    }
                    job = std::exchange(pending, {});
                }

                using Out = Result<FileBrowserResult>;
                auto executed = Detail::GuardResult(
                    [&]()
                    {
                        return Out::Success(Execute(*job));
                    });
                FileBrowserResult completed =
                    executed ? std::move(executed).TakeValue() : *executed.TryError();
                {
                    const std::scoped_lock lock(mutex);
                    if (stop.stop_requested() || job->stop.stop_requested())
                    {
                        continue;
                    }
                    result.emplace(std::move(completed));
                }
                if (wake)
                {
                    try
                    {
                        wake();
                    }
                    catch (...)
                    {
                        // The owner can still collect the published result.
                    }
                }
            }
        }

        RootedFiles files;
        std::function<void()> wake;
        std::function<std::optional<FileBrowserResult>(std::stop_token)> beforeIo;
        std::mutex mutex;
        std::condition_variable_any ready;
        std::stop_source active{std::nostopstate};
        std::uint64_t generation = 0;
        std::optional<Pending> pending;
        std::optional<FileBrowserResult> result;
        std::jthread worker;
    };

    FileBrowser::FileBrowser(RootedFiles files, std::function<void()> wake)
        : FileBrowser(std::move(files), std::move(wake), {})
    {
    }

    FileBrowser::FileBrowser(
        RootedFiles files, std::function<void()> wake,
        std::function<std::optional<FileBrowserResult>(std::stop_token)> beforeIo)
        : session_(
              std::make_unique<Session>(std::move(files), std::move(wake), std::move(beforeIo)))
    {
    }

    FileBrowser::~FileBrowser() = default;

    FileBrowserRequest FileBrowser::List(FilePath directory, std::vector<std::string> extensions)
    {
        return session_->Submit(Session::ListRequest{std::move(directory), std::move(extensions)});
    }

    FileBrowserRequest FileBrowser::Validate(std::vector<FilePath> paths)
    {
        return session_->Submit(std::move(paths));
    }

    void FileBrowser::Cancel(FileBrowserRequest request) noexcept
    {
        session_->Cancel(request);
    }

    std::optional<FileBrowserResult> FileBrowser::Take(FileBrowserRequest request)
    {
        const std::scoped_lock lock(session_->mutex);
        if (request == FileBrowserRequest::None ||
            request != static_cast<FileBrowserRequest>(session_->generation) ||
            session_->active.stop_requested())
        {
            return Error::Builtin(ErrorCode::Cancelled);
        }
        return std::exchange(session_->result, {});
    }
} // namespace Parity
