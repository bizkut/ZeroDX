#include "net.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace zdx {
namespace {
using namespace std::chrono;
thread_local std::stop_token tcp_stop;
thread_local bool tcp_public_only = false;

bool public_address(const addrinfo& address) {
    if (address.ai_family == AF_INET) {
        const auto ip = ntohl(reinterpret_cast<const sockaddr_in*>(address.ai_addr)->sin_addr.s_addr);
        const auto a = ip >> 24, b = (ip >> 16) & 255, c = (ip >> 8) & 255;
        if (a == 0 || a == 10 || a == 127 || a >= 224) return false;
        if (a == 100 && b >= 64 && b <= 127) return false;
        if (a == 169 && b == 254) return false;
        if (a == 172 && b >= 16 && b <= 31) return false;
        if (a == 192 && (b == 168 || (b == 0 && (c == 0 || c == 2)) || (b == 88 && c == 99)))
            return false;
        if (a == 198 && (b == 18 || b == 19 || (b == 51 && c == 100))) return false;
        return !(a == 203 && b == 0 && c == 113);
    }
    if (address.ai_family == AF_INET6) {
        const auto& b = reinterpret_cast<const sockaddr_in6*>(address.ai_addr)->sin6_addr.s6_addr;
        // Global unicast only, excluding special-purpose, transition, and documentation prefixes.
        return (b[0] & 0xe0) == 0x20 &&
               !(b[0] == 0x20 && b[1] == 1 && (b[2] <= 1 || (b[2] == 0x0d && b[3] == 0xb8))) &&
               !(b[0] == 0x20 && b[1] == 2) &&
               !(b[0] == 0x3f && b[1] == 0xff && b[2] < 0x10);
    }
    return false;
}

void check_stop() {
    if (tcp_stop.stop_requested()) throw TransportCancelled{};
}

bool wait_fd(int fd, short events, Tcp::Deadline deadline) {
    for (;;) {
        check_stop();
        const auto remaining = ceil<milliseconds>(deadline - steady_clock::now());
        if (remaining <= milliseconds::zero()) return false;
        // Keep the actual timeout, but recheck stop during a blocked poll.
        const auto limit = milliseconds(tcp_stop.stop_possible() ? 25 : std::numeric_limits<int>::max());
        pollfd pfd{fd, events, 0};
        const int rc = ::poll(&pfd, 1, static_cast<int>(std::min(remaining, limit).count()));
        if (rc > 0) {
            check_stop();
            return true; // recv/send or SO_ERROR reports hangups
        }
        if (rc < 0 && errno != EINTR) throw TransportError(std::strerror(errno));
    }
}

struct Descriptor {
    int fd;
    ~Descriptor() { if (fd >= 0) ::close(fd); }
};
} // namespace

TcpStopScope::TcpStopScope(std::stop_token stop, bool public_only)
    : previous_(std::exchange(tcp_stop, std::move(stop))),
      previous_public_only_(std::exchange(tcp_public_only, public_only)) {}
TcpStopScope::~TcpStopScope() {
    tcp_stop = std::move(previous_);
    tcp_public_only = previous_public_only_;
}

Tcp::Tcp(const std::string& host, int port) {
    check_stop();
    if (host.empty() || host.find_first_of("\r\n /\t") != std::string::npos || port < 1 || port > 65535)
        throw std::invalid_argument("invalid receiver address");
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* raw = nullptr;
    int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &raw);
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(raw, freeaddrinfo);
    check_stop();
    if (rc != 0) throw TransportError(host + ": " + gai_strerror(rc));
    const auto deadline = timeout();
    int error = EHOSTUNREACH;
    bool eligible = false;
    for (auto* ai = raw; ai; ai = ai->ai_next) {
        check_stop();
        if (tcp_public_only && !public_address(*ai)) continue;
        eligible = true;
        Descriptor sock{::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol)};
        const int fd = sock.fd;
        if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
            error = errno;
            continue;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            error = errno;
            if (error != EINPROGRESS) continue;
            if (!wait_fd(fd, POLLOUT, deadline)) { error = ETIMEDOUT; break; }
            socklen_t len = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0) error = errno;
            if (error) continue;
        }
        fd_ = std::exchange(sock.fd, -1);
        return;
    }
    if (tcp_public_only && !eligible)
        throw TransportError("directory receiver did not resolve to a public IP address");
    throw TransportError(host + ":" + std::to_string(port) + ": " + std::strerror(error));
}

Tcp::~Tcp() { if (fd_ >= 0) ::close(fd_); }

bool Tcp::readable(Deadline deadline) const { return wait_fd(fd_, POLLIN, deadline); }

size_t Tcp::read(std::span<uint8_t> bytes, Deadline deadline) {
    if (bytes.empty()) return 0;
    for (;;) {
        check_stop();
        auto n = ::recv(fd_, bytes.data(), bytes.size(), 0);
        if (n > 0) return static_cast<size_t>(n);
        if (n == 0) throw TransportError("receiver disconnected");
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) throw TransportError(std::strerror(errno));
        if (!readable(deadline)) throw TransportError("receiver read timeout");
    }
}

void Tcp::read_exact(std::span<uint8_t> bytes, Deadline deadline) {
    while (!bytes.empty()) bytes = bytes.subspan(read(bytes, deadline));
}

void Tcp::write(std::span<const uint8_t> bytes, Deadline deadline) {
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    while (!bytes.empty()) {
        check_stop();
        auto n = ::send(fd_, bytes.data(), bytes.size(), flags);
        if (n > 0) { bytes = bytes.subspan(n); continue; }
        if (n == 0) throw TransportError("receiver closed while writing");
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) throw TransportError(std::strerror(errno));
        if (!wait_fd(fd_, POLLOUT, deadline)) throw TransportError("receiver write timeout");
    }
}
} // namespace zdx
