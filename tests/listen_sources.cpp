#include "core/discovery.hpp"
#include "core/listen.hpp"

#include <algorithm>
#include <iostream>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace zdx;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Error, typename Action>
void expect_throw(Action&& action, const char* message, const char* contains = nullptr) {
    try {
        action();
    } catch (const Error& error) {
        if (contains && std::string(error.what()).find(contains) == std::string::npos)
            throw std::runtime_error(std::string("wrong error text: ") + message);
        return;
    } catch (...) {
        throw std::runtime_error(std::string("wrong exception type: ") + message);
    }
    throw std::runtime_error(std::string("expected rejection: ") + message);
}

Receiver kiwi_profile(Source source) {
    Receiver r;
    r.source = source;
    r.id = source == Source::Kiwi ? "kiwi:rx.local:8073" : "kiwi-iq:rx.local:8074";
    r.name = "Kiwi";
    r.host = "rx.local";
    r.port = source == Source::Kiwi ? 8073 : 8074;
    r.low = 0;
    r.high = 30'000'000;
    return r;
}

Receiver spy_profile() {
    Receiver r;
    r.source = Source::Spy;
    r.id = "spy:bench:5555";
    r.name = "Local Spy";
    r.host = "127.0.0.1";
    r.port = 5555;
    r.low = 0;
    r.high = 30'000'000;
    return r;
}

Receiver public_spy() {
    auto r = spy_profile();
    r.id = "spy:public.example:5555";
    r.host = "public.example";
    r.public_directory = true;
    r.idle = true;
    r.can_control = true;
    r.bandwidth = 12'000;
    r.session_seconds = 30;
    return r;
}

Receiver rtl_profile(Source source) {
    Receiver r;
    r.source = source;
    r.id = source == Source::Usb ? "usb:serial:1" : "rtl:lan:1234";
    r.name = "RTL";
    r.host = source == Source::Usb ? "serial:1" : "rtl.local";
    r.port = 1234;
    r.low = 0;
    r.high = 30'000'000;
    r.hf_verified = true;
    r.rtl = {0, 240'000, 0, 0, {}};
    return r;
}

bool accepts(const Receiver& receiver, Tuning tuning = {}, Request request = {}) {
    return listen_receivers(request, {receiver}, tuning).size() == 1;
}

void tuning_filters() {
    const auto spy = spy_profile();
    const Request request;

    require(!accepts(spy, {Demod::AM, 99'999, 4000}), "accepted a dial below 100 kHz");
    require(accepts(spy, {Demod::AM, 100'000, 4000}), "rejected the 100 kHz lower edge");
    require(accepts(spy, {Demod::LSB, 30'000'000, 3000}), "rejected the 30 MHz upper edge");
    require(!accepts(spy, {Demod::AM, 30'000'001, 4000}), "accepted a dial above 30 MHz");
    require(!accepts(spy, {Demod::AM, 0, 4000}), "accepted a zero dial");

    for (int cut : {2500, 3200, 4000})
        require(accepts(spy, {Demod::AM, 6'070'000, cut}), "valid AM cut was rejected");
    for (int cut : {2000, 2400, 3000}) {
        require(accepts(spy, {Demod::USB, 6'070'000, cut}), "valid USB cut was rejected");
        require(accepts(spy, {Demod::LSB, 6'070'000, cut}), "valid LSB cut was rejected");
    }
    for (int cut : {2000, 2400, 3000, 0, 5000})
        require(!accepts(spy, {Demod::AM, 6'070'000, cut}), "invalid AM cut was accepted");
    for (int cut : {2500, 3200, 4000, 0, 5000}) {
        require(!accepts(spy, {Demod::USB, 6'070'000, cut}), "invalid USB cut was accepted");
        require(!accepts(spy, {Demod::LSB, 6'070'000, cut}), "invalid LSB cut was accepted");
    }
    Tuning unknown;
    unknown.demod = static_cast<Demod>(9);
    require(listen_receivers(request, {spy}, unknown).empty(), "unknown demod accepted");
}

void sources_and_coverage() {
    for (Source source : {Source::Kiwi, Source::KiwiIQ}) {
        auto r = kiwi_profile(source);
        require(accepts(r), "Kiwi/KiwiIQ rejected for listening");
        auto bad = r;
        bad.low = 6'072'000;
        require(!accepts(bad), "Kiwi accepted when passband crossed low edge");
        bad = r;
        bad.high = 6'072'000;
        require(!accepts(bad), "Kiwi accepted when passband crossed high edge");
        bad = r;
        bad.available = false;
        require(!accepts(bad), "unavailable Kiwi accepted");

        bad = r;
        bad.low = 6'066'000;
        bad.high = 6'074'000;
        require(accepts(bad), "exact Kiwi passband bounds rejected");

        // Kiwi IQ covers +/-5 kHz, so dial 30 MHz works on the lower sideband
        // only for passbands that stay within the receiver's usable RF top.
        require(accepts(r, {Demod::LSB, 30'000'000, 3000}), "30 MHz LSB rejected on Kiwi");
        require(!accepts(r, {Demod::AM, 30'000'000, 2500}), "Kiwi accepted AM above 30 MHz");
        require(!accepts(r, {Demod::USB, 30'000'000, 2000}), "Kiwi accepted USB above 30 MHz");
        require(accepts(r, {Demod::USB, 100'000, 3000}), "Kiwi rejected USB at 100 kHz");
    }

    auto spy = spy_profile();
    require(accepts(spy), "manual Spy rejected with unknown bandwidth");
    spy.bandwidth = 12'000;
    require(accepts(spy), "manual Spy rejected with 12 kHz bandwidth");
    spy.bandwidth = 11'999;
    require(!accepts(spy), "manual Spy accepted below 12 kHz bandwidth");
    spy.bandwidth = 0;
    spy.idle = false;
    spy.capacity = 2;
    spy.can_control = false;
    require(accepts(spy), "manual Spy incorrectly required public directory fields");

    auto pub = public_spy();
    require(accepts(pub), "eligible public Spy rejected");
    auto short_session = pub;
    short_session.session_seconds = 5;
    require(accepts(short_session), "public Spy session cap should be deferred to the controller");
    for (auto mutate : {+[](Receiver& r) { r.available = false; },
                        +[](Receiver& r) { r.idle = false; },
                        +[](Receiver& r) { r.capacity = 2; },
                        +[](Receiver& r) { r.capacity = 0; },
                        +[](Receiver& r) { r.can_control = false; },
                        +[](Receiver& r) { r.can_control.reset(); },
                        +[](Receiver& r) { r.bandwidth = 0; },
                        +[](Receiver& r) { r.bandwidth = 11'999; },
                        +[](Receiver& r) { r.low = 6'072'000; },
                        +[](Receiver& r) { r.high = 6'072'000; }}) {
        Receiver bad = pub;
        mutate(bad);
        require(!accepts(bad), "ineligible public Spy accepted");
    }

    // Passband edges are sideband-specific.
    auto side = spy_profile();
    side.low = 6'070'000;
    side.high = 6'073'000;
    require(accepts(side, {Demod::USB, 6'070'000, 3000}), "exact USB passband bounds rejected");
    side.low = 6'070'001;
    require(!accepts(side, {Demod::USB, 6'070'000, 3000}), "USB accepted above low edge");
    side.low = 0;
    side.high = 6'072'999;
    require(!accepts(side, {Demod::USB, 6'070'000, 3000}), "USB accepted above high edge");
    side.high = 6'070'000;
    require(accepts(side, {Demod::LSB, 6'070'000, 3000}), "exact LSB passband bounds rejected");
    side.high = 6'069'999;
    require(!accepts(side, {Demod::LSB, 6'070'000, 3000}), "LSB accepted above high edge");
    side.low = 6'067'000;
    side.high = 6'070'000;
    require(accepts(side, {Demod::LSB, 6'070'000, 3000}), "exact LSB low bound rejected");
    side.low = 6'067'001;
    require(!accepts(side, {Demod::LSB, 6'070'000, 3000}), "LSB accepted below low edge");

    for (Source source : {Source::Usb, Source::RtlTcp}) {
        auto r = rtl_profile(source);
        require(accepts(r), "verified RTL receiver rejected");
        auto up = r;
        up.offset = 125'000'000;
        up.low = 100'000;
        up.high = 30'000'000;
        require(accepts(up), "upconverter RTL rejected using original RF range");
        auto direct = r;
        direct.rtl.direct = 2;
        require(accepts(direct), "direct-sampling RTL profile rejected");
        for (auto mutate : {+[](Receiver& r) { r.hf_verified = false; },
                            +[](Receiver& r) { r.rtl.rate = 0; },
                            +[](Receiver& r) { r.rtl.rate = 9'999; },
                            +[](Receiver& r) { r.rtl.rate = 3'072'001; },
                            +[](Receiver& r) { r.rtl.direct = 3; },
                            +[](Receiver& r) { r.rtl.direct = -1; },
                            +[](Receiver& r) { r.offset = -1; },
                            +[](Receiver& r) { r.low = 6'072'000; },
                            +[](Receiver& r) { r.high = 6'072'000; },
                            +[](Receiver& r) { r.available = false; }}) {
            Receiver bad = r;
            mutate(bad);
            require(!accepts(bad), "ineligible RTL receiver accepted");
        }
        auto edge = r;
        edge.rtl.rate = 10'000;
        require(accepts(edge), "10 kS/s RTL input rate rejected");
        edge.rtl.rate = 3'072'000;
        require(accepts(edge), "3.072 MS/s RTL input rate rejected");
    }

    auto replay = kiwi_profile(Source::Kiwi);
    replay.source = Source::Replay;
    replay.id = "replay:test";
    replay.host = "replay.wav";
    Request locked;
    locked.locked = replay.id;
    require(listen_receivers(locked, {replay}, {}).empty(),
            "Replay entered listening even when locked");
}

void policy_order_and_filters() {
    Request request;
    auto usb = rtl_profile(Source::Usb);
    usb.id = "usb";
    auto tcp = rtl_profile(Source::RtlTcp);
    tcp.id = "tcp";
    auto kiwi = kiwi_profile(Source::Kiwi);
    kiwi.id = "kiwi";
    auto spy = spy_profile();
    spy.id = "spy";
    const std::vector receivers{spy, tcp, usb, kiwi};

    require(listen_receivers(request, receivers, {}).size() == 4,
            "eligible listening sources were dropped");
    Request prefer;
    prefer.policy = Policy::PreferLocal;
    require(listen_receivers(prefer, receivers, {}).front().source == Source::Usb,
            "PreferLocal did not put USB first");

    Request local;
    local.policy = Policy::LocalOnly;
    const auto only_local = listen_receivers(local, receivers, {});
    require(only_local.size() == 1 && only_local.front().source == Source::Usb,
            "LocalOnly admitted a remote source");
    Request remote;
    remote.policy = Policy::RemoteOnly;
    const auto only_remote = listen_receivers(remote, receivers, {});
    require(only_remote.size() == 3 &&
            std::none_of(only_remote.begin(), only_remote.end(),
                         [](const Receiver& r) { return r.source == Source::Usb; }),
            "RemoteOnly admitted USB");

    Request lock;
    lock.locked = "kiwi";
    const auto locked = listen_receivers(lock, receivers, {});
    require(locked.size() == 1 && locked.front().id == "kiwi", "receiver lock ignored");
    Request region;
    region.region = "EU";
    require(listen_receivers(region, receivers, {}).empty(), "region restriction ignored");
    tcp.region = "EU";
    const std::vector regional{tcp, kiwi};
    const auto in_region = listen_receivers(region, regional, {});
    require(in_region.size() == 1 && in_region.front().id == "tcp", "region match lost");

    auto slow = rtl_profile(Source::RtlTcp);
    slow.id = "slow";
    slow.rtl.rate = 240'000;
    auto fast = rtl_profile(Source::RtlTcp);
    fast.id = "fast";
    fast.rtl.rate = 1'024'000;
    const auto cost_order = listen_receivers(request, {fast, slow}, {});
    require(cost_order.size() == 2 && cost_order.front().id == "slow",
            "lower-rate RTL receiver was not preferred");
    fast.favorite = true;
    const auto favorite_order = listen_receivers(request, {slow, fast}, {});
    require(favorite_order.size() == 2 && favorite_order.front().id == "fast",
            "favorite receiver was not ordered first");
    auto favorite_remote = tcp;
    favorite_remote.favorite = true;
    const auto prefer_favorite = listen_receivers(prefer, {favorite_remote, usb}, {});
    require(prefer_favorite.size() == 2 && prefer_favorite.front().source == Source::Usb,
            "PreferLocal did not keep USB ahead of a favorite remote");
}

void run_guards() {
    const auto kiwi = kiwi_profile(Source::Kiwi);
    expect_throw<std::invalid_argument>(
        [&] { run_listen(kiwi, {Demod::AM, 99'999, 4000}, {}, {}); }, "low dial guard");
    expect_throw<std::invalid_argument>(
        [&] { run_listen(kiwi, {Demod::USB, 6'070'000, 4000}, {}, {}); }, "cut guard");
    Tuning unknown;
    unknown.demod = static_cast<Demod>(9);
    expect_throw<std::invalid_argument>(
        [&] { run_listen(kiwi, unknown, {}, {}); }, "demod guard");

    auto replay = kiwi;
    replay.source = Source::Replay;
    replay.host = "replay.wav";
    expect_throw<std::invalid_argument>(
        [&] { run_listen(replay, {}, {}, {}); }, "Replay live guard");

    auto unavailable = kiwi;
    unavailable.available = false;
    expect_throw<std::runtime_error>(
        [&] { run_listen(unavailable, {}, {}, {}); }, "unavailable guard", "unavailable");

    auto base_public = public_spy();
    base_public.host = "127.0.0.1";
    expect_throw<std::runtime_error>(
        [&] { run_listen(base_public, {}, {}, {}); }, "valid public Spy reached loopback", "public IP");

    for (auto [mutate, text] :
         std::vector<std::pair<void (*)(Receiver&), const char*>>{
             {+[](Receiver& r) { r.available = false; }, "unavailable"},
             {+[](Receiver& r) { r.idle = false; }, "idle single-client"},
             {+[](Receiver& r) { r.capacity = 2; }, "idle single-client"},
             {+[](Receiver& r) { r.can_control = false; }, "full control"},
             {+[](Receiver& r) { r.can_control.reset(); }, "full control"},
             {+[](Receiver& r) { r.bandwidth = 11'999; }, "full listening passband"},
             {+[](Receiver& r) { r.bandwidth = 0; }, "full listening passband"},
             {+[](Receiver& r) { r.low = 6'072'000; }, "listening passband"}}) {
        auto bad = base_public;
        mutate(bad);
        expect_throw<std::runtime_error>(
            [&] { run_listen(bad, {}, {}, {}); }, "public Spy guard", text);
    }

    auto spy_manual = spy_profile();
    spy_manual.low = 6'070'001;
    expect_throw<std::runtime_error>(
        [&] { run_listen(spy_manual, {}, {}, {}); }, "manual Spy coverage guard", "listening passband");
    spy_manual = spy_profile();
    spy_manual.bandwidth = 11'999;
    expect_throw<std::runtime_error>(
        [&] { run_listen(spy_manual, {}, {}, {}); }, "manual Spy bandwidth guard", "full listening passband");

    auto rtl = rtl_profile(Source::RtlTcp);
    auto bad_rtl = rtl;
    bad_rtl.hf_verified = false;
    expect_throw<std::runtime_error>(
        [&] { run_listen(bad_rtl, {}, {}, {}); }, "RTL HF guard", "verified HF");
    bad_rtl = rtl;
    bad_rtl.rtl.rate = 9'999;
    expect_throw<std::runtime_error>(
        [&] { run_listen(bad_rtl, {}, {}, {}); }, "RTL rate guard", "sample rate");
    bad_rtl = rtl;
    bad_rtl.rtl.direct = 3;
    expect_throw<std::runtime_error>(
        [&] { run_listen(bad_rtl, {}, {}, {}); }, "RTL direct guard", "direct sampling");
    bad_rtl = rtl;
    bad_rtl.offset = -1;
    expect_throw<std::runtime_error>(
        [&] { run_listen(bad_rtl, {}, {}, {}); }, "RTL offset guard", "tuner frequency");
    bad_rtl = rtl;
    bad_rtl.low = 6'072'000;
    expect_throw<std::runtime_error>(
        [&] { run_listen(bad_rtl, {}, {}, {}); }, "RTL coverage guard", "listening passband");

    std::stop_source stopped;
    stopped.request_stop();
    bool called = false;
    run_listen(spy_profile(), Tuning{}, {.samples = [&](int64_t, std::span<const int16_t>, bool) {
        called = true;
        return true;
    }}, stopped.get_token());
    require(!called, "pre-cancelled listening session invoked samples");
}
} // namespace

int main() {
    try {
        tuning_filters();
        sources_and_coverage();
        policy_order_and_filters();
        run_guards();
        std::cout << "Listen receiver filters, passbands, policies and guards passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "listen_sources test: " << error.what() << '\n';
        return 1;
    }
}
