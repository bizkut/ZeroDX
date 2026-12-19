#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {
using zdx::hf::Kind;
constexpr std::string_view payload =
    "10101101" "00" "111011101" "00" "1" "00" "101011101" "00" // CQ W
    "110101101" "00" "1" "00" "11" "00" "1" "00" "101" "00" // 7 e t
    "1" "00" "11111111" "00" "111111111" "00" "11111" "00"  //  3! CR
    "11101" "00" "1010101011" "00" "1110110101" "00";        // LF NUL DEL
constexpr char answer[] = "CQ W7 e t 3!\r\n\0\x7f";
constexpr std::string_view expected(answer, sizeof(answer) - 1);
constexpr int64_t firstTick = 1234567;

void check(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

struct Pcm {
    std::vector<int16_t> samples;
    uint32_t seed = 0x41d721db;

    double noise() {
        seed = 1664525u * seed + 1013904223u;
        return (seed >> 8) / 8388608.0 - 1;
    }

    void quiet(int count, double noisePeak, double tone = 0, double level = 0) {
        for (int i = 0; i < count; ++i) {
            const double v = level * std::cos(2 * std::numbers::pi * tone * i / 12000.0);
            samples.push_back(static_cast<int16_t>(std::lround(v + noisePeak * noise())));
        }
    }

    // Independent differential modulation: interpolate opposite phase states
    // with a half cosine between their centers, or hold identical states.
    void signal(std::string_view bits, double period, double tone, double level,
                double noisePeak, double phase) {
        std::vector<int> symbols{1};
        for (char bit : bits) symbols.push_back(bit == '0' ? -symbols.back() : symbols.back());
        symbols.push_back(symbols.back());
        for (int i = 0; i < static_cast<int>(bits.size() * period); ++i) {
            const double position = 0.5 + (i + 0.39) / period;
            const auto left = static_cast<size_t>(position);
            const double envelope = symbols[left] == symbols[left + 1] ? symbols[left] :
                symbols[left] * std::cos(std::numbers::pi * (position - left));
            const double carrier = std::cos(2 * std::numbers::pi * tone * i / 12000.0 + phase);
            samples.push_back(static_cast<int16_t>(std::lround(level * envelope * carrier + noisePeak * noise())));
        }
    }
};

struct Reception {
    std::string text;
    std::vector<int64_t> timestamps;
    std::unique_ptr<zdx::hf::Decoder> decoder;

    Reception(Kind kind, int tone) : decoder(zdx::hf::psk({.kind = kind, .tone = tone}, {
        .text = [this](int64_t tick, std::string_view data) {
            text.append(data);
            timestamps.push_back(tick);
        },
    })) {}

    void feed(const Pcm& pcm, size_t from, size_t to) {
        constexpr std::array<size_t, 9> chunks{1, 379, 27, 4183, 5, 809, 199, 500, 12};
        for (size_t next = 0; from < to; ++next) {
            const size_t count = std::min(chunks[next % chunks.size()], to - from);
            decoder->push(firstTick + static_cast<int64_t>(from), std::span(pcm.samples).subspan(from, count));
            from += count;
        }
    }
};

void knownAnswer(Kind kind, int period) {
    Pcm pcm;
    pcm.quiet(period * 7 + period / 3 + 17, 90, 1001, 3200);
    Reception rx(kind, 0);
    rx.feed(pcm, 0, pcm.samples.size());
    check(rx.text.empty(), "unmodulated carrier emitted text");
    const auto begin = pcm.samples.size();
    const auto message = std::string(32, '0') + std::string(payload) + std::string(24, '1');
    pcm.signal(message, period, 1000 + 0.16 * 12000 / period, 2700, 105, 1.17);
    rx.feed(pcm, begin, pcm.samples.size());
    rx.decoder->finish();
    check(rx.text == expected, "default tone did not decode known ASCII text");
    check(rx.timestamps.front() > firstTick + static_cast<int64_t>(begin + 32 * period) &&
          rx.timestamps.back() < firstTick + static_cast<int64_t>(pcm.samples.size()), "absolute text timestamps outside message");
    check(std::adjacent_find(rx.timestamps.begin(), rx.timestamps.end(), std::greater_equal<int64_t>{}) ==
          rx.timestamps.end(), "text timestamps did not increase");
}

void weakAndSkewed(Kind kind, int period) {
    Pcm pcm;
    pcm.quiet(23 * period + period / 5 + 11, 2000);
    Reception rx(kind, 1433);
    rx.feed(pcm, 0, pcm.samples.size());
    check(rx.text.empty(), "white noise emitted text");
    const auto begin = pcm.samples.size();
    std::string bits(40, '0');
    std::string want;
    for (int i = 0; i < 5; ++i) {
        bits += payload;
        want += expected;
    }
    // Over this fixture the uncorrected timing would drift by over a symbol.
    pcm.signal(bits, period * 0.9978, 1433 - 0.17 * 12000 / period, 1200, 1850, 2.21);
    rx.feed(pcm, begin, pcm.samples.size());
    rx.decoder->finish();
    if (rx.text != want) {
        const auto mismatch = std::mismatch(rx.text.begin(), rx.text.end(), want.begin(), want.end());
        throw std::runtime_error("weak noisy signal with detuning and clock skew: first mismatch at byte " +
            std::to_string(mismatch.first - rx.text.begin()) + ", received " + std::to_string(rx.text.size()) +
            " of " + std::to_string(want.size()) + " bytes");
    }
}

void interruption(Kind kind, int period) {
    Pcm pcm;
    pcm.quiet(5 * period + period / 7 + 2, 0);
    // 'e' is complete; 't' doesn't have its second separator bit.
    pcm.signal(std::string(27, '0') + "11001010", period, 1125, 1800, 20, -0.22);
    const auto cut = pcm.samples.size();
    Reception atEof(kind, 1125), restarted(kind, 1125);
    atEof.feed(pcm, 0, cut);
    atEof.decoder->finish();
    check(atEof.text == "e", "EOF emitted a partial word or lost a complete one");
    restarted.feed(pcm, 0, cut);
    pcm.quiet(33 * period + period / 6 + 9, 880);
    const auto resume = pcm.samples.size();
    restarted.feed(pcm, cut, resume);
    check(restarted.text == "e", "loss of carrier completed a partial word");
    pcm.signal(std::string(29, '0') + "11100110100", period, 1125 + 0.1 * 12000 / period, 1750, 130, 2.75);
    restarted.feed(pcm, resume, pcm.samples.size());
    restarted.decoder->finish();
    check(restarted.text == "eoi", "decoder did not reacquire after interruption");
}
} // namespace

// V ID: each PSK rate is named, with the carrier it found, on a signal away
// from the 1000 Hz default; noise and a plain carrier are not.
void identification(Kind kind, int period, zdx::Mode mode) {
    Pcm pcm;
    pcm.quiet(12000, 300);
    std::string bits(40, '0');
    for (int i = 0; i < 6; ++i) bits += payload;
    pcm.signal(bits + std::string(24, '1'), period, 1433, 2400, 300, 0.4);
    pcm.quiet(6000, 300);
    const auto id = zdx::hf::identify_data(pcm.samples, firstTick, 1450, 14070000);
    check(id.mode == mode && std::abs(id.tone_hz - 1433) <= 6,
          "V ID missed PSK or its carrier: " + id.reason + " at " + std::to_string(id.tone_hz));
    Pcm noise;
    noise.quiet(12000 * 20, 2500);
    check(!zdx::hf::identify_data(noise.samples, firstTick, 1450, 14070000).mode, "V ID named a mode in noise");
    Pcm carrier;
    carrier.quiet(12000 * 20, 200, 1433, 3000);
    check(!zdx::hf::identify_data(carrier.samples, firstTick, 1450, 14070000).mode, "V ID named a mode on a carrier");
}

int main() {
    identification(Kind::Psk31, 384, zdx::Mode::PSK31);
    identification(Kind::Psk63, 192, zdx::Mode::PSK63);
    identification(Kind::Psk125, 96, zdx::Mode::PSK125);
    for (auto [kind, period] : {std::pair{Kind::Psk31, 384}, {Kind::Psk63, 192}, {Kind::Psk125, 96}}) {
        try {
            knownAnswer(kind, period);
            weakAndSkewed(kind, period);
            interruption(kind, period);
        } catch (const std::exception& e) {
            std::cerr << "BPSK @ " << 12000.0 / period << " baud: " << e.what() << '\n';
            return 1;
        }
    }
}
