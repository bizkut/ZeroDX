#include "kiwi.hpp"
#include "core/net.hpp"
#include "core/session.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace zdx {
namespace {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

constexpr auto kHandshakeTimeout = std::chrono::seconds(5);
constexpr auto kSetupTimeout = std::chrono::seconds(10);
constexpr auto kFrameReadTimeout = std::chrono::seconds(5);
constexpr auto kIdleTimeout = std::chrono::seconds(10);
constexpr auto kKeepaliveInterval = std::chrono::seconds(5);
constexpr auto kWriteTimeout = std::chrono::seconds(5);
constexpr auto kCloseTimeout = std::chrono::milliseconds(500);
constexpr size_t kMaxHandshakeBytes = 16 * 1024;
constexpr size_t kMaxMessageBytes = 8 * 1024 * 1024;


struct HttpHeader {
    std::string name;
    std::string_view value;
};

bool is_ows(char c) { return c == ' ' || c == '\t'; }

std::string_view trim_ows(std::string_view s) {
    while (!s.empty() && is_ows(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_ows(s.back())) s.remove_suffix(1);
    return s;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= 'A' && uc <= 'Z') uc = static_cast<unsigned char>(uc - 'A' + 'a');
        out.push_back(static_cast<char>(uc));
    }
    return out;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool has_header_token(const std::vector<HttpHeader>& headers, std::string_view name, std::string_view token) {
    for (const auto& header : headers) {
        if (header.name != name) continue;
        std::string_view value = header.value;
        size_t pos = 0;
        while (pos <= value.size()) {
            size_t comma = value.find(',', pos);
            std::string_view part = trim_ows(value.substr(
                pos, comma == std::string_view::npos ? value.size() - pos : comma - pos));
            if (ascii_iequals(part, token)) return true;
            if (comma == std::string_view::npos) break;
            pos = comma + 1;
        }
    }
    return false;
}

bool parse_i64(std::string_view s, int64_t& out) {
    if (s.empty()) return false;
    int64_t value = 0;
    auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    if (result.ec != std::errc{} || result.ptr != s.data() + s.size()) return false;
    out = value;
    return true;
}

bool parse_double(std::string_view s, double& out) {
    if (s.empty()) return false;
    size_t i = 0;
    bool negative = false;
    if (s[i] == '-') {
        negative = true;
        ++i;
    } else if (s[i] == '+') {
        ++i;
    }
    bool have_digits = false;
    double value = 0.0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        have_digits = true;
        value = value * 10.0 + static_cast<double>(s[i] - '0');
        ++i;
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        double place = 0.1;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            have_digits = true;
            value += static_cast<double>(s[i] - '0') * place;
            place *= 0.1;
            ++i;
        }
    }
    if (!have_digits || i != s.size() || !std::isfinite(value)) return false;
    out = negative ? -value : value;
    return true;
}

std::string url_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if ((uc >= 'A' && uc <= 'Z') || (uc >= 'a' && uc <= 'z') ||
            (uc >= '0' && uc <= '9') || uc == '-' || uc == '_' || uc == '.' || uc == '~') {
            out.push_back(static_cast<char>(uc));
        } else {
            out.push_back('%');
            out.push_back(kHex[uc >> 4]);
            out.push_back(kHex[uc & 0x0F]);
        }
    }
    return out;
}

std::string format_khz_3(int64_t hz) {
    const int64_t whole = hz / 1000;
    const int64_t frac = hz % 1000;
    std::string frac_str = std::to_string(frac);
    if (frac_str.size() < 3) frac_str.insert(frac_str.begin(), 3 - frac_str.size(), '0');
    return std::to_string(whole) + "." + frac_str;
}

void random_bytes(uint8_t* out, size_t n) {
    if (n == 0) return;
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open("/dev/urandom", flags);
    if (fd >= 0) {
        size_t done = 0;
        bool ok = true;
        while (done < n) {
            ssize_t r = ::read(fd, out + done, n - done);
            if (r > 0) {
                done += static_cast<size_t>(r);
                continue;
            }
            if (r < 0 && errno == EINTR) continue;
            ok = false;
            break;
        }
        ::close(fd);
        if (ok) return;
    }
    try {
        std::random_device rd;
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(rd() & 0xFFu);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("KiwiSDR: cannot generate random bytes: ") + e.what());
    }
}

uint32_t rotl32(uint32_t v, unsigned n) { return (v << n) | (v >> (32u - n)); }

std::array<uint8_t, 20> sha1(const uint8_t* data, size_t len) {
    std::array<uint32_t, 5> h{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    auto process_block = [&h](const uint8_t* block) {
        std::array<uint32_t, 80> w{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[4 * i]) << 24) |
                   (static_cast<uint32_t>(block[4 * i + 1]) << 16) |
                   (static_cast<uint32_t>(block[4 * i + 2]) << 8) |
                   static_cast<uint32_t>(block[4 * i + 3]);
        }
        for (size_t i = 16; i < 80; ++i) {
            w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (size_t i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = temp;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    };

    size_t offset = 0;
    while (len - offset >= 64) {
        process_block(data + offset);
        offset += 64;
    }
    std::array<uint8_t, 128> tail{};
    const size_t rem = len - offset;
    if (rem != 0) std::memcpy(tail.data(), data + offset, rem);
    tail[rem] = 0x80;
    const size_t tail_len = (rem + 1 + 8 <= 64) ? 64 : 128;
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8u;
    for (size_t i = 0; i < 8; ++i) {
        tail[tail_len - 1 - i] = static_cast<uint8_t>((bit_len >> (8 * i)) & 0xFFu);
    }
    process_block(tail.data());
    if (tail_len == 128) process_block(tail.data() + 64);

    std::array<uint8_t, 20> digest{};
    for (size_t i = 0; i < 5; ++i) {
        digest[4 * i] = static_cast<uint8_t>((h[i] >> 24) & 0xFFu);
        digest[4 * i + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFu);
        digest[4 * i + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFu);
        digest[4 * i + 3] = static_cast<uint8_t>(h[i] & 0xFFu);
    }
    return digest;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3Fu]);
        out.push_back(kTable[(v >> 12) & 0x3Fu]);
        out.push_back(kTable[(v >> 6) & 0x3Fu]);
        out.push_back(kTable[v & 0x3Fu]);
        i += 3;
    }
    if (i < len) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        out.push_back(kTable[(v >> 18) & 0x3Fu]);
        out.push_back(kTable[(v >> 12) & 0x3Fu]);
        out.push_back((i + 1 < len) ? kTable[(v >> 6) & 0x3Fu] : '=');
        out.push_back('=');
    }
    return out;
}

std::string web_socket_accept(std::string_view key) {
    static constexpr std::string_view kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string input;
    input.reserve(key.size() + kGuid.size());
    input.append(key.data(), key.size());
    input.append(kGuid.data(), kGuid.size());
    const auto digest = sha1(reinterpret_cast<const uint8_t*>(input.data()), input.size());
    return base64_encode(digest.data(), digest.size());
}

// "<id>" of "<id>.proxy.kiwisdr.com" or "<id>.proxyN.kiwisdr.com", compared
// label by label, or empty for any other host.
std::string kiwi_proxy_id(std::string_view host) {
    const std::string h = to_lower_ascii(host);
    constexpr std::string_view domain = ".kiwisdr.com";
    if (h.size() <= domain.size() || !h.ends_with(domain)) return {};
    const std::string_view rest = std::string_view(h).substr(0, h.size() - domain.size());
    const size_t dot = rest.find('.');
    if (dot == std::string_view::npos || rest.find('.', dot + 1) != std::string_view::npos) return {};
    const std::string_view id = rest.substr(0, dot), proxy = rest.substr(dot + 1);
    if (id.empty() || !proxy.starts_with("proxy")) return {};
    for (char c : proxy.substr(5)) if (c < '0' || c > '9') return {};
    for (char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return {};
    return std::string(id);
}

constexpr int kMaxRedirects = 3;

class WsConnection {
public:
    explicit WsConnection(const KiwiConfig& cfg) { sock_.emplace(cfg.host, cfg.port); }

    // Follows allowed redirects (see kiwi_redirect) on a fresh connection each
    // time; nothing but the WebSocket request is ever sent to a redirecting peer.
    void handshake(const std::string& first_host, int first_port) {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
        KiwiRedirect target{first_host, first_port,
                            "/ws/kiwi/" + std::to_string(now_ms > 0 ? now_ms : 0) + "/SND"};
        for (int hop = 0;; ++hop) {
            const auto location = handshake_once(target.host, target.port, target.path);
            if (!location) return;
            // KiwiSDR's proxy answers for a receiver that is not connected to
            // it with a redirect to "...?kiwi_not_found".
            if (location->find("kiwi_not_found") != std::string::npos)
                throw std::runtime_error("KiwiSDR is offline (its proxy cannot reach it)");
            if (hop == kMaxRedirects) {
                throw std::runtime_error("KiwiSDR redirected more than " + std::to_string(kMaxRedirects) +
                                         " times; last to " + *location);
            }
            auto next = kiwi_redirect(target.host, target.port, *location);
            // KiwiSDR's proxy lowercases the path (".../snd"); the receiver
            // behind it needs the stream name as sent.
            if (ascii_iequals(next.path, target.path)) next.path = target.path;
            target = std::move(next);
            sock_.reset();
            sock_.emplace(target.host, target.port);
        }
    }

private:
    // Returns the Location of a redirect, or nothing once upgraded.
    std::optional<std::string> handshake_once(const std::string& host, int port, const std::string& path) {
        std::array<uint8_t, 16> nonce{};
        random_bytes(nonce.data(), nonce.size());
        const std::string key = base64_encode(nonce.data(), nonce.size());
        const std::string expected_accept = web_socket_accept(key);

        std::string host_header = host;
        if (host_header.find(':') != std::string::npos &&
            !(host_header.size() >= 2 && host_header.front() == '[' && host_header.back() == ']')) {
            host_header = "[" + host_header + "]";
        }
        if (port != 80) host_header += ":" + std::to_string(port);

        std::string request;
        request.reserve(256);
        request += "GET ";
        request += path;
        request += " HTTP/1.1\r\n";
        request += "Host: ";
        request += host_header;
        request += "\r\n";
        request += "Upgrade: websocket\r\n";
        request += "Connection: Upgrade\r\n";
        request += "Sec-WebSocket-Key: ";
        request += key;
        request += "\r\n";
        request += "Sec-WebSocket-Version: 13\r\n";
        request += "User-Agent: ZeroDX/0.1\r\n";
        request += "\r\n";

        const Deadline deadline = Clock::now() + kHandshakeTimeout;
        sock_->write({reinterpret_cast<const uint8_t*>(request.data()), request.size()}, deadline);

        std::vector<uint8_t> response;
        response.reserve(1024);
        size_t header_end = std::string::npos;
        uint8_t chunk[2048];
        while (header_end == std::string::npos) {
            if (Clock::now() >= deadline) {
                throw std::runtime_error("KiwiSDR timeout: reading WebSocket handshake response");
            }
            const size_t got = sock_->read(chunk, deadline);
            response.insert(response.end(), chunk, chunk + got);
            const size_t search_from =
                response.size() >= got + 3 ? response.size() - got - 3 : 0;
            for (size_t i = search_from; i + 4 <= response.size(); ++i) {
                if (response[i] == '\r' && response[i + 1] == '\n' &&
                    response[i + 2] == '\r' && response[i + 3] == '\n') {
                    header_end = i;
                    break;
                }
            }
            if (header_end == std::string::npos) {
                if (response.size() > kMaxHandshakeBytes) {
                    throw std::runtime_error("KiwiSDR WebSocket handshake response too large");
                }
            } else if (header_end > kMaxHandshakeBytes) {
                throw std::runtime_error("KiwiSDR WebSocket handshake response too large");
            }
        }

        leftover_.assign(response.begin() + static_cast<std::ptrdiff_t>(header_end + 4),
                         response.end());
        leftover_pos_ = 0;

        const char* header_chars = reinterpret_cast<const char*>(response.data());
        const std::string_view header_view(header_chars, header_end);
        const size_t line_end = header_view.find("\r\n");
        const std::string_view status_line =
            (line_end == std::string_view::npos) ? header_view : header_view.substr(0, line_end);
        const size_t sp1 = status_line.find(' ');
        if (sp1 == std::string_view::npos) {
            throw std::runtime_error("KiwiSDR invalid WebSocket status line");
        }
        const std::string_view after_version = status_line.substr(sp1 + 1);
        const size_t sp2 = after_version.find(' ');
        const std::string_view code_view =
            (sp2 == std::string_view::npos) ? after_version : after_version.substr(0, sp2);
        if (code_view.size() != 3 || code_view[0] < '0' || code_view[0] > '9' ||
            code_view[1] < '0' || code_view[1] > '9' ||
            code_view[2] < '0' || code_view[2] > '9') {
            throw std::runtime_error("KiwiSDR invalid WebSocket status code");
        }
        const int status = (code_view[0] - '0') * 100 + (code_view[1] - '0') * 10 +
                           (code_view[2] - '0');

        std::vector<HttpHeader> headers;
        size_t pos = (line_end == std::string_view::npos) ? header_view.size() : line_end + 2;
        while (pos < header_view.size()) {
            size_t next = header_view.find("\r\n", pos);
            if (next == std::string_view::npos) next = header_view.size();
            const std::string_view line = header_view.substr(pos, next - pos);
            pos = next + 2;
            if (line.empty()) break;
            const size_t colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0) {
                throw std::runtime_error("KiwiSDR malformed WebSocket handshake header");
            }
            std::string name = to_lower_ascii(trim_ows(line.substr(0, colon)));
            if (name.empty()) {
                throw std::runtime_error("KiwiSDR malformed WebSocket handshake header name");
            }
            headers.push_back(HttpHeader{std::move(name), trim_ows(line.substr(colon + 1))});
        }

        if (status == 301 || status == 302 || status == 307 || status == 308) {
            const HttpHeader* location = nullptr;
            int count = 0;
            for (const auto& header : headers)
                if (header.name == "location") { location = &header; ++count; }
            if (count == 1 && !location->value.empty()) {
                leftover_.clear();
                return std::string(location->value);
            }
        }
        if (status != 101) {
            std::string message = "KiwiSDR WebSocket handshake rejected: ";
            message.append(status_line.data(), status_line.size());
            for (const auto& header : headers) {
                if (header.name == "location") {
                    message += " (Location: ";
                    message.append(header.value.data(), header.value.size());
                    message += ")";
                }
            }
            throw std::runtime_error(message);
        }
        if (!has_header_token(headers, "upgrade", "websocket")) {
            throw std::runtime_error("KiwiSDR WebSocket handshake missing Upgrade: websocket");
        }
        if (!has_header_token(headers, "connection", "upgrade")) {
            throw std::runtime_error("KiwiSDR WebSocket handshake missing Connection: Upgrade");
        }
        for (const auto& header : headers) {
            if (header.name == "sec-websocket-extensions" && !header.value.empty()) {
                throw std::runtime_error("KiwiSDR WebSocket negotiated unsupported extensions");
            }
        }
        int accept_count = 0;
        std::string_view accept_value;
        for (const auto& header : headers) {
            if (header.name == "sec-websocket-accept") {
                ++accept_count;
                accept_value = header.value;
            }
        }
        if (accept_count != 1) {
            throw std::runtime_error(
                "KiwiSDR WebSocket handshake has missing or duplicate Sec-WebSocket-Accept");
        }
        if (accept_value != std::string_view(expected_accept)) {
            throw std::runtime_error("KiwiSDR WebSocket handshake has invalid Sec-WebSocket-Accept");
        }
        return std::nullopt;
    }

public:
    void send_text(std::string_view text, Deadline deadline) {
        send_frame(0x1u, text, deadline);
    }

    bool wait_for_data(Deadline until) {
        return leftover_pos_ < leftover_.size() || sock_->readable(until);
    }

    std::span<const uint8_t> receive_message(Deadline deadline) {
        for (;;) {
            uint8_t base[2];
            read_exact(base, 2, deadline, "reading WebSocket frame header");
            const bool fin = (base[0] & 0x80u) != 0;
            const uint8_t rsv = base[0] & 0x70u;
            const uint8_t opcode = base[0] & 0x0Fu;
            const bool masked = (base[1] & 0x80u) != 0;
            uint64_t len = base[1] & 0x7Fu;

            if (rsv != 0) {
                throw std::runtime_error("KiwiSDR WebSocket protocol error: reserved bits set");
            }
            if (masked) {
                throw std::runtime_error("KiwiSDR WebSocket protocol error: masked server frame");
            }
            if (len == 126) {
                uint8_t ext[2];
                read_exact(ext, 2, deadline, "reading WebSocket frame length");
                len = (static_cast<uint64_t>(ext[0]) << 8) | static_cast<uint64_t>(ext[1]);
                if (len < 126) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: non-minimal frame length");
                }
            } else if (len == 127) {
                uint8_t ext[8];
                read_exact(ext, 8, deadline, "reading WebSocket frame length");
                if (ext[0] & 0x80u) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: invalid frame length");
                }
                len = 0;
                for (uint8_t b : ext) len = (len << 8) | static_cast<uint64_t>(b);
                if (len <= 0xFFFFu) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: non-minimal frame length");
                }
            }

            const bool control = (opcode & 0x08u) != 0;
            if (control) {
                if (!fin) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: fragmented control frame");
                }
                if (len > 125) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: oversized control frame");
                }
                std::array<uint8_t, 125> payload{};
                if (len != 0) {
                    read_exact(payload.data(), static_cast<size_t>(len), deadline,
                               "reading WebSocket control frame");
                }
                if (opcode == 0x9u) {
                    const std::string_view pv(reinterpret_cast<const char*>(payload.data()),
                                              static_cast<size_t>(len));
                    send_frame(0xAu, pv, Clock::now() + kWriteTimeout);
                    continue;
                }
                if (opcode == 0xAu) continue;
                if (opcode == 0x8u) {
                    if (len == 1) {
                        throw std::runtime_error(
                            "KiwiSDR WebSocket protocol error: invalid close payload");
                    }
                    const std::string_view pv(reinterpret_cast<const char*>(payload.data()),
                                              static_cast<size_t>(len));
                    close_best_effort(pv);
                    unsigned code = 0;
                    if (len >= 2) {
                        code = (static_cast<unsigned>(payload[0]) << 8) |
                               static_cast<unsigned>(payload[1]);
                    }
                    std::string message = "KiwiSDR disconnected";
                    if (len >= 2) message += " (close code " + std::to_string(code) + ")";
                    throw std::runtime_error(message);
                }
                throw std::runtime_error(
                    "KiwiSDR WebSocket protocol error: unknown control opcode");
            }

            if (len > kMaxMessageBytes) {
                throw std::runtime_error("KiwiSDR WebSocket message too large");
            }
            if (opcode == 0x1u || opcode == 0x2u) {
                if (fragmented_) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: new message during fragmentation");
                }
                message_.resize(static_cast<size_t>(len));
                if (len != 0) {
                    read_exact(message_.data(), static_cast<size_t>(len), deadline,
                               "reading WebSocket message");
                }
                if (fin) {
                    return std::span<const uint8_t>(message_.data(), message_.size());
                }
                fragmented_ = true;
                continue;
            }
            if (opcode == 0x0u) {
                if (!fragmented_) {
                    throw std::runtime_error(
                        "KiwiSDR WebSocket protocol error: unexpected continuation frame");
                }
                if (len > kMaxMessageBytes - message_.size()) {
                    throw std::runtime_error("KiwiSDR WebSocket message too large");
                }
                const size_t old_size = message_.size();
                message_.resize(old_size + static_cast<size_t>(len));
                if (len != 0) {
                    read_exact(message_.data() + old_size, static_cast<size_t>(len), deadline,
                               "reading WebSocket continuation");
                }
                if (fin) {
                    fragmented_ = false;
                    return std::span<const uint8_t>(message_.data(), message_.size());
                }
                continue;
            }
            throw std::runtime_error("KiwiSDR WebSocket protocol error: unknown opcode");
        }
    }

    void close_best_effort(std::string_view payload = {}) noexcept {
        try {
            send_frame(0x8u, payload, Clock::now() + kCloseTimeout);
        } catch (...) {
        }
    }

private:
    void read_exact(uint8_t* dst, size_t cap, Deadline deadline, const char*) {
        if (leftover_pos_ < leftover_.size()) {
            const size_t avail = leftover_.size() - leftover_pos_;
            const size_t n = std::min(avail, cap);
            std::memcpy(dst, leftover_.data() + leftover_pos_, n);
            leftover_pos_ += n;
            if (leftover_pos_ == leftover_.size()) {
                leftover_.clear();
                leftover_pos_ = 0;
            }
            dst += n;
            cap -= n;
        }
        sock_->read_exact({dst, cap}, deadline);
    }

    void send_frame(uint8_t opcode, std::string_view payload, Deadline deadline) {
        const size_t len = payload.size();
        if (len > kMaxMessageBytes) {
            throw std::runtime_error("KiwiSDR WebSocket frame too large to send");
        }
        std::vector<uint8_t> frame;
        frame.reserve(14 + len);
        frame.push_back(static_cast<uint8_t>(0x80u | (opcode & 0x0Fu)));
        if (len <= 125) {
            frame.push_back(static_cast<uint8_t>(0x80u | len));
        } else if (len <= 0xFFFFu) {
            frame.push_back(static_cast<uint8_t>(0x80u | 126u));
            frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
            frame.push_back(static_cast<uint8_t>(len & 0xFFu));
        } else {
            frame.push_back(static_cast<uint8_t>(0x80u | 127u));
            const uint64_t len64 = static_cast<uint64_t>(len);
            for (int i = 7; i >= 0; --i) {
                frame.push_back(static_cast<uint8_t>((len64 >> (8 * i)) & 0xFFu));
            }
        }
        std::array<uint8_t, 4> mask{};
        random_bytes(mask.data(), mask.size());
        frame.insert(frame.end(), mask.begin(), mask.end());
        const size_t data_offset = frame.size();
        frame.resize(data_offset + len);
        for (size_t i = 0; i < len; ++i) {
            frame[data_offset + i] = static_cast<uint8_t>(payload[i]) ^ mask[i & 3u];
        }
        sock_->write(frame, deadline);
    }

    std::optional<Tcp> sock_;
    std::vector<uint8_t> leftover_;
    size_t leftover_pos_ = 0;
    std::vector<uint8_t> message_;
    bool fragmented_ = false;
};

} // namespace

KiwiRedirect kiwi_redirect(const std::string& host, int port, std::string_view location) {
    const std::string shown(location.substr(0, 160));
    auto refuse = [&](const std::string& why) -> KiwiRedirect {
        throw std::runtime_error("KiwiSDR redirected to " + shown + "; not followed: " + why);
    };
    // The path goes into the next request line: printable ASCII, no spaces,
    // no client-side fragment.
    auto valid_path = [](std::string_view path) {
        if (path.empty() || path.front() != '/') return false;
        for (char c : path) if (c <= ' ' || c > '~' || c == '#') return false;
        return true;
    };
    if (location.starts_with('/')) {
        if (location.starts_with("//") || !valid_path(location)) return refuse("invalid path");
        return {host, port, std::string(location)};
    }
    const size_t colon = location.find("://");
    if (colon == std::string_view::npos) return refuse("not an absolute ws/http address");
    const std::string scheme = to_lower_ascii(location.substr(0, colon));
    if (scheme == "https" || scheme == "wss") return refuse("encrypted connections are not supported");
    if (scheme != "http" && scheme != "ws") return refuse("unsupported scheme");
    const std::string_view rest = location.substr(colon + 3);
    const size_t slash = rest.find('/');
    const std::string_view authority = rest.substr(0, slash);
    const std::string_view path = slash == std::string_view::npos ? std::string_view("/") : rest.substr(slash);
    if (authority.find_first_of("@?#[]") != std::string_view::npos) return refuse("unsupported address");
    if (!valid_path(path)) return refuse("invalid path");
    const size_t port_colon = authority.find(':');
    const std::string_view next_host = authority.substr(0, port_colon);
    int next_port = 80;
    if (port_colon != std::string_view::npos) {
        int64_t parsed = 0;
        if (!parse_i64(authority.substr(port_colon + 1), parsed) || parsed < 1 || parsed > 65535)
            return refuse("invalid port");
        next_port = int(parsed);
    }
    const std::string from_id = kiwi_proxy_id(host), to_id = kiwi_proxy_id(next_host);
    if (from_id.empty() || from_id != to_id)
        return refuse("a different host; add it as a receiver yourself if you trust it");
    return {to_lower_ascii(next_host), next_port, std::string(path)};
}

namespace {

std::string describe_badp(std::string_view value) {
    int64_t code = -1;
    (void)parse_i64(value, code);
    switch (code) {
    case 1:
        return "KiwiSDR authentication failed (bad password or no free channel without password)";
    case 2:
        return "KiwiSDR cannot determine local interface address yet; retry";
    case 3:
        return "KiwiSDR connection not allowed from this IP address";
    case 4:
        return "KiwiSDR has no admin password set";
    case 5:
        return "KiwiSDR does not allow multiple connections from the same IP address";
    case 6:
        return "KiwiSDR database update in progress; retry later";
    case 7:
        return "KiwiSDR already has an admin connection open";
    default:
        return "KiwiSDR authentication rejected (badp=" + std::string(value) + ")";
    }
}

int16_t read_sample(const uint8_t* data, bool little_endian) {
    const uint16_t lo = data[little_endian ? 0 : 1];
    const uint16_t hi = data[little_endian ? 1 : 0];
    return std::bit_cast<int16_t>(static_cast<uint16_t>((hi << 8) | lo));
}

template <typename Sink>
class KiwiReceiver {
    static constexpr bool kIq = std::is_same_v<Sink, IqSink>;
    using Sample = std::conditional_t<kIq, std::complex<float>, int16_t>;

public:
    KiwiReceiver(const KiwiConfig& config, Sink sink, KiwiClock clock = {})
        : config_(config), sink_(std::move(sink)), clock_(std::move(clock)), ws_(config) {}

    void run() {
        ws_.handshake(config_.host, config_.port);

        const bool use_password = !config_.password.empty();
        std::string auth = use_password ? "SET auth t=prot p=" : "SET auth t=kiwi p=";
        if (use_password) auth += url_encode(config_.password);
        send_command(auth);

        setup_deadline_ = Clock::now() + kSetupTimeout;
        Deadline next_keepalive = Clock::now() + kKeepaliveInterval;

        for (;;) {
            Clock::time_point now = Clock::now();
            const Deadline active_deadline =
                streaming_ ? (last_samples_ + kIdleTimeout) : setup_deadline_;
            if (now >= active_deadline) {
                if (!streaming_) throw std::runtime_error("KiwiSDR setup timed out");
                throw std::runtime_error(kIq ? "KiwiSDR IQ stream timed out"
                                             : "KiwiSDR audio stream timed out");
            }
            if (now >= next_keepalive) {
                send_command("SET keepalive");
                next_keepalive = Clock::now() + kKeepaliveInterval;
            }

            const Deadline wait_until = std::min(active_deadline, next_keepalive);
            if (!ws_.wait_for_data(wait_until)) continue;

            const Deadline frame_deadline =
                std::min(active_deadline, Clock::now() + kFrameReadTimeout);
            const std::span<const uint8_t> message = ws_.receive_message(frame_deadline);
            if (message.size() < 3) {
                throw std::runtime_error("KiwiSDR WebSocket message too short");
            }
            if (std::memcmp(message.data(), "MSG", 3) == 0) {
                process_msg(message);
                if (have_audio_rate_ && !ar_ok_sent_) {
                    send_command("SET AR OK in=" + std::to_string(audio_rate_) + " out=44100");
                    ar_ok_sent_ = true;
                }
                if (have_sample_rate_ && !setup_sent_) send_setup();
            } else if (std::memcmp(message.data(), "SND", 3) == 0) {
                if (!process_snd(message)) {
                    static constexpr char kNormalClose[] = {0x03, static_cast<char>(0xE8)};
                    ws_.close_best_effort(std::string_view(kNormalClose, sizeof(kNormalClose)));
                    return;
                }
            }
        }
    }

private:
    void send_command(std::string_view command) {
        ws_.send_text(command, Clock::now() + kWriteTimeout);
    }

    void send_setup() {
        int64_t baseband_hz = static_cast<int64_t>(config_.frequency_hz);
        if (have_freq_offset_ && freq_offset_khz_ > 0.0) {
            const int64_t offset_hz =
                static_cast<int64_t>(std::llround(freq_offset_khz_ * 1000.0));
            baseband_hz -= offset_hz;
        }
        if (baseband_hz < 0) {
            throw std::runtime_error("KiwiSDR frequency is outside the receiver tuning range");
        }
        if (have_bandwidth_ && bandwidth_hz_ > 0 && baseband_hz > bandwidth_hz_) {
            throw std::runtime_error(
                "KiwiSDR baseband frequency " + std::to_string(baseband_hz) +
                " Hz is outside receiver range 0.." + std::to_string(bandwidth_hz_) + " Hz");
        }

        send_command("SET ident_user=ZeroDX");
        send_command("SET compression=0");
        send_command("SET squelch=0 max=0");
        const char* tune = kIq ? "SET mod=iq low_cut=-5000 high_cut=5000 freq="
                               : "SET mod=usb low_cut=100 high_cut=3100 freq=";
        send_command(tune + format_khz_3(baseband_hz));
        send_command("SET agc=1 hang=0 thresh=-100 slope=6 decay=1000 manGain=50");
        send_command("SET keepalive");
        setup_sent_ = true;
    }

    void process_msg(std::span<const uint8_t> message) {
        if (message.size() < 4 || std::memcmp(message.data(), "MSG ", 4) != 0) {
            throw std::runtime_error("KiwiSDR invalid MSG frame");
        }
        const char* chars = reinterpret_cast<const char*>(message.data() + 4);
        std::string_view rest(chars, message.size() - 4);
        while (!rest.empty()) {
            const size_t space = rest.find(' ');
            const std::string_view token =
                (space == std::string_view::npos) ? rest : rest.substr(0, space);
            rest = (space == std::string_view::npos) ? std::string_view{} : rest.substr(space + 1);
            if (token.empty()) continue;
            const size_t eq = token.find('=');
            const std::string_view key =
                (eq == std::string_view::npos) ? token : token.substr(0, eq);
            const std::string_view value =
                (eq == std::string_view::npos) ? std::string_view{} : token.substr(eq + 1);
            handle_msg_item(key, value);
        }
    }

    void handle_msg_item(std::string_view key, std::string_view value) {
        // too_busy=N at connect: all N channels are in use. Once streaming
        // (about 10 s in) the firmware has classified this client as a
        // non-browser app and refuses it when the owner's app limit, N here,
        // is reached; 0 means no apps at all (KiwiSDR support/stats.cpp,
        // ext_api_nchans). Its reference client kiwirecorder is cut the same way.
        if (key == "too_busy") {
            if (streaming_) {
                int64_t apps = 0;
                parse_i64(value, apps);
                throw std::runtime_error(std::string(owner_refused) +
                    (apps > 0 ? ": its " + std::to_string(apps) + " app channels are in use" : " (owner setting)"));
            }
            throw std::runtime_error("KiwiSDR is busy (no free receiver channels)");
        }
        if (key == "badp") {
            int64_t code = 0;
            if (!parse_i64(value, code) || code != 0) {
                throw std::runtime_error(describe_badp(value));
            }
            return;
        }
        if (key == "down") {
            throw std::runtime_error("KiwiSDR is down or connections are disabled");
        }
        if (key == "reason_disabled") {
            if (!value.empty()) {
                throw std::runtime_error("KiwiSDR connections disabled: " + std::string(value));
            }
            return;
        }
        if (key == "redirect") {
            throw std::runtime_error("KiwiSDR requested redirect to " + std::string(value));
        }
        if (key == "ip_limit") {
            throw std::runtime_error("KiwiSDR IP connection time limit exceeded");
        }
        if (key == "monitor") {
            throw std::runtime_error("KiwiSDR placed connection in monitor mode (busy)");
        }
        if (key == "wb_only") {
            throw std::runtime_error("KiwiSDR requires a wideband connection");
        }
        if (key == "exclusive_use") {
            throw std::runtime_error("KiwiSDR is reserved for exclusive use");
        }
        if (key == "camp_disconnect") {
            throw std::runtime_error("KiwiSDR camp connection closed");
        }
        if (key == "password_timeout") {
            throw std::runtime_error("KiwiSDR authentication timed out");
        }
        if (key == "kiwi_kick") {
            throw std::runtime_error("KiwiSDR kicked the connection");
        }
        if (key == "freq_offset") {
            double khz = 0.0;
            if (!parse_double(value, khz)) {
                throw std::runtime_error("KiwiSDR invalid freq_offset");
            }
            freq_offset_khz_ = khz;
            have_freq_offset_ = true;
            return;
        }
        if (key == "bandwidth") {
            double hz = 0.0;
            if (parse_double(value, hz) && hz > 0.0) {
                bandwidth_hz_ = static_cast<int64_t>(std::llround(hz));
                have_bandwidth_ = true;
            }
            return;
        }
        if (key == "audio_rate") {
            int64_t rate = 0;
            if (!parse_i64(value, rate) || rate <= 0) {
                throw std::runtime_error("KiwiSDR invalid audio_rate");
            }
            audio_rate_ = rate;
            have_audio_rate_ = true;
            return;
        }
        if (key == "sample_rate") {
            double rate = 0.0;
            if (!parse_double(value, rate) || !(rate > 0.0) || !std::isfinite(rate)) {
                throw std::runtime_error("KiwiSDR invalid sample_rate");
            }
            sample_rate_ = rate;
            have_sample_rate_ = true;
            return;
        }
        // Configuration and informational keys are ignored.
    }

    bool process_snd(std::span<const uint8_t> message) {
        constexpr size_t kSndHeader = 10;
        // KiwiClient reads the stereo GPS prefix as <BBII: solution age,
        // padding, GPS seconds-of-week and fractional nanoseconds.
        constexpr size_t kGpsHeader = 10;
        constexpr size_t kHeader = kSndHeader + (kIq ? kGpsHeader : 0);
        constexpr size_t kSampleBytes = kIq ? 4 : 2;
        if (message.size() < kSndHeader) {
            throw std::runtime_error("KiwiSDR SND packet too short");
        }
        if (!setup_sent_ || !have_sample_rate_) return true;
        const uint8_t flags = message[3];
        const bool compressed = (flags & 0x10u) != 0;
        const bool stereo = (flags & 0x08u) != 0;
        // The server can have packets in flight when our setup commands arrive.
        if (!streaming_ && (compressed || stereo != kIq)) return true;
        if (compressed) {
            throw std::runtime_error(kIq
                ? "KiwiSDR sent compressed SND data; uncompressed IQ was requested"
                : "KiwiSDR sent compressed SND audio; uncompressed PCM16 was requested");
        }
        if (stereo != kIq) {
            throw std::runtime_error(kIq ? "KiwiSDR sent mono SND audio for IQ mode"
                                         : "KiwiSDR sent stereo SND audio for USB mode");
        }
        if (message.size() < kHeader) {
            throw std::runtime_error("KiwiSDR SND IQ packet is missing its GPS header");
        }
        const size_t data_bytes = message.size() - kHeader;
        if (data_bytes % kSampleBytes != 0) {
            throw std::runtime_error(kIq ? "KiwiSDR SND packet has an incomplete IQ sample"
                                         : "KiwiSDR SND packet has odd PCM16 byte count");
        }
        if (data_bytes == 0) return true;

        const uint32_t seq = static_cast<uint32_t>(message[4]) |
                             (static_cast<uint32_t>(message[5]) << 8) |
                             (static_cast<uint32_t>(message[6]) << 16) |
                             (static_cast<uint32_t>(message[7]) << 24);
        samples_.resize(data_bytes / kSampleBytes);
        const bool little_endian = (flags & 0x80u) != 0;
        const uint8_t* src = message.data() + kHeader;
        for (auto& sample : samples_) {
            if constexpr (kIq) {
                constexpr float kScale = 1.0f / 32768.0f;
                sample = {read_sample(src, little_endian) * kScale,
                          read_sample(src + 2, little_endian) * kScale};
            } else {
                sample = read_sample(src, little_endian);
            }
            src += kSampleBytes;
        }
        last_samples_ = Clock::now();
        streaming_ = true;
        if constexpr (kIq) {
            if (clock_) {
                const auto word = [&](size_t at) {
                    const uint8_t* p = message.data() + kSndHeader + at;
                    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
                };
                const auto arrival = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                return deliver(seq, kiwi_gps_utc_ns(message[kSndHeader], word(2), word(6), samples_.size(),
                                                    sample_rate_, arrival));
            }
        }
        return sink_(seq, sample_rate_, std::span<const Sample>(samples_));
    }

    // The first packet carries no time: hold it and date it from the next.
    bool deliver(uint32_t seq, std::optional<int64_t> time) {
        if (!time && !first_seen_) {
            first_seen_ = true;
            held_ = samples_;
            held_seq_ = seq;
            return true;
        }
        first_seen_ = true;
        if (held_seq_) {
            const uint32_t held = *held_seq_;
            held_seq_.reset();
            if (time && seq == held + 1u)
                clock_(held, *time - std::llround(double(held_.size()) * 1e9 / sample_rate_));
            if (!sink_(held, sample_rate_, std::span<const Sample>(held_))) return false;
        }
        if (time) clock_(seq, *time);
        return sink_(seq, sample_rate_, std::span<const Sample>(samples_));
    }

    const KiwiConfig& config_;
    Sink sink_;
    KiwiClock clock_;
    WsConnection ws_;
    std::vector<Sample> samples_;
    std::vector<Sample> held_;
    std::optional<uint32_t> held_seq_;
    bool first_seen_ = false;
    bool setup_sent_ = false;
    bool ar_ok_sent_ = false;
    bool have_audio_rate_ = false;
    int64_t audio_rate_ = 0;
    bool have_sample_rate_ = false;
    double sample_rate_ = 0.0;
    bool have_bandwidth_ = false;
    int64_t bandwidth_hz_ = 0;
    double freq_offset_khz_ = 0.0;
    bool have_freq_offset_ = false;
    bool streaming_ = false;
    Deadline setup_deadline_ = Clock::now();
    Deadline last_samples_ = Clock::now();
};

template <typename Sink>
void receive(const KiwiConfig& config, Sink sink, KiwiClock clock = {}) {
    if (config.host.empty()) throw std::runtime_error("KiwiSDR host is empty");
    if (config.port <= 0 || config.port > 65535) {
        throw std::runtime_error("KiwiSDR port is out of range");
    }
    if (config.frequency_hz <= 0) {
        throw std::runtime_error("KiwiSDR frequency must be positive");
    }
    if (!sink) {
        throw std::runtime_error(std::is_same_v<Sink, IqSink>
            ? "KiwiSDR IQ sink is empty" : "KiwiSDR audio sink is empty");
    }

    KiwiReceiver receiver(config, std::move(sink), std::move(clock));
    receiver.run();
}

} // namespace

std::optional<int64_t> kiwi_gps_utc_ns(uint8_t age, uint32_t gps_sec, uint32_t gps_nsec, size_t samples,
                                       double rate, int64_t arrival_utc_ns) {
    constexpr int64_t second = 1'000'000'000, week = 604'800 * second;
    constexpr int64_t gps_epoch = 315'964'800 * second; // 1980-01-06T00:00:00Z
    constexpr int64_t leap = 18 * second;               // GPS - UTC since 2017-01-01
    if ((gps_sec == 0 && gps_nsec == 0) || age >= 252 || gps_sec >= 604'800 || gps_nsec >= second ||
        !std::isfinite(rate) || rate <= 0 || arrival_utc_ns <= gps_epoch)
        return std::nullopt;
    const int64_t arrival_gps = arrival_utc_ns - gps_epoch + leap;
    int64_t gps = arrival_gps - arrival_gps % week + int64_t(gps_sec) * second + gps_nsec;
    if (gps - arrival_gps > week / 2) gps -= week;
    else if (arrival_gps - gps > week / 2) gps += week;
    const int64_t first = gps + gps_epoch - leap;
    const int64_t end = first + std::llround(double(samples) * 1e9 / rate);
    if (end - arrival_utc_ns > 5 * second || arrival_utc_ns - end > 5 * second) return std::nullopt;
    return first;
}

void receive_kiwi(const KiwiConfig& config, AudioSink sink) {
    receive(config, std::move(sink));
}

void receive_kiwi_iq(const KiwiConfig& config, IqSink sink, KiwiClock clock) {
    receive(config, std::move(sink), std::move(clock));
}

} // namespace zdx
