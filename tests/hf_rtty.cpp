#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <stdexcept>

namespace {
using namespace zdx::hf;
constexpr int64_t epoch = 21'576'000'000'397;

struct Wave {
    // Independent continuous-phase AFSK modulator. The symbol clock is expressed
    // in half-bits so the 1.5-bit stop and noninteger sample timing are explicit.
    int high = 2125;
    bool reverse = false;
    double offset = 0;
    double drift = 0;
    double samples_per_bit = 264;
    int stop_halves = 3;
    double amplitude = 4000;
    int noise = 0;
    std::vector<int16_t> pcm;
    std::mt19937 rng{0x243F6A88};
    int half_bits = 0;
    double phase = 0.823;

    void tone(bool mark, int halves) {
        half_bits += halves;
        const auto end = static_cast<size_t>(std::lround(half_bits * samples_per_bit / 2));
        for (; pcm.size() < end;) {
            const double hz = high - (mark != reverse ? 0 : 170) + offset +
                              drift * std::sin(2 * std::numbers::pi * pcm.size() / 48'000);
            phase = std::remainder(phase + 2 * std::numbers::pi * hz / 12'000, 2 * std::numbers::pi);
            const int white = static_cast<int>(rng() % (2 * noise + 1)) - noise;
            pcm.push_back(static_cast<int16_t>(std::lround(amplitude * std::sin(phase)) + white));
        }
    }

    size_t frame(unsigned code, bool stop = true) {
        const auto start = pcm.size();
        tone(false, 2);
        for (unsigned mask = 1; mask < 32; mask <<= 1) tone(code & mask, 2);
        tone(stop, stop_halves);
        return start;
    }
};

struct Received {
    std::string text;
    std::vector<int64_t> ticks;

    Sink sink() {
        return {.text = [this](int64_t tick, std::string_view value) {
            text += value;
            ticks.insert(ticks.end(), value.size(), tick);
        }, .image = {}, .status = {}};
    }
};

void feed(Decoder& decoder, std::span<const int16_t> pcm, int64_t start = epoch, bool chunked = true) {
    constexpr std::array<size_t, 10> chunks{1, 153, 8, 509, 2, 2049, 13, 17, 251, 737};
    for (size_t pos = 0, i = 0; pos < pcm.size(); ++i) {
        const auto n = chunked ? std::min(chunks[i % chunks.size()], pcm.size() - pos) : pcm.size();
        decoder.push(start + static_cast<int64_t>(pos), pcm.subspan(pos, n));
        pos += n;
    }
}

void expect(std::string_view fixture, std::string_view expected, const Received& got) {
    if (got.text != expected)
        throw std::runtime_error(std::string(fixture) + ": expected [" + std::string(expected) +
                                 "], got [" + got.text + "]");
}

void known_wave(bool reverse, bool noisy, bool short_stop = false) {
    Wave wave;
    wave.stop_halves = short_stop ? 2 : 3;
    Config config{.short_stop = short_stop};
    if (reverse) {
        config.tone = wave.high = 1485;
        config.reverse = wave.reverse = true;
    }
    if (noisy) {
        wave.offset = reverse ? -32 : 31;
        wave.drift = 7;
        wave.samples_per_bit = reverse ? 264.5 : 263.5;
        wave.amplitude = 390; // about -5.5 dB SNR before filtering
        wave.noise = 900;
    }
    wave.tone(true, 5);
    // ITU-T S.1, Table 1: LTRS, NUL, CR/LF, CQ RTTY, FIGS, punctuation,
    // WRU/BEL and national-use controls, a space still in FIGS, then LTRS.
    constexpr std::array<uint8_t, 34> codes{
        31, 0, 8, 2, 14, 23, 4, 10, 16, 16, 21, 4, 27, 16, 24, 24, 17,
        30, 29, 25, 14, 3, 5, 9, 11, 13, 20, 26, 4, 23, 31, 1, 8, 2,
    };
    size_t first = 0, last = 0;
    for (size_t i = 0; i < codes.size(); ++i) {
        last = wave.frame(codes[i]);
        if (i == 2) first = last;
    }
    if (noisy && short_stop) wave.tone(true, 2);

    Received received;
    auto decoder = rtty(config, received.sink());
    feed(*decoder, wave.pcm, epoch, noisy || reverse || short_stop);
    if (!received.text.starts_with("\r\nCQ RTTY 599+=/?:-' 1E"))
        throw std::runtime_error("complete RTTY frames did not stream before EOF");
    decoder->finish();
    decoder->finish();
    expect(noisy ? "weak, mistuned signal" : "clean signal", "\r\nCQ RTTY 599+=/?:-' 1E\r\n", received);
    const int timing_tolerance = noisy && short_stop ? 52 : 40;
    if (std::abs(received.ticks.front() - (epoch + static_cast<int64_t>(first))) > timing_tolerance ||
        std::abs(received.ticks.back() - (epoch + static_cast<int64_t>(last))) > timing_tolerance ||
        !std::is_sorted(received.ticks.begin(), received.ticks.end()))
        throw std::runtime_error("text timestamps do not track the incoming frame edges");
}

void broken_frames(bool silence_after_short_stop, bool short_stop = false) {
    Wave wave;
    wave.stop_halves = short_stop ? 2 : 3;
    wave.tone(true, 4);
    wave.frame(3);           // A
    wave.frame(27, false);   // FIGS with invalid stop must not change the shift state
    wave.tone(true, 4);
    wave.frame(10);          // R (would be 4 if FIGS had been applied)
    wave.frame(1);          // E, interrupted during the stop
    if (silence_after_short_stop) {
        const auto silent_from = wave.pcm.size() - 132; // missing last half-bit of mark
        wave.pcm.resize(wave.pcm.size() + 600, 0);
        std::fill(wave.pcm.begin() + silent_from, wave.pcm.end(), 0);
    } else {
        wave.pcm.resize(wave.pcm.size() - 66); // EOF a quarter-bit before the end
    }

    Received received;
    auto decoder = rtty({.short_stop = short_stop}, received.sink());
    feed(*decoder, wave.pcm);
    decoder->finish();
    expect("invalid stop and interrupted frame", "AR", received);
}

void alphabets() {
    Wave wave;
    wave.tone(true, 6);
    for (auto code : {27, 11, 5, 9, 13, 17, 20, 26, 30, 31, 5}) wave.frame(code);
    for (bool us : {false,true}) {
        Received got;
        auto decoder = rtty({.us_tty=us},got.sink());
        feed(*decoder,wave.pcm);
        decoder->finish();
        expect("national figures",us ? "'$!\"#&;S" : "'+=S",got);
    }
}

void discontinuity() {
    Wave before, after;
    before.tone(true, 4);
    before.frame(27);
    before.tone(false, 6); // start and first two data bits of a frame, then lost audio
    after.tone(true, 5);
    after.frame(3);
    Received received;
    auto decoder = rtty({}, received.sink());
    feed(*decoder, before.pcm);
    feed(*decoder, after.pcm, epoch + 100'000);
    decoder->finish();
    expect("sample-clock gap", "A", received);
}

void noise_only() {
    Wave wave;
    wave.noise = 3000;
    wave.amplitude = 0;
    wave.tone(true, 1500);
    wave.amplitude = 4500;
    wave.offset = -85; // nonmodulated tone halfway between mark and space
    wave.tone(true, 1000);
    Received received;
    auto decoder = rtty({}, received.sink());
    feed(*decoder, wave.pcm);
    decoder->finish();
    expect("noise and unmodulated interference", "", received);
}
} // namespace

// V ID: amateur RTTY away from 2125 Hz is named with the mark it found, in
// both polarities.
void identification(bool reverse) {
    Wave wave;
    wave.high = 1600;
    wave.reverse = reverse;
    wave.noise = 300;
    wave.tone(true, 40);
    // LTRS "CQ CQ DE DLABC DLABC K" CR LF, four times.
    constexpr std::array<uint8_t, 25> codes{31, 14, 23, 4, 14, 23, 4, 9, 1, 4, 9, 18, 3, 25, 14, 4, 9, 18, 3, 25, 14, 4, 15, 8, 2};
    for (int i = 0; i < 4; ++i)
        for (auto code : codes) wave.frame(code);
    wave.tone(true, 40);
    const auto id = zdx::hf::identify_data(wave.pcm, epoch, 1520, 14080000);
    if (id.mode != zdx::Mode::RTTY || std::abs(id.tone_hz - 1600) > 6 || id.reverse != reverse ||
        id.reason.find("DLABC") == std::string::npos)
        throw std::runtime_error("V ID missed RTTY, its mark or polarity: " + id.reason);
}

int main() {
    identification(false);
    identification(true);
    known_wave(false, false);
    known_wave(false, true);
    known_wave(true, true);
    known_wave(false, false, true);
    known_wave(true, true, true);
    broken_frames(false);
    broken_frames(true);
    broken_frames(false, true);
    broken_frames(true, true);
    alphabets();
    discontinuity();
    noise_only();
}
