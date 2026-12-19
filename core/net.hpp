#pragma once

#include <chrono>
#include <cstdint>
#include <span>
#include <stop_token>
#include <stdexcept>
#include <string>

namespace zdx {

class TransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TransportCancelled : public std::exception {
public:
    const char* what() const noexcept override { return "receiver transport cancelled"; }
};

// Applies to Tcp operations on this thread; public-only checks the actual
// resolved address before connect, not just the hostname.
class TcpStopScope {
public:
    explicit TcpStopScope(std::stop_token stop, bool public_only = false);
    ~TcpStopScope();
    TcpStopScope(const TcpStopScope&) = delete;
    TcpStopScope& operator=(const TcpStopScope&) = delete;
private:
    std::stop_token previous_;
    bool previous_public_only_;
};

class Tcp {
public:
    using Deadline = std::chrono::steady_clock::time_point;
    Tcp(const std::string& host, int port);
    ~Tcp();
    Tcp(const Tcp&) = delete;
    Tcp& operator=(const Tcp&) = delete;
    bool readable(Deadline deadline) const;
    void write(std::span<const uint8_t> bytes, Deadline deadline = timeout());
    size_t read(std::span<uint8_t> bytes, Deadline deadline = timeout());
    void read_exact(std::span<uint8_t> bytes, Deadline deadline = timeout());
private:
    static Deadline timeout() { return std::chrono::steady_clock::now() + std::chrono::seconds(5); }
    int fd_ = -1;
};

} // namespace zdx
