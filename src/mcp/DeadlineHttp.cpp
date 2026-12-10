#include "DeadlineHttp.h"

#include <algorithm>

namespace Parity::Mcp::Wire
{
    namespace
    {
        bool MakeNonblocking(socket_t socket) noexcept
        {
#ifdef _WIN32
            unsigned long mode = 1;
            return ioctlsocket(socket, FIONBIO, &mode) == 0;
#else
            const auto flags = fcntl(socket, F_GETFL, 0);
            return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
        }

        bool WouldBlock() noexcept
        {
#ifdef _WIN32
            return WSAGetLastError() == WSAEWOULDBLOCK;
#else
            return errno == EWOULDBLOCK || errno == EAGAIN;
#endif
        }

        class DeadlineStream final : public httplib::Stream
        {
        public:
            DeadlineStream(socket_t socket, Clock::time_point start, std::function<bool()> stopped)
                : stream_(socket, SocketIdle.count(), 0, SocketIdle.count(), 0), start_(start),
                  stopped_(std::move(stopped))
            {
                stream_.set_read_interrupt(stopped_);
            }

            bool is_readable() const override
            {
                return Active() && stream_.is_readable();
            }

            bool wait_readable() const override
            {
                return Active() && httplib::detail::select_until(
                                       socket(), POLLIN,
                                       (std::min)(End(), Clock::now() + SocketIdle), stopped_) > 0;
            }

            bool wait_writable() const override
            {
                const auto now = Clock::now();
                return now < End() &&
                       httplib::detail::select_until(socket(), POLLOUT,
                                                     (std::min)(End(), now + SocketIdle)) > 0;
            }

            bool is_peer_alive() const override
            {
                return stream_.is_peer_alive();
            }

            ssize_t read(char* data, std::size_t bytes) override
            {
                using namespace std::chrono;
                const auto now = Clock::now();
                if (stopped_() || now >= End())
                {
                    error_ = httplib::Error::Timeout;
                    return -1;
                }
                if (readingHeaders_)
                {
                    if (headerBytes_ == 0)
                    {
                        error_ = httplib::Error::InvalidHeaders;
                        return -1;
                    }
                    bytes = (std::min)(bytes, headerBytes_);
                }
                const auto budget = ceil<microseconds>((std::min)(End(), now + SocketIdle) - now);
                const auto seconds = duration_cast<std::chrono::seconds>(budget);
                stream_.set_read_timeout(static_cast<time_t>(seconds.count()),
                                         static_cast<time_t>((budget - seconds).count()));
                const auto readBytes = stream_.read(data, bytes);
                error_ = stream_.get_error();
                if (readingHeaders_ && readBytes > 0)
                {
                    headerBytes_ -= static_cast<std::size_t>(readBytes);
                }
                return readBytes;
            }

            ssize_t write(const char* data, std::size_t bytes) override
            {
                const auto until = (std::min)(End(), Clock::now() + SocketIdle);
                // Once an admitted handler settles during Stop, it can still write its terminal
                // status. New or incomplete input remains interrupted by the stop predicate.
                while (Clock::now() < until &&
                       httplib::detail::select_until(socket(), POLLOUT, until) > 0)
                {
                    if (Clock::now() >= until)
                    {
                        break;
                    }
                    // Every response is bounded below the Winsock int length limit.
                    const auto sent =
                        httplib::detail::send_socket(socket(), data, bytes, CPPHTTPLIB_SEND_FLAGS);
                    if (sent >= 0 || !WouldBlock())
                    {
                        return sent;
                    }
                }
                error_ = httplib::Error::Timeout;
                return -1;
            }

            void get_remote_ip_and_port(std::string& ip, int& port) const override
            {
                stream_.get_remote_ip_and_port(ip, port);
            }

            void get_local_ip_and_port(std::string& ip, int& port) const override
            {
                stream_.get_local_ip_and_port(ip, port);
            }

            socket_t socket() const override
            {
                return stream_.socket();
            }

            time_t duration() const override
            {
                return static_cast<time_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_)
                        .count());
            }

            void set_max_timeout(time_t milliseconds) override
            {
                // A phase budget from the parser can shorten the socket deadline. When the
                // parser lifts the header budget, the end-to-end deadline still applies.
                phaseEnd_ = milliseconds > 0
                                ? Clock::now() + std::chrono::milliseconds(milliseconds)
                                : Clock::time_point::max();
                if (milliseconds == 0)
                {
                    readingHeaders_ = false;
                }
            }

            const char* buffered_data(std::size_t& size) const override
            {
                if (!Active())
                {
                    size = 0;
                    return nullptr;
                }
                const auto* data = stream_.buffered_data(size);
                if (readingHeaders_)
                {
                    size = (std::min)(headerBytes_, size);
                }
                return size == 0 ? nullptr : data;
            }

            void consume_buffered(std::size_t size) override
            {
                if (readingHeaders_)
                {
                    headerBytes_ -= size;
                }
                stream_.consume_buffered(size);
            }

        private:
            [[nodiscard]] Clock::time_point End() const noexcept
            {
                return (std::min)(start_ + SocketBudget, phaseEnd_);
            }

            [[nodiscard]] bool Active() const
            {
                return !stopped_() && Clock::now() < End();
            }

            httplib::detail::SocketStream stream_;
            const Clock::time_point start_;
            const std::function<bool()> stopped_;
            Clock::time_point phaseEnd_ = Clock::time_point::max();
            std::size_t headerBytes_ = 16 * 1024;
            bool readingHeaders_ = true;
        };
    } // namespace

    bool DeadlineHttp::process_and_close_socket(socket_t socket)
    {
        const auto start = Clock::now();
        const auto served = serve_guarded(
            [&]
            {
                if (is_stopping() || !MakeNonblocking(socket))
                {
                    return false;
                }
                DeadlineStream stream(socket, start,
                                      [this]
                                      {
                                          return is_stopping();
                                      });
                std::string remoteAddress;
                std::string localAddress;
                int remotePort = 0;
                int localPort = 0;
                stream.get_remote_ip_and_port(remoteAddress, remotePort);
                stream.get_local_ip_and_port(localAddress, localPort);
                bool connectionClosed = false;
                return process_request(stream, remoteAddress, remotePort, localAddress, localPort,
                                       true, connectionClosed,
                                       [start](httplib::Request& request)
                                       {
                                           request.start_time_ = start;
                                       });
            });
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   start + SocketBudget - Clock::now())
                                   .count();
        const auto drain = is_stopping() ? 0 : std::clamp<decltype(remaining)>(remaining, 0, 100);
        httplib::detail::drain_and_close_socket(socket, static_cast<time_t>(drain));
        return served;
    }
} // namespace Parity::Mcp::Wire
