#include "core/wspr/wspr.hpp"

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <future>
#include <iostream>
#include <memory>

int main(int argc, char** argv) {
    constexpr int64_t utc = 1430039880; // 2015-04-26 09:18:00 UTC
    constexpr int dial_hz = 14'095'600;
    constexpr int frames = 120 * zdx::sample_rate;
    if (argc != 2) return 1;

    SF_INFO info{};
    const std::unique_ptr<SNDFILE, decltype(&sf_close)> file(sf_open(argv[1], SFM_READ, &info), sf_close);
    if (!file || info.channels != 1 || info.samplerate != zdx::sample_rate || info.frames != frames) {
        std::cerr << "Cannot read full WSJT-X sample: " << argv[1] << '\n';
        return 1;
    }
    std::vector<int16_t> pcm(frames);
    if (sf_readf_short(file.get(), pcm.data(), pcm.size()) != frames) return 1;

    if (!zdx::decode_wspr(std::span(pcm).first(frames - 1), utc, dial_hz).empty() ||
        !zdx::decode_wspr(pcm, utc + 1, dial_hz).empty()) {
        std::cerr << "WSPR decoded an incomplete or unaligned slot\n";
        return 1;
    }

    // The receiver decodes off the UI thread. Exercise the default worker stack.
    const auto messages = std::async(std::launch::async, [&] { return zdx::decode_wspr(pcm, utc, dial_hz); }).get();
    const auto known = std::ranges::any_of(messages, [](const zdx::Message& spot) {
        // WSJT-X wsprd 2.6.1: WD4LHT EL89 30 at 14.0970891 MHz and DT +0.62 s.
        return spot.text == "WD4LHT EL89 30" && std::abs(spot.hz - 1489.1f) < 0.5f &&
               std::abs(spot.dt - 0.62f) < 0.15f;
    });
    if (known) return 0;
    std::cerr << "Missing WD4LHT EL89 30 near 1489.1 Hz / +0.62 s; received:\n";
    for (const auto& spot : messages) std::cerr << spot.text << ' ' << spot.hz << ' ' << spot.dt << '\n';
    return 1;
}
