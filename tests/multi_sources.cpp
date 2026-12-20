#include "core/discovery.hpp"
#include "core/live_multi.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace zdx;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Receiver spy_profile() {
    Receiver r;
    r.source = Source::Spy;
    r.id = "bench";
    r.name = "Local 20 m IQ";
    r.host = "127.0.0.1";
    r.port = 5555;
    return r;
}

Receiver public_spy() {
    auto r = spy_profile();
    r.id = "spy:public.example:5555";
    r.host = "public.example";
    r.public_directory = true;
    r.idle = true;
    r.can_control = true;
    r.bandwidth = 40000;
    r.session_seconds = 250;
    r.low = 0;
    r.high = 30000000;
    return r;
}

Receiver rtl_profile(Source source, uint32_t rate) {
    Receiver r;
    r.source = source;
    r.id = source == Source::Usb ? "usb:serial:1" : "rtl:lan:1234";
    r.host = source == Source::Usb ? "serial:1" : "rtl.local";
    r.port = 1234;
    r.hf_verified = true;
    r.low = 0;
    r.high = 30000000;
    r.rtl.rate = rate;
    return r;
}

void filters() {
    const Request auto_request;
    const auto& band20 = multi_bands[0];
    const auto& manual = spy_profile();
    require(multi_receivers(auto_request, {manual}, band20).size() == 1,
            "saved Spy profile with default bandwidth was rejected");

    {
        Receiver kiwi = manual;
        kiwi.source = Source::Kiwi;
        require(multi_receivers(auto_request, {kiwi}, band20).empty(), "Kiwi entered live multi");
    }
    Receiver public_rx = public_spy();
    require(multi_receivers(auto_request, {public_rx}, band20).size() == 1, "eligible public Spy rejected");
    for (auto mutate : {+[](Receiver& r) { r.idle = false; },
                        +[](Receiver& r) { r.capacity = 2; },
                        +[](Receiver& r) { r.can_control = false; },
                        +[](Receiver& r) { r.can_control.reset(); },
                        +[](Receiver& r) { r.bandwidth = 39999; },
                        +[](Receiver& r) { r.bandwidth = 0; },
                        +[](Receiver& r) { r.session_seconds = 249; },
                        +[](Receiver& r) { r.hf_verified = false; },
                        +[](Receiver& r) { r.low = 14073801; },
                        +[](Receiver& r) { r.high = 14098999; }}) {
        Receiver bad = public_rx;
        mutate(bad);
        require(multi_receivers(auto_request, {bad}, band20).empty(), "ineligible public Spy accepted");
    }
    Receiver unlimited = public_rx;
    unlimited.session_seconds = 0;
    require(multi_receivers(auto_request, {unlimited}, band20).size() == 1, "unlimited public session rejected");

    auto usb = rtl_profile(Source::Usb, 240000);
    auto tcp = rtl_profile(Source::RtlTcp, 1024000);
    require(multi_receivers(auto_request, {tcp}, band20).size() == 1, "verified RTL tcp rejected");
    for (auto mutate : {+[](Receiver& r) { r.hf_verified = false; },
                        +[](Receiver& r) { r.rtl.rate = 39999; },
                        +[](Receiver& r) { r.rtl.rate = 24000; },
                        +[](Receiver& r) { r.low = 14073801; },
                        +[](Receiver& r) { r.high = 14098999; },
                        +[](Receiver& r) { r.session_seconds = 249; },
                        +[](Receiver& r) { r.available = false; }}) {
        Receiver bad = tcp;
        mutate(bad);
        require(multi_receivers(auto_request, {bad}, band20).empty(), "ineligible RTL receiver accepted");
    }

    // Each band requires coverage of its own union of channel passbands; a
    // 20 m receiver does not qualify for 40 m and vice versa.
    const auto& band40 = multi_bands[1];
    const auto& band30 = multi_bands[2];
    Receiver rx20 = public_rx;
    rx20.low = 14073800;
    rx20.high = 14099000;
    require(multi_receivers(auto_request, {rx20}, band40).empty(),
            "20 m coverage accepted on 40 m");
    require(multi_receivers(auto_request, {rx20}, band30).empty(),
            "20 m coverage accepted on 30 m");
    Receiver rx40 = public_rx;
    rx40.low = 7038400;
    rx40.high = 7081400;
    require(multi_receivers(auto_request, {rx40}, band40).size() == 1,
            "40 m coverage rejected");
    Receiver narrow40 = rx40;
    narrow40.low = 7038401;
    require(multi_receivers(auto_request, {narrow40}, band40).empty(),
            "40 m lower passband margin ignored");
    narrow40 = rx40;
    narrow40.high = 7081399;
    require(multi_receivers(auto_request, {narrow40}, band40).empty(),
            "40 m upper passband margin ignored");
    Receiver rx30 = public_rx;
    rx30.low = 10129800;
    rx30.high = 10143400;
    require(multi_receivers(auto_request, {rx30}, band30).size() == 1,
            "30 m coverage rejected");

    Request local_only;
    local_only.policy = Policy::LocalOnly;
    require(multi_receivers(local_only, {tcp, usb}, band20).size() == 1 &&
            multi_receivers(local_only, {tcp, usb}, band20).front().source == Source::Usb,
            "LocalOnly did not restrict to USB");
    Request remote_only;
    remote_only.policy = Policy::RemoteOnly;
    require(multi_receivers(remote_only, {usb, tcp}, band20).size() == 1 &&
            multi_receivers(remote_only, {usb, tcp}, band20).front().source == Source::RtlTcp,
            "RemoteOnly admitted USB");
    Request prefer;
    prefer.policy = Policy::PreferLocal;
    const auto preferred = multi_receivers(prefer, {tcp, usb}, band20);
    require(preferred.size() == 2 && preferred.front().source == Source::Usb,
            "PreferLocal did not order USB first");
    Request lock;
    lock.locked = "rtl:lan:1234";
    require(multi_receivers(lock, {usb, tcp}, band20).size() == 1 &&
            multi_receivers(lock, {usb, tcp}, band20).front().id == "rtl:lan:1234",
            "receiver lock ignored");
    lock.region = "EU";
    require(multi_receivers(lock, {usb, tcp}, band20).empty(), "region restriction ignored");

    const auto sorted = multi_receivers(auto_request, {tcp, usb}, band20);
    require(sorted.size() == 2 && sorted[0].rtl.rate == 240000 &&
            sorted[1].rtl.rate == 1024000,
            "lowest viable RTL rate was not preferred");
}

void run_guards() {
    Receiver bad = public_spy();
    bad.can_control = false;
    bool rejected = false;
    try { run_multi(bad, multi_bands[0], 15, {}, {}); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "run_multi connected to a public receiver without full control");
    Receiver kiwi = spy_profile();
    kiwi.source = Source::Kiwi;
    rejected = false;
    try { run_multi(kiwi, multi_bands[0], 15, {}, {}); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "run_multi accepted a non-IQ source");
    // A 20 m receiver cannot begin a 40 m session.
    Receiver twenty = spy_profile();
    twenty.low = 14000000;
    twenty.high = 14100000;
    rejected = false;
    try { run_multi(twenty, multi_bands[1], 15, {}, {}); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "run_multi accepted a receiver without 40 m coverage");
    // One JS8 channel at a time (memory): FT8+JS8+FT4+WSPR+JS8 Slow is refused
    // before connecting, whatever the receiver.
    std::string why;
    try { run_multi(spy_profile(), multi_bands[0], 31, {}, {}); }
    catch (const std::invalid_argument& e) { why = e.what(); }
    require(why == "One JS8 speed at a time in Multi", "run_multi accepted two JS8 channels");
}
} // namespace

int main() {
    try {
        filters();
        run_guards();
        std::cout << "Multi live receiver filters passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "multi_sources test: " << error.what() << '\n';
        return 1;
    }
}
