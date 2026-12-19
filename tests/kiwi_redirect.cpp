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
}

int main() try {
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
