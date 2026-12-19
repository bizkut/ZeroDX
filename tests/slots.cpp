#include "core/slots.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace zdx;

static void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static void boundaries() {
    std::vector<Slot> out;
    Slots live(Mode::FT4, [&](Slot&& s) { out.push_back(std::move(s)); });
    constexpr int length = slot_samples(Mode::FT4);
    constexpr int64_t midnight = 1704067200LL * sample_rate;
    std::vector<int16_t> samples(length, 3);
    // Start off-boundary; delayed network delivery must not shift later samples.
    live.push(UINT32_MAX, 12000, midnight + 7, samples);
    live.push(0, 12000, midnight + length + 900, samples);
    require(out.size() == 1 && out[0].start == midnight + length && live.gaps() == 0,
            "wrong half-second alignment or sequence rollover");
    require(live.pending() == 7, "partial tail lost");
    std::fill(samples.begin(), samples.end(), 17);
    live.push(2, 12000, midnight + 2 * length + 20, samples);
    require(out.size() == 1 && live.gaps() == 1, "gap yielded a spliced slot");
    live.push(3, 12000, midnight + 3 * length + 20, samples);
    require(out.size() == 2 && out.back().start == midnight + 3 * length && out.back().samples == samples,
            "post-gap slot contains stale data");
    live.reset();
    live.push(4, 12000, midnight + 8 * length, samples);
    require(out.size() == 3 && out.back().start == midnight + 8 * length && live.pending() == 0,
            "retune or reconnect kept the previous clock");
    live.push(5, 12000, midnight + 9 * length, std::span(samples).first(123));
    live.push(6, 24000, midnight + 10 * length, samples);
    require(live.gaps() == 2 && out.size() == 3 && live.pending() < length / 2,
            "changed sample rate did not flush old samples");
}

static std::vector<int16_t> resample(size_t chunk) {
    // A 1 kHz tone at 20.25 kHz (Kiwi 3-channel configuration).
    std::vector<int16_t> audio(20250 * 15);
    for (size_t i = 0; i < audio.size(); ++i)
        audio[i] = static_cast<int16_t>(12000 * std::sin(2 * 3.141592653589793 * 1000 * i / 20250));
    std::vector<int16_t> result;
    Slots s(Mode::FT8, [&](Slot&& slot) { result = std::move(slot.samples); });
    uint32_t seq = 0;
    std::span<const int16_t> rest(audio);
    while (!rest.empty()) {
        auto block = rest.first(std::min(chunk, rest.size()));
        rest = rest.subspan(block.size());
        s.push(seq++, 20250, 0, block, rest.empty());
    }
    require(result.size() == 180000, "resampling failed to complete the FT8 period");
    for (size_t i = 120; i < result.size() - 120; i += 12)
        require(std::abs(result[i]) < 10 && std::abs(result[i + 3] - 12000) < 20,
                "tone shifted in frequency or time");
    return result;
}

int main() {
    // WSPR must skip the first partial period even when the capture begins
    // only one sample past an even UTC minute.
    int windows = 0;
    Slots wspr(Mode::WSPR, [&](Slot&& slot) {
        require(slot.start == 1440000 && slot.samples.size() == 1440000, "WSPR epoch or size");
        ++windows;
    });
    std::vector<int16_t> period(1440000);
    wspr.push(0, 12000, 1, period);
    require(windows == 0 && wspr.pending() == 1, "partial WSPR period counted");
    wspr.push(1, 12000, 1440001, std::span(period).first(1439999));
    require(windows == 1 && !wspr.pending(), "aligned WSPR period lost");
    boundaries();
    require(resample(512) == resample(4093), "audio depends on transport block size");
    std::cout << "UTC, jitter, gaps, rate changes, reset and resampling passed\n";
}
