#include <Parity/Mcp/LoopbackHttp.h>
#include <Parity/Mcp/Protocol.h>

#include "DeadlineHttp.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <httplib.h>
#include <iterator>
#include <mutex>
#include <optional>
#include <thread>

namespace Parity::Mcp
{
    namespace
    {
        constexpr auto BindAddress = "127.0.0.1";
        constexpr auto Json = "application/json";

        class RequestRate final
        {
        public:
            bool Take()
            {
                std::lock_guard lock(mutex_);
                const auto now = Wire::Clock::now();
                credit_ = (std::min)(Burst, credit_ + (now - last_));
                last_ = now;
                if (credit_ < Token)
                {
                    return false;
                }
                credit_ -= Token;
                return true;
            }

        private:
            static constexpr auto Token = std::chrono::milliseconds(250);
            static constexpr Wire::Clock::duration Burst = Token * 16;
            std::mutex mutex_;
            Wire::Clock::time_point last_ = Wire::Clock::now();
            Wire::Clock::duration credit_ = Burst;
        };

        bool Hex(char c) noexcept
        {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }

        char Lower(char c) noexcept
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        }

        bool EqualsAscii(std::string_view value, std::string_view lowercase) noexcept
        {
            return std::ranges::equal(value, lowercase,
                                      [](char left, char right)
                                      {
                                          return Lower(left) == right;
                                      });
        }

        std::optional<std::string_view> SingleHeader(const httplib::Request& request,
                                                     const char* name)
        {
            const auto [first, last] = request.headers.equal_range(name);
            if (first == last || std::next(first) != last)
            {
                return std::nullopt;
            }
            return first->second;
        }

        bool MatchesToken(std::string_view header,
                          const std::array<char, LoopbackHttp::TokenTextBytes>& token) noexcept
        {
            const auto separator = header.find(' ');
            if (separator == std::string_view::npos ||
                !EqualsAscii(header.substr(0, separator), "bearer"))
            {
                return false;
            }
            header.remove_prefix(separator + 1);
            const auto first = header.find_first_not_of(' ');
            if (first == std::string_view::npos || header.size() - first != token.size())
            {
                return false;
            }
            header.remove_prefix(first);
            // The public length is fixed. Volatile accesses retain all comparisons even under LTO.
            volatile unsigned difference = 0;
            for (std::size_t i = 0; i < token.size(); ++i)
            {
                difference = difference | (static_cast<unsigned char>(header[i]) ^
                                           static_cast<unsigned char>(token[i]));
            }
            return difference == 0;
        }

        class WorkerQueue final : public httplib::TaskQueue
        {
        public:
            ~WorkerQueue() override
            {
                shutdown();
            }

            bool enqueue(std::function<void()> job) override
            {
                try
                {
                    return pool_.enqueue(std::move(job));
                }
                catch (...)
                {
                    return false;
                }
            }

            void shutdown() override
            {
                if (!closed_)
                {
                    closed_ = true;
                    pool_.shutdown();
                }
            }

        private:
            httplib::ThreadPool pool_{4, 4, 16};
            bool closed_ = false;
        };
    } // namespace

    struct LoopbackHttp::Impl
    {
        explicit Impl(std::string_view value, ProtocolHandler post) : handler(std::move(post))
        {
            std::ranges::copy(value, token.begin());
        }

        ~Impl()
        {
            Stop();
            for (volatile char& byte : token)
            {
                byte = 0;
            }
        }

        void Configure()
        {
            server.set_address_family(AF_INET);
            server.set_socket_options(
                [this](socket_t socket)
                {
#ifdef _WIN32
                    socketOptionApplied =
                        httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
                    socketOptionApplied =
                        httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
                });
            server.set_keep_alive_parking(false);
            server.set_keep_alive_max_count(1);
            server.set_payload_max_length(MaxBodyBytes);
            server.set_read_timeout(2);
            server.set_write_timeout(2);
            server.set_exception_handler(
                [](const httplib::Request&, httplib::Response& response, std::exception_ptr)
                {
                    response.status = 500;
                });
            server.new_task_queue = [this]
            {
                auto pool = std::make_unique<WorkerQueue>();
                ready.set_value(true);
                reportedReady = true;
                return pool.release();
            };
            server.set_pre_routing_handler(
                [this](const httplib::Request& request, httplib::Response& response)
                {
                    using Admission = httplib::Server::HandlerResponse;
                    const auto incomingHost = SingleHeader(request, "Host");
                    const auto authorization = SingleHeader(request, "Authorization");
                    if (stopping)
                    {
                        response.status = 503;
                    }
                    else if (request.has_header("Origin") || !incomingHost || *incomingHost != host)
                    {
                        response.status = 403;
                    }
                    else if (!authorization || !MatchesToken(*authorization, token))
                    {
                        response.set_header("WWW-Authenticate", "Bearer");
                        response.status = 401;
                    }
                    else if (request.target != EndpointPath)
                    {
                        response.status = 404;
                    }
                    else if (request.method != "POST")
                    {
                        response.set_header("Allow", "POST");
                        response.status = 405;
                    }
                    else
                    {
                        const auto media = SingleHeader(request, "Content-Type");
                        if (!media || !EqualsAscii(*media, Json) ||
                            request.has_header("Content-Encoding"))
                        {
                            response.status = 415;
                        }
                        else if (!rate.Take())
                        {
                            response.set_header("Retry-After", "1");
                            response.status = 429;
                        }
                        else
                        {
                            return Admission::Unhandled;
                        }
                    }
                    return Admission::Handled;
                });
            server.Post(
                std::string(EndpointPath),
                [this](const httplib::Request& request, httplib::Response& response)
                {
                    if (stopping)
                    {
                        response.status = 503;
                        return;
                    }
                    auto reply = Detail::GuardResult(
                        [&]
                        {
                            constexpr auto versionHeader = "MCP-Protocol-Version";
                            return handler({request.body,
                                            SingleHeader(request, versionHeader).value_or(""),
                                            request.get_header_value_count(versionHeader),
                                            request.start_time_ + Wire::SocketBudget});
                        });
                    if (const auto* error = reply.TryError())
                    {
                        response.status = error->Code() == ErrorCode::Unavailable ? 503 : 500;
                    }
                    else if (reply->body.size() > MaxBodyBytes)
                    {
                        response.status = 500;
                    }
                    else
                    {
                        response.status = reply->status;
                        if (reply->status == 200 || !reply->body.empty())
                        {
                            response.set_content(std::move(reply->body), Json);
                        }
                    }
                });
        }

        bool Start(std::uint16_t requested)
        {
            Configure();
            const int bound = requested == 0
                                  ? server.bind_to_any_port(BindAddress)
                                  : (server.bind_to_port(BindAddress, requested) ? requested : -1);
            if (bound <= 0 || !socketOptionApplied)
            {
                return false;
            }
            port = static_cast<std::uint16_t>(bound);
            host = std::string(BindAddress) + ':' + std::to_string(port);
            auto future = ready.get_future();
            listener = std::thread(
                [this]
                {
                    try
                    {
                        (void)server.listen_after_bind();
                    }
                    catch (...)
                    {
                    }
                    if (!reportedReady)
                    {
                        ready.set_value(false);
                    }
                });
            return future.get();
        }

        void Stop() noexcept
        {
            stopping = true;
            server.stop();
            if (listener.joinable())
            {
                listener.join();
            }
        }

        Wire::DeadlineHttp server;
        RequestRate rate;
        std::array<char, TokenTextBytes> token{};
        ProtocolHandler handler;
        std::promise<bool> ready;
        std::thread listener;
        std::string host;
        std::uint16_t port = 0;
        std::atomic<bool> stopping = false;
        bool reportedReady = false;
        bool socketOptionApplied = false;
    };

    LoopbackHttp::LoopbackHttp(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
    {
    }

    LoopbackHttp::~LoopbackHttp() = default;

    Result<std::unique_ptr<LoopbackHttp>>
    LoopbackHttp::Start(std::uint16_t port, std::string_view bearerToken, PostHandler handler)
    {
        if (!handler)
        {
            return StartProtocol(port, bearerToken, {});
        }
        return Detail::GuardResult(
            [&]
            {
                return StartProtocol(port, bearerToken,
                                     [handler = std::move(handler)](const PostRequest& request)
                                     {
                                         auto body = handler(request.body);
                                         if (const auto* error = body.TryError())
                                         {
                                             return Result<PostReply>::Failure(*error);
                                         }
                                         return Result<PostReply>::Success(
                                             PostReply{200, std::move(body).TakeValue()});
                                     });
            });
    }

    Result<std::unique_ptr<LoopbackHttp>> LoopbackHttp::StartProtocol(std::uint16_t port,
                                                                      std::string_view bearerToken,
                                                                      ProtocolHandler handler)
    {
        using Out = Result<std::unique_ptr<LoopbackHttp>>;
        if (!handler || bearerToken.size() != TokenTextBytes ||
            !std::ranges::all_of(bearerToken, Hex))
        {
            return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }
        return Detail::GuardResult(
            [&]
            {
                auto impl = std::make_unique<Impl>(bearerToken, std::move(handler));
                if (!impl->Start(port))
                {
                    return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
                }
                return Out::Success(
                    std::unique_ptr<LoopbackHttp>(new LoopbackHttp(std::move(impl))));
            });
    }

    std::uint16_t LoopbackHttp::Port() const noexcept
    {
        return impl_->port;
    }

    void LoopbackHttp::Stop() noexcept
    {
        impl_->Stop();
    }
} // namespace Parity::Mcp
