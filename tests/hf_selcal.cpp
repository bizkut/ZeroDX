#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx;
using namespace zdx::hf;
constexpr int64_t origin = 1782000000LL * sample_rate;
constexpr int samples(int ms) { return ms * sample_rate / 1000; }
constexpr int lead = 200;

void check(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

struct Tone { double hz, level = 4200; };
struct Pcm {
    std::vector<int16_t> data;
    uint32_t seed = 0x74a94d15;

    void signal(int count, std::initializer_list<Tone> tones = {}, double noise = 0,
                double offset = 0, double drift = 0, double dc = 0) {
        constexpr double tau = 2 * std::numbers::pi;
        for (int i = 0; i < count; ++i) {
            seed = seed * 1664525u + 1013904223u;
            double x = dc + noise * (2.0 * (seed >> 16) / 65535 - 1);
            int j = 0;
            for (auto [hz, level] : tones) {
                double cycles = (hz + offset + drift * i / (2 * count)) * i / sample_rate;
                x += level * std::sin(tau * cycles + 0.7 + 2.3 * j++);
            }
            data.push_back(int16_t(std::lround(x)));
        }
    }

    void standard(int firstMs = 1000, int gapMs = 200, int secondMs = 1000) {
        // ASRI SELCAL User's Guide, Table 2-1 / Fig. 2-2: AC-BD.
        signal(samples(firstMs), {{312.6}, {384.6}});
        signal(samples(gapMs));
        signal(samples(secondMs), {{426.6}, {346.7}}); // order within a chord is immaterial
    }
};

Pcm reference() {
    Pcm pcm;
    pcm.signal(samples(lead));
    pcm.standard();
    pcm.signal(samples(300));
    return pcm;
}

struct Reception {
    std::vector<Report> reports;
    std::vector<std::string> statuses;
    int text = 0;
    std::unique_ptr<Decoder> decoder;

    Reception() {
        Sink sink;
        sink.report = [&](Report report) { reports.push_back(std::move(report)); };
        sink.status = [&](std::string_view status) { statuses.emplace_back(status); };
        sink.text = [&](int64_t, std::string_view) { ++text; };
        decoder = selcal({Kind::Selcal}, std::move(sink));
    }

    void feed(std::span<const int16_t> pcm, int64_t tick = origin) {
        constexpr std::array<size_t, 8> chunks{1, 73, 1103, 7, 479, 120, 8192, 231};
        size_t n = 0;
        while (!pcm.empty()) {
            auto part = pcm.first(std::min(pcm.size(), chunks[n++ % chunks.size()]));
            decoder->push(tick, part);
            pcm = pcm.subspan(part.size());
            tick += int64_t(part.size());
        }
    }
};

void expect(const Report& report, std::string_view code, int64_t tick, int slop = 0) {
    check(report.protocol == "SELCAL" && report.text == code && !report.position, "wrong SELCAL report");
    check(std::abs(report.tick - tick) <= slop, "wrong SELCAL onset tick");
}

void knownAnswer(const Pcm& pcm) {
    Reception whole, chunked;
    whole.decoder->push(origin, pcm.data);
    chunked.feed(pcm.data);
    for (auto* rx : {&whole, &chunked}) {
        check(rx->reports.size() == 1, "AC-BD must report before EOF");
        rx->decoder->finish();
        check(rx->reports.size() == 1 && rx->text == 0, "SELCAL must report through one channel only");
        check(rx->statuses.empty(), "complete code was marked incomplete");
        expect(rx->reports.front(), "AC-BD", origin + samples(lead));
    }
}

void noisyAndDrifting() {
    Pcm pcm;
    constexpr int preamble = samples(163) + 37;
    pcm.signal(preamble, {}, 1400, 0, 0, 450);
    pcm.signal(samples(890), {{1479.1, 6800}, {1202.3, 4200}}, 1400, 4.3, 1.5, 450);
    pcm.signal(samples(232), {}, 1400, 0, 0, 450);
    pcm.signal(samples(1140), {{645.7, 6000}, {977.2, 4800}}, 1400, 4.9, -1.3, 450);
    pcm.signal(samples(155), {}, 1400, 0, 0, 450);
    Reception rx;
    rx.feed(pcm.data);
    rx.decoder->finish();
    check(rx.reports.size() == 1, "mistuned/noisy audio lost SELCAL code");
    expect(rx.reports.front(), "QS-HM", origin + preamble, samples(10));

    Pcm adjacent;
    // Closely spaced low tones and a segment starting at the first pulse.
    adjacent.signal(samples(1000), {{312.6}, {346.7}}, 1600, 3.2, 0.9);
    adjacent.signal(samples(200), {}, 1600);
    adjacent.signal(samples(1000), {{384.6}, {426.6}}, 1600, 3.8, -0.8);
    adjacent.signal(samples(500), {}, 1600);
    adjacent.signal(samples(1000), {{524.8}, {716.1}}, 800, -4.4, 1.2);
    adjacent.signal(samples(200), {}, 800);
    adjacent.signal(samples(1000), {{1083.9}, {1333.5}}, 800, -4.4, 0.7);
    adjacent.signal(samples(100), {}, 800);
    Reception close;
    close.feed(adjacent.data);
    check(close.reports.size() == 2, "lost closely spaced or negatively mistuned tones");
    expect(close.reports[0], "AB-CD", origin, samples(10));
    expect(close.reports[1], "FJ-PR", origin + samples(2700), samples(10));
}

void timing() {
    for (int gap : {100, 300}) {
        Pcm pcm;
        pcm.signal(samples(lead) + 53);
        pcm.standard(750, gap, 1250);
        pcm.signal(samples(100));
        Reception rx;
        rx.feed(pcm.data);
        check(rx.reports.size() == 1, "rejected inclusive timing limits");
        expect(rx.reports.front(), "AC-BD", origin + samples(lead) + 53, samples(10));
    }
    for (const auto& [first, gap, second] : std::array{
             std::array{700, 200, 1000}, std::array{1300, 200, 1000},
             std::array{1000, 200, 700}, std::array{1000, 200, 1300},
             std::array{1000, 0, 1000}, std::array{1000, 60, 1000}, std::array{1000, 350, 1000}}) {
        Pcm pcm;
        pcm.signal(samples(lead) + 29);
        pcm.standard(first, gap, second);
        pcm.signal(samples(100));
        Reception rx;
        rx.feed(pcm.data);
        rx.decoder->finish();
        check(rx.reports.empty() && !rx.statuses.empty(), "accepted invalid SELCAL timing");
    }
}

void damaged() {
    auto reject = [](Pcm& pcm, std::string_view message) {
        pcm.signal(samples(100));
        Reception rx;
        rx.feed(pcm.data);
        rx.decoder->finish();
        check(rx.reports.empty(), message);
    };
    auto badChord = [&](std::initializer_list<Tone> second, std::string_view message) {
        Pcm pcm;
        pcm.signal(samples(lead));
        pcm.signal(samples(1000), {{312.6}, {384.6}});
        pcm.signal(samples(200));
        pcm.signal(samples(1000), second);
        reject(pcm, message);
    };
    badChord({{346.7}}, "single tone accepted as a chord");
    badChord({{346.7}, {426.6}, {524.8}}, "three table tones accepted as a chord");
    badChord({{346.7}, {426.6}, {620.0}}, "third off-table tone accepted as a chord");
    badChord({{329.2}, {426.6}}, "SELCAL32 extension tone misidentified as classic");
    badChord({{356.7}, {436.6}}, "nearby but off-frequency pair accepted");
    badChord({{346.7, 1000}, {426.6, 5000}}, "badly unbalanced tones accepted");
    badChord({{312.6}, {426.6}}, "repeated designator accepted");

    Pcm interrupted;
    interrupted.signal(samples(lead));
    interrupted.signal(samples(1000), {{312.6}, {384.6}});
    interrupted.signal(samples(200), {{2180.0, 6500}});
    interrupted.signal(samples(1000), {{346.7}, {426.6}});
    reject(interrupted, "nonadjacent pulses were paired across an interfering signal");

    Pcm referencePcm = reference();
    for (int cut : {800, 1050, 1450, 2050}) {
        Reception rx;
        rx.feed(std::span(referencePcm.data).first(samples(lead + cut)));
        rx.decoder->finish();
        check(rx.reports.empty() && !rx.statuses.empty(), "truncated capture reported a complete code");
    }
}

void repeatAndGap() {
    Pcm pcm;
    pcm.signal(samples(lead));
    pcm.standard();
    pcm.signal(samples(550));
    pcm.signal(samples(1000), {{794.3}, {881.0}}); // KL
    pcm.signal(samples(200));
    pcm.signal(samples(1000), {{582.1}, {473.2}}); // EG
    pcm.signal(samples(550));
    pcm.standard(); // duplicate even with another code between the calls
    pcm.signal(samples(3000));
    const auto later = int64_t(pcm.data.size());
    pcm.standard();
    pcm.signal(samples(100));
    Reception rx;
    rx.feed(pcm.data);
    check(rx.reports.size() == 3, "deduplication lost a different or expired call, or emitted a duplicate");
    expect(rx.reports[0], "AC-BD", origin + samples(lead));
    expect(rx.reports[1], "KL-EG", origin + samples(lead + 2750));
    expect(rx.reports[2], "AC-BD", origin + later);

    const auto fixture = reference();
    auto data = std::span(fixture.data);
    auto split = samples(lead + 1170) + 11;
    Reception gap;
    gap.feed(data.first(split));
    gap.feed(data.subspan(split), origin + split + 1);
    check(gap.reports.empty() && !gap.statuses.empty(), "paired pulses across a missing sample");
    gap.feed(data, origin + samples(3000));
    check(gap.reports.size() == 1, "decoder did not recover after a sample gap");
    expect(gap.reports.front(), "AC-BD", origin + samples(3000 + lead));
    gap.feed(data, origin + samples(6000));
    check(gap.reports.size() == 2, "gap retained deduplication state from a different segment");
}

void writeWav(const char* path, const Pcm& pcm) {
    std::ofstream out(path, std::ios::binary);
    auto le = [&](uint32_t n, int bytes) {
        for (int i = 0; i < bytes; ++i) out.put(char(n >> (8 * i)));
    };
    uint32_t size = uint32_t(pcm.data.size() * 2);
    out.write("RIFF", 4); le(36 + size, 4);
    out.write("WAVEfmt ", 8); le(16, 4); le(1, 2); le(1, 2);
    le(sample_rate, 4); le(2 * sample_rate, 4); le(2, 2); le(16, 2);
    out.write("data", 4); le(size, 4);
    for (int16_t s : pcm.data) le(uint16_t(s), 2);
    out.close();
    check(bool(out), "failed to write PCM16 WAV fixture");
}
} // namespace

int main(int argc, char** argv) try {
    check(argc <= 2, "usage: hf_selcal [FIXTURE.wav]");
    const auto pcm = reference();
    knownAnswer(pcm);
    noisyAndDrifting();
    timing();
    damaged();
    repeatAndGap();
    if (argc == 2) writeWav(argv[1], pcm);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
