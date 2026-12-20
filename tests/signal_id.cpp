#include "core/signal_id.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zdx;
constexpr int kRate = 12000;
constexpr double kPi = std::numbers::pi;

void require(bool ok, std::string_view what) {
    if (!ok) throw std::runtime_error(std::string("signal_id test failed: ") + std::string(what));
}

// Valid encoded FT8/FT4 tones for "CQ K1ABC FN42" (generated once with
// ft8_lib's ftx_message_encode + ft8_encode/ft4_encode).
constexpr std::string_view kFt8Tones =
    "3140652000000001005476704606021533433140652736011047517007334745455133543140652";
constexpr std::string_view kFt4Tones =
    "001321033112330313110222113111302210231223312331210203121200233032123101212323023000120100233321133032010";

// Independent WO7I JS8 Normal hard-tone fixture (same source as
// core/js8/known_answer_wo7i.tones).
constexpr std::string_view kJs8Tones =
    "4256130204206772122212213562364460714256130367161372263600304176452364764256130";

constexpr std::array<uint8_t, 162> kWsprSync{
    1,1,0,0,0,0,0,0,1,0,0,0,1,1,1,0,0,0,1,0,
    0,1,0,1,1,1,1,0,0,0,0,0,0,0,1,0,0,1,0,1,
    0,0,0,0,0,0,1,0,1,1,0,0,1,1,0,1,0,0,0,1,
    1,0,1,0,0,0,0,1,1,0,1,0,1,0,1,0,1,0,0,1,
    0,0,1,0,1,1,0,0,0,1,1,0,1,0,1,0,0,0,1,0,
    0,0,0,0,1,0,0,1,0,0,1,1,1,0,1,1,0,0,1,1,
    0,1,0,0,0,1,1,1,0,0,0,0,0,1,0,1,0,0,1,1,
    0,0,0,0,0,0,0,1,1,0,1,0,1,1,0,0,0,1,1,0,
    0,0};

// UTC aligned for 7.5 s, 15 s and 120 s slots.
constexpr int64_t kBaseTick = 1700000100LL * kRate;

std::vector<int16_t> synth_fsk(std::string_view tones, double base_hz, double spacing,
                               int symbol_samples, size_t slot_samples, size_t start_sample,
                               int amplitude) {
    std::vector<int16_t> pcm(slot_samples, 0);
    double phase = 0.0;
    size_t cursor = start_sample;
    for (char c : tones) {
        const double hz = base_hz + (c - '0') * spacing;
        const double step = 2.0 * kPi * hz / kRate;
        for (int n = 0; n < symbol_samples && cursor < pcm.size(); ++n, ++cursor) {
            pcm[cursor] = static_cast<int16_t>(std::lround(amplitude * std::sin(phase)));
            phase += step;
            if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        }
    }
    return pcm;
}

void add_noise(std::vector<int16_t>& pcm, int amplitude, uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(-amplitude, amplitude);
    for (auto& s : pcm) {
        const int v = int(s) + dist(rng);
        s = static_cast<int16_t>(std::clamp(v, -32768, 32767));
    }
}

std::vector<int16_t> synth_carrier(size_t samples, double hz, int amplitude) {
    std::vector<int16_t> pcm(samples);
    for (size_t i = 0; i < samples; ++i) {
        const double t = double(i) / kRate;
        pcm[i] = static_cast<int16_t>(std::lround(amplitude * std::sin(2.0 * kPi * hz * t)));
    }
    return pcm;
}

std::vector<int16_t> synth_cw(std::string_view script, int wpm, int pitch, int noise) {
    const int unit = kRate * 6 / (5 * wpm);
    std::minstd_rand rng(42358);
    std::vector<int16_t> pcm;
    auto append = [&](int samples, double amplitude) {
        for (int j = 0; j < samples; ++j) {
            const double t = double(pcm.size()) / kRate;
            const double signal = amplitude * std::sin(2.0 * kPi * pitch * t + 0.7);
            const int white = int(rng() % unsigned(2 * noise + 1)) - noise;
            pcm.push_back(static_cast<int16_t>(std::lround(signal + white)));
        }
    };
    append(kRate / 2 + 11, 0);
    const auto interval = [&] { return unit + int(rng() % unsigned(unit / 6 + 1)) - unit / 12; };
    for (std::size_t i = 0; i < script.size(); ++i) {
        switch (script[i]) {
        case ' ': append(3 * interval(), 0); break;
        case '/': append(7 * interval(), 0); break;
        default:
            if (i && (script[i - 1] == '.' || script[i - 1] == '-')) append(interval(), 0);
            append((script[i] == '-' ? 3 : 1) * interval(), 4000 + int(rng() % 3500));
            break;
        }
    }
    append(kRate / 2, 0);
    return pcm;
}

std::vector<int16_t> synth_wspr(size_t pcm_samples, double base_hz, int amplitude) {
    std::vector<int16_t> pcm(pcm_samples, 0);
    double phase = 0.0;
    uint32_t state = 0x12345u;
    const double spacing = double(kRate) / 8192.0;
    for (size_t sym = 0; sym < kWsprSync.size(); ++sym) {
        const size_t off = 12000 + sym * 8192; // WSPR starts 1 s into its 120 s slot.
        if (off >= pcm_samples) break;
        state = state * 1664525u + 1013904223u;
        const int coded = int((state >> 16) & 1u);
        const int tone = 2 * coded + kWsprSync[sym];
        const double hz = base_hz + tone * spacing;
        const double step = 2.0 * kPi * hz / kRate;
        for (int n = 0; n < 8192 && off + size_t(n) < pcm_samples; ++n) {
            pcm[off + size_t(n)] = static_cast<int16_t>(std::lround(amplitude * std::sin(phase)));
            phase += step;
            if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        }
    }
    return pcm;
}

SignalId check(std::span<const int16_t> pcm, int64_t tick, int cursor) {
    return identify_signal(pcm, tick, cursor);
}

void test_silence_and_noise() {
    std::vector<int16_t> silence(15 * kRate, 0);
    SignalId id = check(silence, 0, 1500);
    require(!id.mode && id.reason.find("No signal") != std::string::npos, "silence must be unknown");
    require(id.bandwidth == 0.0f && id.spacing == 0.0f && id.baud == 0.0f && id.period == 0.0f,
            "silence metrics zero");

    std::vector<int16_t> noise(15 * kRate);
    std::mt19937 rng(20261219);
    std::uniform_int_distribution<int> dist(-1500, 1500);
    for (auto& s : noise) s = static_cast<int16_t>(dist(rng));
    id = check(noise, 0, 1500);
    require(!id.mode, "noise must be unknown");
    require(id.reason.find("No signal") != std::string::npos, "noise reason");
    require(id.bandwidth == 0.0f && id.spacing == 0.0f && id.baud == 0.0f && id.period == 0.0f,
            "noise metrics zero");
}

void test_continuous_carrier() {
    auto pcm = synth_carrier(6 * kRate, 1500.0, 7000);
    SignalId id = check(pcm, 0, 1500);
    require(!id.mode, "continuous carrier must not suggest a decoder");
    require(id.reason.find("carrier") != std::string::npos, "carrier reason");
}

void test_unfamiliar_modulation() {
    // Unfamiliar 4-FSK: 30 Hz spacing, 25 baud, non-WSPR/FT parameters.
    constexpr int sym = kRate / 25;
    std::vector<int16_t> pcm(10 * kRate, 0);
    uint32_t state = 0x9e3779b9u;
    double phase = 0.0;
    for (int i = 0; i * sym < int(pcm.size()); ++i) {
        state = state * 1664525u + 1013904223u;
        const int tone = int((state >> 24) & 3u);
        const double hz = 1450.0 + tone * 30.0;
        const double step = 2.0 * kPi * hz / kRate;
        for (int n = 0; n < sym && i * sym + n < int(pcm.size()); ++n) {
            pcm[size_t(i * sym + n)] = static_cast<int16_t>(std::lround(7000.0 * std::sin(phase)));
            phase += step;
            if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
        }
    }
    SignalId id = check(pcm, 0, 1480);
    require(!id.mode, "unfamiliar modulation must be unknown");
    require(id.reason.find("Unrecognized") != std::string::npos, "unfamiliar reason");
}

void test_ft4_positive() {
    require(kFt4Tones.size() == 105, "FT4 fixture length");
    constexpr size_t slot = 90000;
    auto pcm = synth_fsk(kFt4Tones, 1250.0, double(kRate) / (0.048 * kRate), 576, slot,
                         (slot - 105 * 576) / 2, 8000);
    require(!check(std::span(pcm).first(slot-1),0,1250).mode,"partial FT4 slot must remain unknown");
    require(!check(pcm,12,1250).mode,"misaligned FT4 slot must remain unknown");
    SignalId id = check(pcm, 0, 1250);
    require(id.mode && *id.mode == Mode::FT4, "FT4 decode at cursor");
    require(id.reason.find("CQ K1ABC FN42") != std::string::npos, "FT4 decoded message");
    require(std::abs(id.bandwidth - 83.33f) < 0.1f && std::abs(id.spacing - 20.833f) < 0.05f,
            "FT4 spacing/width");
    require(std::abs(id.baud - 20.833f) < 0.05f && std::abs(id.period - 7.5f) < 0.01f,
            "FT4 baud/period");

    // Carrier sharing the passband is incompatible with an FT4 suggestion.
    auto carrier = synth_carrier(slot, 1280.0, 5000);
    for (size_t i = 0; i < slot; ++i) pcm[i] = static_cast<int16_t>(int(pcm[i]) + int(carrier[i]));
    SignalId overlap = check(pcm, 0, 1250);
    require(!overlap.mode, "overlapping FT4 + carrier must be unknown");
}

void test_ft8_positive_and_off_cursor() {
    require(kFt8Tones.size() == 79, "FT8 fixture length");
    constexpr size_t slot = 15 * kRate;
    auto pcm = synth_fsk(kFt8Tones, 1500.0, 6.25, 1920, slot,
                         (slot - 79 * 1920) / 2, 8000);
    add_noise(pcm, 700, 4242);
    SignalId id = check(pcm, kBaseTick, 1500);
    require(id.mode && *id.mode == Mode::FT8, "FT8 decode at cursor");
    require(id.reason.find("CQ K1ABC FN42") != std::string::npos, "FT8 decoded message");
    require(std::abs(id.bandwidth - 50.0f) < 0.1f && std::abs(id.spacing - 6.25f) < 0.01f &&
                std::abs(id.baud - 6.25f) < 0.01f && std::abs(id.period - 15.0f) < 0.01f,
            "FT8 metrics");

    auto off = synth_fsk(kFt8Tones, 2000.0, 6.25, 1920, slot,
                         (slot - 79 * 1920) / 2, 8000);
    SignalId none = check(off, kBaseTick, 1500);
    require(!none.mode, "off-cursor FT8 must not be suggested at cursor");
    require(none.reason.find("No signal") != std::string::npos, "off-cursor reason");
    SignalId positive = check(off, kBaseTick, 2000);
    require(positive.mode && *positive.mode == Mode::FT8, "off-cursor carrier positive at its own cursor");
}

void test_js8_normal() {
    require(kJs8Tones.size() == 79, "JS8 fixture length");
    constexpr size_t slot = 15 * kRate;
    auto pcm = synth_fsk(kJs8Tones, 637.5, 6.25, 1920, slot, kRate / 2, 8000);
    SignalId id = check(pcm, kBaseTick, 650);
    require(id.mode && *id.mode == Mode::JS8, "JS8 Normal decode at cursor");
    require(id.reason.find("WO7I") != std::string::npos, "JS8 decoded message");
    require(std::abs(id.bandwidth - 50.0f) < 0.1f && std::abs(id.spacing - 6.25f) < 0.01f &&
                std::abs(id.baud - 6.25f) < 0.01f && std::abs(id.period - 15.0f) < 0.01f,
            "JS8 metrics");
}

void test_cw_positive() {
    // "CQ CQ DE N0CALL 73" at 20 WPM, 900 Hz; different from the 700 Hz UI pitch.
    auto pcm = synth_cw("-.-. --.-/-.-. --.-/-.. ./-. ----- -.-. .- .-.. .-../--... ...--",
                        20, 900, 350);
    SignalId id = check(pcm, 0, 900);
    require(id.mode && *id.mode == Mode::CW, "CW decode at cursor");
    require(id.reason.find("CQ") != std::string::npos, "CW decoded text");
    require(id.tone_hz >= 890 && id.tone_hz <= 910, "CW detected tone near cursor");
    require(id.spacing == 0.0f && id.period == 0.0f, "CW non-slotted metrics");
    require(id.baud > 10.0f && id.baud < 25.0f, "CW baud estimate");
}

// Found live: keyed signals that are not CW. A tone pulsed at a steady rate
// (fax phasing, on 2320 Hz) decodes only as lone dots and dashes, and an
// MFSK signal hopping over 8 tones 30 Hz apart (Olivia-like) is too wide.
void test_cw_negatives() {
    // Script of only E, T and I, keyed like CW.
    const auto pulsed = synth_cw(". . -/. . ../- . ./. - ./. . ./-/. ..", 20, 2320, 350);
    SignalId id = check(pulsed, 0, 2320);
    require(!id.mode || *id.mode != Mode::CW, "pulsed tone of only E/T/I called CW: " + id.reason);
    std::vector<int16_t> mfsk(size_t(kRate) * 30);
    std::minstd_rand rng(7);
    double phase = 0;
    for (size_t i = 0; i < mfsk.size(); ++i) {
        static double hz = 2450;
        if (i % (kRate / 31) == 0) hz = 2400 + 30.0 * double(rng() % 8);
        const bool on = (i / (kRate * 2)) % 3 != 2; // overs with pauses, keyed like CW at a large scale
        phase += 2 * kPi * hz / kRate;
        mfsk[i] = static_cast<int16_t>(on ? std::lround(6000 * std::sin(phase)) : 0);
    }
    add_noise(mfsk, 300, 11);
    id = check(mfsk, 0, 2500);
    require(!id.mode || *id.mode != Mode::CW, "8-tone MFSK called CW: " + id.reason);
}

void test_wspr_partial() {
    // 60 s of a WSPR transmission aligned to an even 120 s UTC slot.
    constexpr size_t slot = 120 * kRate; // 120 s in 12 kHz ticks/samples.
    auto pcm = synth_wspr(60 * kRate, 1500.0, 7000);
    SignalId id = check(pcm, static_cast<int64_t>(slot), 1502);
    require(id.mode && *id.mode == Mode::WSPR, "WSPR partial sync");
    require(id.reason.find("WSPR sync") != std::string::npos &&
                id.reason.find("partial") != std::string::npos,
            "WSPR reason explicitly partial");
    require(std::abs(id.spacing - 1.46484f) < 0.001f && std::abs(id.baud - 1.46484f) < 0.001f &&
                std::abs(id.period - 120.0f) < 0.01f,
            "WSPR metrics");

    // Too short to validate sync: explicit unknown, not a guess.
    auto short_pcm = synth_wspr(5 * kRate, 1500.0, 7000);
    SignalId ins = check(short_pcm, static_cast<int64_t>(slot), 1502);
    require(!ins.mode, "short WSPR must be unknown");
    require(ins.reason.find("WSPR") != std::string::npos, "short WSPR reason");
}

} // namespace

int main() try {
    test_silence_and_noise();
    test_continuous_carrier();
    test_unfamiliar_modulation();
    test_ft4_positive();
    test_ft8_positive_and_off_cursor();
    test_js8_normal();
    test_cw_positive();
    test_cw_negatives();
    test_wspr_partial();
    std::cout << "signal_id tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
