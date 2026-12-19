#include "core/wide/wide.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {
using namespace zdx::hf;
constexpr double tau = 2 * std::numbers::pi;
constexpr int64_t start_tick = 12345;
using Group = std::array<uint32_t, 4>;
using Bytes = std::vector<uint8_t>;

// Fixed MSB-first checkwords from the NRSC-4-A Annex B recurrence, with
// Annex A offsets. PI 6A42, PS "ZERODXFM"; the type 2A group is not PS.
constexpr Group ze{0x1a90810, 0x01002e8, 0x388797c, 0x169146a}; // 0A segment 0
constexpr Group ro{0x1a90810, 0x0300408, 0x1a90bbc, 0x1493f42}; // 0B segment 1
constexpr Group dx{0x1a90810, 0x010099a, 0x388797c, 0x11160a8}; // 0A segment 2
constexpr Group fm{0x1a90810, 0x0300f7a, 0x1a90bbc, 0x119344b}; // 0B segment 3
constexpr Group text{0x1a90810, 0x0900147, 0x10d1181, 0x11d2273};
constexpr Group other_pi{0x25ece49, 0x010099a, 0x388797c, 0x10508ca};
constexpr Group mismatched_cp{0x1a90810, 0x0300408, 0x1a90e05, 0x1493f42};
constexpr std::array valid{ze, text, dx, ro, fm};
constexpr int training_bits = 13;
constexpr double capture_offset = .000317;

void require(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

struct Noise {
    uint32_t seed = 0xad34c597;
    double sample() {
        seed = seed * 1664525u + 1013904223u;
        return 2.0 * (seed >> 8) / 16777216 - 1;
    }
};

void iq(Bytes& out, double magnitude, double phase, Noise& noise, double noise_level) {
    const auto encode = [](double x) { return static_cast<uint8_t>(std::clamp(std::lround(127.5 + 127 * x), 0L, 255L)); };
    out.push_back(encode(magnitude * std::cos(phase) + noise_level * noise.sample()));
    out.push_back(encode(magnitude * std::sin(phase) + noise_level * noise.sample()));
}

// NRSC-4-A §1.7: opposite impulses spaced half a symbol apart, shaped
// independently of the receiver's half-symbol integrator. In normalized bit
// time the inverse FT of the specified cosine response is a sum of sinc terms.
double impulse(double t) {
    const auto sinc = [](double x) {
        const double z = std::numbers::pi * x;
        return std::abs(z) < 1e-9 ? 1.0 : std::sin(z) / z;
    };
    return sinc(4 * t + .5) + sinc(4 * t - .5);
}

Bytes wfm(int rate, std::span<const Group> groups, int cut_bits = 0, double subcarrier = 57005.5,
          bool stereo = true) {
    constexpr int radius = 6;
    constexpr int resolution = 256;
    std::array<double, 2 * radius * resolution + 1> pulse{};
    for (size_t i = 0; i < pulse.size(); ++i) {
        const double time = double(i) / resolution - radius;
        pulse[i] = impulse(time + .25) - impulse(time - .25);
    }
    std::vector<double> polarity;
    int encoded = 0;
    const auto bit = [&](unsigned value) {
        encoded ^= value & 1;
        polarity.push_back(encoded ? -1 : 1);
    };
    for (int i = training_bits - 1; i >= 0; --i) bit(0b1011100101101u >> i);
    for (const auto& group : groups)
        for (auto block : group)
            for (int i = 25; i >= 0; --i) bit(block >> i);

    const double bit_rate = subcarrier / 48;
    const double duration = groups.empty() ? .1 : capture_offset + (polarity.size() - cut_bits) / bit_rate +
                                                      (cut_bits ? 0 : .004);
    const int count = static_cast<int>(rate * duration);
    Bytes out;
    out.reserve(2 * count);
    Noise noise;
    double phase = .71;
    for (int i = 0; i < count; ++i) {
        const double t = double(i) / rate;
        const double symbols = (t - capture_offset) * bit_rate - .5;
        const int center = static_cast<int>(std::floor(symbols));
        double biphase = 0;
        if (!groups.empty()) {
            for (int j = std::max(0, center - radius + 1);
                 j <= std::min(static_cast<int>(polarity.size()) - 1, center + radius); ++j) {
                const int index = static_cast<int>(std::lround((symbols - j + radius) * resolution));
                biphase += polarity[j] * pulse[index];
            }
        }
        const double pilot_phase = tau * (subcarrier / 3) * t + .31;
        const double stereo_mux = stereo ? 6500 * std::cos(pilot_phase) +
                                     8000 * std::cos(tau * 14900 * t) * std::cos(2 * pilot_phase) : 0;
        const double deviation = 18000 * std::sin(tau * 1000 * t) + 10000 * std::sin(tau * 3000 * t) +
                                 stereo_mux + 1500 * biphase * std::sin(3 * pilot_phase);
        phase += tau * deviation / rate;
        iq(out, .76, phase, noise, .005);
    }
    return out;
}

Bytes narrow(Kind kind, int rate) {
    const int count = rate / 8;
    Bytes out;
    out.reserve(2 * count);
    Noise noise;
    double phase = 1.13;
    for (int i = 0; i < count; ++i) {
        const double t = double(i) / rate;
        const double mod = std::sin(tau * 900 * t);
        const double amplitude = kind == Kind::Am ? .57 + .32 * mod : .75;
        phase += tau * (125 + (kind == Kind::Nfm ? 1700 * mod : 0)) / rate;
        iq(out, amplitude, phase, noise, .007);
    }
    return out;
}

struct Result {
    std::vector<int16_t> audio;
    std::vector<Report> reports;
};
Result replay(std::span<const uint8_t> iq, int rate, Kind mode, int usec = 50, bool audio = true) {
    Result result;
    Sink sink;
    if (audio) sink.audio = [&](std::span<const int16_t> data) {
        result.audio.insert(result.audio.end(), data.begin(), data.end());
    };
    sink.report = [&](Report report) { result.reports.push_back(std::move(report)); };
    auto decoder = analog({.kind = mode, .deemphasis = usec}, rate, start_tick, std::move(sink));
    constexpr std::array<size_t, 6> sizes{2, 814, 462, 14, 4096, 1682};
    for (size_t offset = 0, n = 0; offset < iq.size(); ++n) {
        const size_t count = std::min(iq.size() - offset, sizes[n % sizes.size()]);
        decoder->push(iq.subspan(offset, count));
        offset += count;
    }
    decoder->finish();
    decoder->finish();
    if (audio) require(result.audio.size() == iq.size() / 2 * zdx::sample_rate / rate, "wrong audio sample count");
    return result;
}

double tone(std::span<const int16_t> audio, double hz) {
    // An integer number of cycles at all test frequencies, after settling.
    const auto pcm = audio.subspan(240, 1200);
    double real = 0, imag = 0;
    for (size_t i = 0; i < pcm.size(); ++i) {
        const double a = tau * hz * i / zdx::sample_rate;
        real += pcm[i] * std::cos(a);
        imag += pcm[i] * std::sin(a);
    }
    return 2 * std::hypot(real, imag) / pcm.size();
}

void rejected(Kind mode, int rate, int usec = 50) {
    try {
        analog({.kind = mode, .deemphasis = usec}, rate, 0, {});
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("invalid analog playback configuration accepted");
}

void write_recording(const char* path, std::span<const uint8_t> data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), data.size());
    out.close();
    require(bool(out), "could not write fixture");
}
} // namespace

int main(int argc, char** argv) {
    try {
        constexpr int wide = 240000, voice = 48000;
        const Bytes wfm_iq = wfm(wide, valid);
        const auto fm50 = replay(wfm_iq, wide, Kind::Wfm);
        const auto fm75 = replay(wfm_iq, wide, Kind::Wfm, 75);
        const double w1 = tone(fm50.audio, 1000), w3 = tone(fm50.audio, 3000);
        const double d1 = tone(fm75.audio, 1000) / w1, d3 = tone(fm75.audio, 3000) / w3;
        require(w1 > 7100 && w1 < 7900 && w3 > 2900 && w3 < 3400, "WFM lost mono audio tones");
        require(d1 > .93 && d1 < .96 && d3 > .77 && d3 < .82, "incorrect WFM de-emphasis response");
        require(tone(fm50.audio, 5000) < 50 && tone(fm50.audio, 4900) < 50,
                "WFM pilot or stereo sideband aliased into mono audio");

        constexpr std::array reports{
            "PI=6A42 group=0A", "PI=6A42 group=2A", "PI=6A42 group=0A", "PI=6A42 group=0B",
            "PI=6A42 group=0B PS=ZERODXFM"
        };
        require(fm50.reports.size() == reports.size() && fm75.reports.size() == reports.size(),
                "RDS groups missing or repeated");
        for (size_t i = 0; i < reports.size(); ++i) {
            const auto& r = fm50.reports[i];
            require(r.protocol == "RDS" && !r.position && r.text == reports[i] && fm75.reports[i].text == r.text,
                    "RDS identification mismatch");
            const double end = start_tick + zdx::sample_rate *
                               (capture_offset + (training_bits + (i + 1) * 104) / (57005.5 / 48));
            require(std::abs(r.tick - end) < 24, "RDS report timestamp off by more than two milliseconds");
        }
        constexpr int fractional_wide = 250000;
        const auto pilotless = replay(wfm(fractional_wide, valid, 0, 56994.5, false), fractional_wide,
                                      Kind::Wfm, 50, false);
        require(pilotless.reports.size() == reports.size() && pilotless.reports.back().text == reports.back(),
                "pilotless RDS at a non-integer resampling ratio was not recovered");

        for (size_t block = 0; block < dx.size(); ++block) {
            auto corrupted = valid;
            corrupted[2][block] ^= 1u << 8;
            const auto out = replay(wfm(wide, corrupted), wide, Kind::Wfm, 50, false);
            require(out.reports.size() == 4 && out.reports.back().text == "PI=6A42 group=0B",
                    "RDS accepted a CRC error or assembled PS from a corrupt segment");
        }
        const auto truncated = replay(wfm(wide, valid, 7), wide, Kind::Wfm, 50, false);
        require(truncated.reports.size() == 4 && truncated.reports.back().text == "PI=6A42 group=0B",
                "RDS accepted a truncated group or emitted a partial PS");
        const std::array pi_change{ze, ro, other_pi, dx, fm};
        const auto stations = replay(wfm(wide, pi_change), wide, Kind::Wfm, 50, false);
        require(stations.reports.size() == 5 && stations.reports[2].text == "PI=97B3 group=0A" &&
                    stations.reports.back().text == "PI=6A42 group=0B",
                "PS crossed a station PI change");
        const std::array invalid_cp{ze, mismatched_cp, dx, fm};
        require(replay(wfm(wide, invalid_cp), wide, Kind::Wfm, 50, false).reports.size() == 3,
                "RDS accepted a C-prime PI mismatch");
        require(replay(wfm(wide, {}), wide, Kind::Wfm, 50, false).reports.empty(),
                "noise and stereo modulation invented RDS");

        const auto check_narrow = [](const Bytes& am_iq, const Bytes& nfm_iq, int rate) {
            const auto am = replay(am_iq, rate, Kind::Am);
            const auto nfm = replay(nfm_iq, rate, Kind::Nfm);
            const double a = tone(am.audio, 900), n = tone(nfm.audio, 900);
            require(a > 9800 && a < 10900 && tone(am.audio, 1800) < 200, "AM envelope tone was not recovered");
            require(n > 20700 && n < 23500 && tone(nfm.audio, 1800) < 400, "NFM discriminator tone was not recovered");
            require(am.reports.empty() && nfm.reports.empty(), "AM/NFM invented decoded data");
        };
        const Bytes am_iq = narrow(Kind::Am, voice), nfm_iq = narrow(Kind::Nfm, voice);
        check_narrow(am_iq, nfm_iq, voice);
        for (int rate : {wide, 50000}) check_narrow(narrow(Kind::Am, rate), narrow(Kind::Nfm, rate), rate);
        rejected(Kind::Am, 32000);
        rejected(Kind::Nfm, 47999);
        rejected(Kind::Wfm, 192000);
        rejected(Kind::Wfm, wide, 60);
        if (argc > 1) write_recording(argv[1], wfm_iq);
        if (argc > 2) write_recording(argv[2], am_iq);
        if (argc > 3) write_recording(argv[3], nfm_iq);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
