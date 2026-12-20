#include "core/kiwi/kiwi.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

using namespace zdx;

namespace {
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

std::string refused(const std::string& host, std::string_view location) {
    try {
        const auto r = kiwi_redirect(host, 8073, location);
        throw std::logic_error("followed " + std::string(location) + " to " + r.host);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
}

// GPS time of an IQ packet's first sample (kiwi_gps_utc_ns).
void gps_time() {
    constexpr int64_t s = 1'000'000'000;
    // Captured from jk1lot on 2026-12-20: age 2, 51020.805814998 s into the
    // GPS week, 512 samples, received at Unix 1797775802.968770 (Mac on NTP).
    const int64_t arrival = 1'797'775'802'968'770'000;
    const auto first = kiwi_gps_utc_ns(2, 51020, 805814998, 512, 12000, arrival);
    // GPS week 2450 starts at Unix 1797724800 + 18 s leap; 51020.805814998 - 18.
    require(first && *first == 1'797'724'800 * s + 51002 * s + 805814998, "captured stamp");
    const int64_t end = *first + 512 * s / 12000;
    require(arrival - end > 0 && arrival - end < s / 5, "captured stamp arrives about 120 ms later");
    require(!kiwi_gps_utc_ns(0, 0, 0, 512, 12000, arrival), "zeros: first packet or withheld");
    require(!kiwi_gps_utc_ns(255, 51020, 805814998, 512, 12000, arrival), "255: no GPS clock");
    require(!kiwi_gps_utc_ns(252, 51020, 805814998, 512, 12000, arrival), "252: capped age, staleness unknown");
    require(kiwi_gps_utc_ns(251, 51020, 805814998, 512, 12000, arrival) == first, "age below the cap");
    // UTC instead of GPS time from a server would be 18 s off: refused.
    require(!kiwi_gps_utc_ns(2, 51002, 805814998, 512, 12000, arrival), "UTC-labelled stamp");
    require(kiwi_gps_utc_ns(2, 51020, 805814998, 512, 12000, arrival + 4 * s) == first, "4 s late");
    require(!kiwi_gps_utc_ns(2, 51020, 805814998, 512, 12000, arrival + 6 * s), "6 s late");
    require(!kiwi_gps_utc_ns(2, 51026, 805814998, 512, 12000, arrival), "6 s early");
    require(!kiwi_gps_utc_ns(2, 604800, 0, 512, 12000, arrival) && !kiwi_gps_utc_ns(2, 1, s, 512, 12000, arrival),
            "out-of-range fields");
    // Across the week boundary: stamped at the end of the old week, received
    // 1 s into the new one (GPS week 2451 starts at Unix 1798329600 + 18 s leap).
    const int64_t week_start = (1'798'329'600 - 18) * s;
    require(kiwi_gps_utc_ns(1, 604799, 500000000, 512, 12000, week_start + s) ==
                week_start - s / 2, "stamp from the previous week");
    require(kiwi_gps_utc_ns(1, 0, 400000000, 512, 12000, week_start - s / 2) == week_start + 4 * s / 10,
            "stamp from the next week");
}
}

int main() try {
    gps_time();
    // The two hops public proxy receivers answered with on 19 December 2026.
    auto a = kiwi_redirect("21818.proxy.kiwisdr.com", 8073, "http://21818.proxy2.kiwisdr.com/ws/kiwi/1/snd");
    require(a.host == "21818.proxy2.kiwisdr.com" && a.port == 80 && a.path == "/ws/kiwi/1/snd", "first proxy hop");
    auto b = kiwi_redirect(a.host, a.port, "http://21818.proxy2.kiwisdr.com:8073/ws/kiwi/1/snd");
    require(b.port == 8073 && b.path == "/ws/kiwi/1/snd", "second proxy hop");
    auto c = kiwi_redirect("Rx-7.PROXY.kiwisdr.com", 8073, "ws://rx-7.proxy3.KiwiSDR.com:8074/ws/kiwi/2/SND");
    require(c.host == "rx-7.proxy3.kiwisdr.com" && c.port == 8074, "case-insensitive proxy hop");
    auto d = kiwi_redirect("kiwi.example.org", 8073, "/ws/kiwi/3/SND");
    require(d.host == "kiwi.example.org" && d.port == 8073 && d.path == "/ws/kiwi/3/SND", "relative path on same host");

    // Anything that could hand the password to another server is refused.
    for (const char* location : {
             "http://127.0.0.1:8073/ws/kiwi/1/SND",                       // not a proxy
             "http://999.proxy2.kiwisdr.com/ws/kiwi/1/SND",               // another receiver
             "http://x21818.proxy2.kiwisdr.com/ws/kiwi/1/SND",            // label prefix
             "http://a.21818.proxy2.kiwisdr.com/ws/kiwi/1/SND",           // extra label
             "http://21818.proxy2.kiwisdr.com.evil.net/ws/kiwi/1/SND",    // suffix trick
             "http://21818.proxy2.kiwisdr.com@evil.net/ws/kiwi/1/SND",    // user information
             "http://evil.net@21818.proxy2.kiwisdr.com/ws/kiwi/1/SND",    // user information
             "http://21818.proxyx.kiwisdr.com/ws/kiwi/1/SND",             // not proxyN
             "//21818.proxy2.kiwisdr.com/ws/kiwi/1/SND",                  // scheme-relative
             "ftp://21818.proxy2.kiwisdr.com/ws/kiwi/1/SND",
             "http://21818.proxy2.kiwisdr.com:0/ws/kiwi/1/SND",
             "http://21818.proxy2.kiwisdr.com/ws/kiwi/1/SND\r\nX: 1",     // request injection
             "/ws/kiwi/1/SND HTTP/1.1",
             "/ws/kiwi/1/SND#frag",                                       // fragment
             "http://21818.proxy2.kiwisdr.com/ws/kiwi/1/SND#frag"}) {
        const auto why = refused("21818.proxy.kiwisdr.com", location);
        require(why.find("not followed") != std::string::npos, why);
    }
    require(refused("kiwi.example.org", "http://kiwi.example.org.proxy2.kiwisdr.com/ws/kiwi/1/SND")
                .find("different host") != std::string::npos, "redirect from a plain host into the proxy");
    require(refused("21818.proxy.kiwisdr.com", "https://21818.proxy2.kiwisdr.com/ws/kiwi/1/SND")
                .find("encrypted") != std::string::npos, "https must explain the missing TLS support");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
