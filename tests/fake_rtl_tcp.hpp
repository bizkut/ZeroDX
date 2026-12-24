#pragma once
// A local rtl_tcp server for UI tests: real-time paced CU8 with AM carriers at
// fixed RF frequencies relative to each tuning request, plus a DC spike.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <functional>
#include <map>
#include <numbers>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

struct FakeRtlTcp {
    static constexpr int rate=240000;
    // Stream rate; set before the first connection. Wide scans use more.
    int pace=rate;
    // Stream at the rate the client asks for, as a dongle does.
    bool follow=false;
    // RF Hz -> carrier amplitude (noise sigma 0.04 per component, full scale 1).
    std::map<int64_t,double> stations;
    int fd=-1, port=0;
    std::atomic<int> connections{0};
    std::atomic<uint32_t> last_center{0}, last_rate{0};
    std::atomic<bool> done{false};
    // Optional extra signal: sample n of the stream (from 0 per connection)
    // and the requested center frequency in Hz.
    using Signal=std::function<std::complex<double>(uint64_t n,uint32_t center)>;
    Signal signal;
    std::jthread thread;
    explicit FakeRtlTcp(std::map<int64_t,double> on_air,Signal extra={}) : stations(std::move(on_air)),signal(std::move(extra)) {
        fd=socket(AF_INET,SOCK_STREAM,0);
        sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if (bind(fd,(sockaddr*)&a,sizeof a) || listen(fd,4)) throw std::runtime_error("bind");
        socklen_t n=sizeof a; getsockname(fd,(sockaddr*)&a,&n); port=ntohs(a.sin_port);
        thread=std::jthread([this]{ while (!done) serve(); });
    }
    ~FakeRtlTcp() { done=true; shutdown(fd,SHUT_RDWR); close(fd); }
    void serve() {
        const int c=accept(fd,nullptr,nullptr);
        if (c<0) return;
        ++connections;
        const uint8_t header[12]{'R','T','L','0',0,0,0,5,0,0,0,0};
        send(c,header,sizeof header,MSG_NOSIGNAL);
        uint32_t center=0;
        for (uint8_t cmd[5]; !center && recv(c,cmd,5,MSG_WAITALL)==5;) {
            const uint32_t value=uint32_t(cmd[1])<<24|uint32_t(cmd[2])<<16|uint32_t(cmd[3])<<8|cmd[4];
            if (cmd[0]==1) center=value;
            if (cmd[0]==2) last_rate=value;
        }
        last_center=center;
        if (follow && last_rate) pace=int(last_rate.load());
        std::mt19937 rng(center);
        std::normal_distribution<float> noise(0,0.04f);
        std::vector<uint8_t> block(32768);
        const auto start=std::chrono::steady_clock::now();
        for (uint64_t n=0; center && !done;) {
            // Real-time pacing, as from a receiver.
            std::this_thread::sleep_until(start+std::chrono::microseconds(n*1000000/uint64_t(pace)));
            for (size_t i=0;i<block.size();i+=2,++n) {
                const double t=double(n)/pace;
                std::complex<double> v{noise(rng)+0.05,noise(rng)};
                for (auto [hz,a]:stations)
                    v+=a*(1+0.6*std::sin(2*std::numbers::pi*700*t))*std::polar(1.0,2*std::numbers::pi*(double(hz)-center)*t);
                if (signal) v+=signal(n,center);
                block[i]=uint8_t(std::clamp(std::lround(127.5+127.5*v.real()),0L,255L));
                block[i+1]=uint8_t(std::clamp(std::lround(127.5+127.5*v.imag()),0L,255L));
            }
            if (send(c,block.data(),block.size(),MSG_NOSIGNAL)<=0) break;
        }
        close(c);
    }
};
