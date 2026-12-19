#include "core/js8/js8.hpp"

#include "DecodedText.h"
#include "gfsk8modem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr int kRate = 12000;
constexpr int kSlotSeconds = 15;
constexpr int kSlotSamples = kRate * kSlotSeconds;
constexpr int kSymbolSamples = 1920;
constexpr double kToneSpacing = 6.25;
constexpr int kNormalSymbols = 79;

void require(bool ok, std::string_view what) {
    if (!ok) throw std::runtime_error("JS8 test failed: " + std::string(what));
}

std::string trim_ascii(std::string text) {
    auto is_space = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    std::size_t first = 0;
    while (first < text.size() && is_space(static_cast<unsigned char>(text[first])))
        ++first;
    std::size_t last = text.size();
    while (last > first && is_space(static_cast<unsigned char>(text[last - 1])))
        --last;
    return text.substr(first, last - first);
}

struct KnownAnswer {
    double hz = 0.0;
    std::string expected;
    std::string tones;
};

KnownAnswer load_known_answer() {
    std::ifstream in(JS8_KNOWN_ANSWER_FIXTURE);
    require(static_cast<bool>(in), "cannot open independent tone fixture");
    KnownAnswer answer;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line.front() == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto key = line.substr(0, eq);
        auto value = line.substr(eq + 1);
        if (key == "hz") answer.hz = std::stod(value);
        else if (key == "expected") answer.expected = value;
        else if (key == "tones") answer.tones = value;
    }
    require(answer.hz > 0.0 && !answer.expected.empty(), "fixture missing hz/expected");
    require(answer.tones.size() == kNormalSymbols, "fixture must contain 79 JS8 tones");
    return answer;
}

// Independent FSK synthesizer driven only by the fixture's hard tones. This
// intentionally does not call gfsk8::encode, modulate or pack.
std::vector<int16_t> synth_known_answer(KnownAnswer const &answer, double start_s,
                                        int amplitude = 8000) {
    std::array<int, kNormalSymbols> tones{};
    for (int i = 0; i < kNormalSymbols; ++i) {
        char c = answer.tones[static_cast<std::size_t>(i)];
        require(c >= '0' && c <= '7', "fixture tone outside 0..7");
        tones[static_cast<std::size_t>(i)] = c - '0';
    }

    std::vector<int16_t> pcm(kSlotSamples, 0);
    int const start = static_cast<int>(std::llround(start_s * kRate));
    require(start >= 0 && start + kNormalSymbols * kSymbolSamples <= kSlotSamples,
            "signal does not fit inside slot");

    double phase = 0.0;
    int cursor = start;
    for (int symbol = 0; symbol < kNormalSymbols; ++symbol) {
        double const hz = answer.hz + tones[static_cast<std::size_t>(symbol)] * kToneSpacing;
        double const step = 2.0 * std::numbers::pi * hz / kRate;
        for (int n = 0; n < kSymbolSamples; ++n, ++cursor) {
            pcm[static_cast<std::size_t>(cursor)] =
                static_cast<int16_t>(std::lround(amplitude * std::sin(phase)));
            phase += step;
            if (phase > 2.0 * std::numbers::pi) phase -= 2.0 * std::numbers::pi;
        }
    }
    return pcm;
}

void known_answer_control() {
    auto answer = load_known_answer();
    auto pcm = synth_known_answer(answer, 0.5);

    auto messages = zdx::Js8Decoder{}.decode(pcm, 1700000100LL);
    require(messages.size() == 1, "expected exactly one known-answer message");
    auto const &msg = messages.front();
    if (msg.text != answer.expected) {
        std::cerr << "got [" << msg.text << "] expected [" << answer.expected << "]\n";
        throw std::runtime_error("known-answer text mismatch");
    }
    require(std::isfinite(msg.hz) && std::abs(msg.hz - answer.hz) < 5.0f,
            "known-answer audio frequency out of range");
    require(std::isfinite(msg.dt) && std::abs(msg.dt) < 1.0f,
            "known-answer timing offset out of range");
    std::cout << "known answer: " << msg.text << "  hz=" << msg.hz
              << "  dt=" << msg.dt << '\n';
}

void noise_controls() {
    std::vector<int16_t> silence(kSlotSamples, 0);
    zdx::Js8Decoder decoder;
    require(decoder.decode(silence, 1700001000LL).empty(),
            "silence produced a decode");

    std::mt19937 rng(0x4a5338u);
    std::uniform_int_distribution<int> quiet(-1200, 1200);
    std::vector<int16_t> noise(kSlotSamples);
    for (auto &sample : noise)
        sample = static_cast<int16_t>(quiet(rng));
    require(decoder.decode(noise, 1700001030LL).empty(),
            "noise-only control produced a decode");
    std::cout << "noise controls: clean\n";
}

void multiframe_control() {
    zdx::Js8Decoder decoder;
    std::string const text =
        "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 0123456789 "
        "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG";

    auto frames = gfsk8::pack("K1TEST", "DM79", text,
                             gfsk8::Submode::Normal);
    require(frames.size() >= 2, "pack did not produce a multi-frame message");

    std::string expected;
    for (auto const &frame : frames) {
        DecodedText parsed(frame.payload, frame.frameType,
                           static_cast<int>(gfsk8::Submode::Normal));
        expected += parsed.message();
    }
    expected = trim_ascii(expected);
    require(expected.find("QUICK BROWN FOX") != std::string::npos,
            "multi-frame expected text is not readable");

    constexpr int64_t base_utc = 1700001990LL;
    zdx::Js8Decoder interrupted;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        auto pcm_float = gfsk8::modulate(gfsk8::Submode::Normal,
                                         frames[i].frameType,
                                         frames[i].payload, 1500.0);
        require(!pcm_float.empty(), "modulate failed for multi-frame payload");

        std::vector<int16_t> pcm(kSlotSamples, 0);
        std::size_t const n = std::min(pcm_float.size(), pcm.size());
        for (std::size_t j = 0; j < n; ++j) {
            double sample = std::clamp(static_cast<double>(pcm_float[j]), -1.0, 1.0);
            pcm[j] = static_cast<int16_t>(std::lround(sample * 16000.0));
        }

        auto utc = base_utc + static_cast<int64_t>(i) * kSlotSeconds;
        if (i + 1 == frames.size())
            require(zdx::Js8Decoder{}.decode(pcm, utc).empty(),
                    "new session emitted a trailing fragment as a complete message");
        if (i + 2 == frames.size()) {
            require(interrupted.decode(pcm, utc).empty(), "partial frame reported before gap");
        } else if (i + 1 == frames.size()) {
            require(interrupted.decode(pcm, utc + kSlotSeconds).empty(),
                    "trailing fragment joined across a missing slot");
        }
        auto got = decoder.decode(pcm, utc);
        if (i + 1 < frames.size()) {
            require(got.empty(), "partial multi-frame emitted before last frame");
        } else {
            require(got.size() == 1, "last multi-frame did not emit one message");
            if (got.front().text != expected) {
                std::cerr << "got [" << got.front().text << "] expected ["
                          << expected << "]\n";
                throw std::runtime_error("multi-frame assembly text mismatch");
            }
            std::cout << "multi-frame: " << frames.size() << " frames -> "
                      << got.front().text << '\n';
        }
    }
}

// JS8Call a7ff1be (commons.h, JS8Submode.cpp, JS8.hpp): samples per symbol,
// start delay, period and Costas arrays per speed. Normal keeps the original
// arrays; the other speeds use the modified ones. Payload tones are shared.
struct Speed {
    zdx::Mode mode;
    gfsk8::Submode submode;
    int sps, delay_ms, period;
    bool modified;
};
constexpr std::array<Speed, 4> kSpeeds{{
    {zdx::Mode::JS8, gfsk8::Submode::Normal, 1920, 500, 15, false},
    {zdx::Mode::JS8Fast, gfsk8::Submode::Fast, 1200, 200, 10, true},
    {zdx::Mode::JS8Turbo, gfsk8::Submode::Turbo, 600, 100, 6, true},
    {zdx::Mode::JS8Slow, gfsk8::Submode::Slow, 3840, 500, 30, true},
}};
constexpr int kOriginal[3][7]{{4, 2, 5, 6, 1, 3, 0}, {4, 2, 5, 6, 1, 3, 0}, {4, 2, 5, 6, 1, 3, 0}};
constexpr int kModified[3][7]{{0, 6, 2, 3, 5, 4, 1}, {1, 5, 0, 2, 3, 6, 4}, {2, 5, 0, 6, 4, 1, 3}};

// The WO7I payload with the speed's sync blocks at symbols 0, 36 and 72,
// synthesized at the speed's symbol rate with the test's own FSK modulator.
std::vector<int16_t> synth_speed(KnownAnswer const &answer, Speed const &speed, int slot_samples) {
    std::string tones = answer.tones;
    for (int block = 0; block < 3; ++block)
        for (int i = 0; i < 7; ++i) {
            const int original = kOriginal[block][i];
            require(tones[static_cast<std::size_t>(block * 36 + i)] - '0' == original,
                    "fixture sync block differs from JS8Call's original Costas array");
            tones[static_cast<std::size_t>(block * 36 + i)] =
                char('0' + (speed.modified ? kModified[block][i] : original));
        }
    std::vector<int16_t> pcm(static_cast<std::size_t>(slot_samples), 0);
    const double spacing = double(kRate) / speed.sps;
    std::size_t cursor = static_cast<std::size_t>(speed.delay_ms * kRate / 1000);
    require(cursor + std::size_t(kNormalSymbols) * speed.sps <= pcm.size(), "speed signal does not fit");
    double phase = 0.0;
    for (char tone : tones) {
        const double step = 2.0 * std::numbers::pi * (answer.hz + (tone - '0') * spacing) / kRate;
        for (int n = 0; n < speed.sps; ++n, ++cursor) {
            pcm[cursor] = static_cast<int16_t>(std::lround(8000 * std::sin(phase)));
            phase = std::fmod(phase + step, 2.0 * std::numbers::pi);
        }
    }
    return pcm;
}

void speed_controls() {
    auto answer = load_known_answer();
    // A UTC second divisible by 60: aligned for every period.
    constexpr int64_t utc = 1700000400LL;
    for (auto const &speed : kSpeeds) {
        const int slot = zdx::slot_samples(speed.mode);
        require(slot == speed.period * kRate, "slot length differs from JS8Call's period");
        auto pcm = synth_speed(answer, speed, slot);
        auto got = zdx::Js8Decoder{speed.mode}.decode(pcm, utc);
        require(got.size() == 1 && got.front().text == answer.expected,
                std::string("known answer not decoded at ") + zdx::label(speed.mode));
        require(std::abs(got.front().hz - answer.hz) < 0.8 * kRate / speed.sps,
                "speed audio frequency out of range");
        // The same audio inside a Normal slot is not Normal: wrong sync and rate.
        if (speed.mode != zdx::Mode::JS8 && speed.period < 15) {
            std::vector<int16_t> normal(kSlotSamples, 0);
            std::copy(pcm.begin(), pcm.end(), normal.begin());
            require(zdx::Js8Decoder{}.decode(normal, utc).empty(), "Normal decoder accepted another speed");
        }
        std::cout << "known answer " << zdx::label(speed.mode) << ": " << got.front().text << '\n';
    }
    // Slow cannot fit a Normal slot (25 s of symbols), so check the reverse:
    // Normal audio inside a Slow slot is not Slow.
    std::vector<int16_t> slow(static_cast<std::size_t>(zdx::slot_samples(zdx::Mode::JS8Slow)), 0);
    const auto normal = synth_speed(answer, kSpeeds[0], kSlotSamples);
    std::copy(normal.begin(), normal.end(), slow.begin());
    require(zdx::Js8Decoder{zdx::Mode::JS8Slow}.decode(slow, utc).empty(), "Slow decoder accepted Normal audio");
}

// Multi-frame assembly per speed: completes only on consecutive periods.
void speed_assembly() {
    for (auto const &speed : kSpeeds) {
        if (speed.mode == zdx::Mode::JS8) continue; // covered by multiframe_control
        auto frames = gfsk8::pack("K1TEST", "DM79", "CQ CQ THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG",
                                  speed.submode);
        require(frames.size() >= 2, "pack did not produce a multi-frame message");
        const int slot = zdx::slot_samples(speed.mode);
        constexpr int64_t base = 1700001600LL; // divisible by 60
        zdx::Js8Decoder joined{speed.mode}, gapped{speed.mode};
        std::size_t complete = 0;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            auto wave = gfsk8::modulate(speed.submode, frames[i].frameType, frames[i].payload, 1500.0);
            std::vector<int16_t> pcm(static_cast<std::size_t>(slot), 0);
            for (std::size_t j = 0; j < std::min(wave.size(), pcm.size()); ++j)
                pcm[j] = static_cast<int16_t>(std::lround(std::clamp(double(wave[j]), -1.0, 1.0) * 16000.0));
            const auto utc = base + static_cast<int64_t>(i) * speed.period;
            complete += joined.decode(pcm, utc).size();
            // One skipped period before the last frame must not join.
            const auto late = i + 1 == frames.size() ? utc + speed.period : utc;
            require(gapped.decode(pcm, late).empty() || i + 1 < frames.size(), "frames joined across a gap");
        }
        require(complete == 1, std::string("multi-frame message not assembled at ") + zdx::label(speed.mode));
        std::cout << "multi-frame " << zdx::label(speed.mode) << ": " << frames.size() << " frames\n";
    }
}

} // namespace

// Strongest Normal-channel payloads reported by JS8Call 2.2.0's js8 -8 -d 3
// for the nine complete slots of the external SigIDWiki recording.
static void reference_frames(const char* path) {
    constexpr std::array<std::string_view, 9> expected{
        "+HQDizrlfOT+", "tU+E9m1UvIXR", "+fVuRmk0D+gt", "t0XjudB3rbOP",
        "rGrXtVoxGN++", "tZ1lbsT2tcGl", "+q+KbvhgEyGT", "zrEIzhUkL8UG", "y1ot9R5F++++"};
    std::ifstream input(path, std::ios::binary);
    gfsk8::Decoder modem(1, 200, 4000);
    std::vector<int16_t> ring(60 * kRate);
    for (size_t i = 0; i < expected.size(); ++i) {
        input.read(reinterpret_cast<char*>(ring.data() + ring.size() - kSlotSamples),
                   kSlotSamples * sizeof(int16_t));
        require(input.good(), "short external capture");
        bool found = false;
        modem.decode(ring, static_cast<int>((i + 1) * kSlotSeconds), [&](const gfsk8::Decoded& f) {
            if (f.frequencyHz < 1380 || f.frequencyHz > 1410) return;
            require(f.message == expected[i] && f.frameType == (i == 8 ? 2 : 0),
                    "payload differs from JS8Call");
            found = true;
        });
        require(found, "missing JS8Call reference frame");
    }
    std::cout << "All nine main-channel JS8Call payloads matched\n";
}

int main(int argc, char** argv) {
    try {
        if (argc == 2) {
            reference_frames(argv[1]);
            return 0;
        }
        known_answer_control();
        noise_controls();
        multiframe_control();
        speed_controls();
        speed_assembly();
    } catch (std::exception const &err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
    std::cout << "JS8 known-answer tests PASSED\n";
    return 0;
}
