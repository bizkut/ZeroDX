#include "core/cw/cw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <random>
#include <string_view>
#include <vector>

namespace {

constexpr int rate = 12000;

// The literal timing script is independent of the decoder's Morse table.
// A space is a character boundary; '/' is a word boundary.
std::vector<int16_t> synthesize(std::string_view script, int wpm, int pitch, int noise) {
    const int unit = rate * 6 / (5 * wpm);
    std::minstd_rand rng(42358);
    std::vector<int16_t> pcm;
    const auto append = [&](int samples, double amplitude) {
        for (int j = 0; j < samples; ++j) {
            const double t = static_cast<double>(pcm.size()) / rate;
            const double signal = amplitude * std::sin(2 * std::numbers::pi * pitch * t + 0.7);
            const double adjacent = noise * 0.8 * std::sin(2 * std::numbers::pi * (pitch + 305) * t);
            const int white = static_cast<int>(rng() % (2 * noise + 1)) - noise;
            pcm.push_back(static_cast<int16_t>(signal + adjacent + white));
        }
    };
    append(script.empty() ? rate * 3 : rate / 2 + 11, 0);
    const auto interval = [&] { return unit + static_cast<int>(rng() % (unit / 6 + 1)) - unit / 12; };
    for (std::size_t i = 0; i < script.size(); ++i) {
        switch (script[i]) {
        case ' ': append(3 * interval(), 0); break;
        case '/': append(7 * interval(), 0); break;
        default:
            if (i && (script[i - 1] == '.' || script[i - 1] == '-')) {
                append(interval(), 0);
            }
            append((script[i] == '-' ? 3 : 1) * interval(), 4000 + rng() % 3500);
            break;
        }
    }
    // No trailing silence: finish() must drain the detector and last character.
    return pcm;
}

bool matches(std::string_view context, std::string_view actual, std::string_view expected) {
    if (actual == expected) {
        return true;
    }
    std::cerr << context << ": expected [" << expected << "], got [" << actual << "]\n";
    return false;
}

bool fixture(std::string_view script, std::string_view expected, int wpm, int pitch, int noise,
             bool hide_e_t = false) {
    auto pcm = synthesize(script, wpm, pitch, noise);
    zdx::CwDecoder decoder(pitch, hide_e_t);
    std::string text = decoder.push(pcm);
    if (!matches("whole PCM before EOF", text, expected.substr(0, expected.size() - 1))) {
        return false;
    }
    text += decoder.finish();
    if (!matches("whole PCM after EOF", text, expected)) {
        return false;
    }
    constexpr std::array<std::size_t, 7> chunks{1, 59, 186, 5, 1024, 61, 317};
    std::span<const int16_t> remaining(pcm);
    text.clear();
    for (std::size_t i = 0; !remaining.empty(); ++i) {
        const auto chunk = remaining.first(std::min(chunks[i % chunks.size()], remaining.size()));
        text += decoder.push(chunk);
        remaining = remaining.subspan(chunk.size());
    }
    text += decoder.finish();
    return matches("fragmented PCM after EOF", text, expected);
}

} // namespace

int main() {
    if (!fixture("-.-. --.-/-.-. --.-/-.. ./-. ----- -.-. .- .-.. .-../--... ...-- ..--..",
                 "CQ CQ DE N0CALL 73?", 12, 700, 3400) ||
        !fixture("- . ... -/.---- ..--- ...-- ....- ...../-..-./-.... --... ---.. ----. ----- .-.-.-",
                 "TEST 12345 / 67890.", 36, 930, 2500) ||
        // Live listening drops words of only E and T; TEST keeps its leading T and E.
        !fixture(". - ./. ./-/- . ... -/-.-. --.-", "TEST CQ", 20, 700, 1000, true) ||
        // By default (beacon IDs, V ID) they are kept: TT, ET.
        !fixture("- -/. -/-.-. --.-", "TT ET CQ", 20, 700, 1000)) {
        return 1;
    }

    zdx::CwDecoder decoder;
    const std::vector<int16_t> silence(rate * 3);
    if (!matches("silence", decoder.push(silence), "") ||
        !matches("silence EOF", decoder.finish(), "") ||
        !matches("unkeyed noise", decoder.push(synthesize("", 20, 700, 3600)), "") ||
        !matches("noise EOF", decoder.finish(), "")) {
        return 1;
    }
    const auto interrupted = synthesize("-.-.", 20, 700, 1000);
    decoder.push(interrupted);
    decoder.reset();
    return matches("reset drops partial letter", decoder.finish(), "") ? 0 : 1;
}
