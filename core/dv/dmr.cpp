#include "dmr.hpp"
#include "ambe.hpp"
#include <fec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace zdx {
namespace {
// ETSI TS 102 361-1: 4800 symbols/s, two alternating 30 ms slots. In a
// voice superframe A contains sync; B..E carry the four embedded LC fragments.
constexpr int sps = 10;
constexpr int slot = 144 * sps;
constexpr int period = 2 * slot;
constexpr int superframe = 6 * period;
constexpr int needed = 5 * period + slot;
constexpr int sync_pos = (12 + 54) * sps;
using Burst = std::array<uint8_t, 288>;

constexpr auto pattern(uint64_t word) {
    std::array<float, 24> symbols{};
    for (int i = 0; i < 24; ++i) symbols[i] = ((word >> (47 - i * 2)) & 1) ? -3 : 3;
    return symbols;
}
constexpr auto bs = pattern(0x755FD7DF75F7ULL);
constexpr auto ms = pattern(0x7F7D5DD57DFDULL);

struct Match {
    float quality = 0, dc = 0, gain = 0;
    bool mobile = false;
};

Match match(const float* x) {
    float sum = 0, power = 0, base_dot = 0, mobile_dot = 0;
    for (int i = 0; i < 24; ++i) {
        float v = x[i * sps];
        sum += v;
        power += v * v;
        base_dot += v * bs[i];
        mobile_dot += v * ms[i];
    }
    const float variance = power - sum * sum / 24;
    if (variance <= 0) return {};
    Match best;
    auto fit = [&](float dot, const auto& symbols, bool mobile) {
        const float mean = std::accumulate(symbols.begin(), symbols.end(), 0.0f) / 24;
        const float cov = dot - sum * mean;
        const float gain = cov / (216 - 24 * mean * mean);
        const float quality = cov * gain / variance;
        if (quality > best.quality) best = {quality, sum / 24 - gain * mean, gain, mobile};
    };
    fit(base_dot, bs, false);
    fit(mobile_dot, ms, true);
    return best;
}

// Estimate the eye center again on each burst, allowing for clock drift.
Burst slice(const float* x, const Match& sync) {
    int center = 0;
    float lowest = 1e9f;
    for (int shift = -3; shift <= 3; ++shift) {
        float error = 0;
        for (int i = 12; i < 144; ++i) {
            float y = std::abs((x[i * sps + shift] - sync.dc) / sync.gain);
            float e = y - (y > 2 ? 3 : 1);
            error += e * e;
        }
        if (error < lowest) { center = shift; lowest = error; }
    }
    Burst bits{};
    for (int i = 0; i < 144; ++i) {
        float y = (x[i * sps + center] - sync.dc) / sync.gain;
        bits[2 * i] = y < 0;
        bits[2 * i + 1] = std::abs(y) > 2;
    }
    return bits;
}

uint32_t integer(const uint8_t* bits, int n) {
    uint32_t value = 0;
    for (int i = 0; i < n; ++i) value = (value << 1) | bits[i];
    return value;
}

struct Channel {
    AmbeVoice voice;
    std::optional<DmrCall> call;
    uint64_t last = 0;
};
} // namespace

struct DmrReceiver::State {
    // Allow MS captures that start at the first voice symbol without CACH.
    explicit State(Sink output) : sink(std::move(output)), samples(12 * sps + 3) {}
    Sink sink;
    std::vector<float> samples;
    uint64_t origin = 0;
    std::array<int16_t, 5> window{};
    int head = 0, sum = 0;
    DSDcc::Hamming_7_4 tact;
    DSDcc::QR_16_7_6 qr;
    DSDcc::Hamming_16_11_4 hamming;
    std::array<Channel, 3> channels;

    // Do not render any of A..F until the embedded privacy bits, corrected
    // link control and checksum all agree this is a clear voice transmission.
    std::optional<DmrCall> identify(const std::array<Burst, 6>& bursts, bool mobile) {
        int timeslot = 0;
        if (!mobile) {
            int votes = 0;
            for (const auto& b : bursts) {
                uint8_t bits[] = {b[0], b[4], b[8], b[12], b[14], b[18], b[22]};
                if (tact.decode(bits)) votes += bits[1] ? 1 : -1;
            }
            if (std::abs(votes) < 4) return {};
            timeslot = votes > 0 ? 2 : 1;
        }
        uint8_t matrix[128]{};
        int color = -1;
        constexpr int sequence[] = {1, 3, 3, 2};
        for (int i = 0; i < 5; ++i) {
            const auto* center = bursts[i + 1].data() + 132;
            uint8_t emb[16];
            std::copy_n(center, 8, emb);
            std::copy_n(center + 40, 8, emb + 8);
            if (!qr.decode(emb) || emb[4]) return {};
            int cc = integer(emb, 4);
            if (color >= 0 && color != cc) return {};
            color = cc;
            if (i == 4) break; // F can contain reverse-channel signaling.
            if (integer(emb + 5, 2) != sequence[i]) return {};
            for (int j = 0; j < 32; ++j)
                matrix[(j % 8) * 16 + 4 * i + j / 8] = center[8 + j];
        }
        uint8_t lc[72];
        int used = 0, checksum = 0;
        for (int row = 0; row < 7; ++row) {
            auto* data = matrix + 16 * row;
            if (!hamming.decode(data, nullptr, 1)) return {};
            int count = row < 2 ? 11 : 10;
            std::copy_n(data, count, lc + used);
            used += count;
            if (row >= 2) checksum = (checksum << 1) | data[10];
        }
        for (int col = 0; col < 16; ++col) {
            uint8_t parity = 0;
            for (int row = 0; row < 8; ++row) parity ^= matrix[16 * row + col];
            if (parity) return {};
        }
        int check = 0;
        for (int i = 0; i < 72; i += 8) check += integer(lc + i, 8);
        const auto opcode = integer(lc + 2, 6);
        if (check % 31 != checksum || lc[0] || lc[17] || (opcode != 0 && opcode != 3)) return {};
        return DmrCall{timeslot, color, integer(lc + 48, 24), integer(lc + 24, 24), opcode == 0};
    }

    bool recover(size_t pos, const Match& sync) {
        std::array<Burst, 6> bursts;
        for (int i = 0; i < 6; ++i) bursts[i] = slice(samples.data() + pos + i * period, sync);
        auto call = identify(bursts, sync.mobile);
        if (!call) return false;
        auto& ch = channels[call->slot];
        auto time = origin + pos + sync_pos - (12 * sps + 3) - 2; // center of FIR delay
        if (ch.call != call || time - ch.last > superframe + sps) ch.voice.reset();
        ch.call = call;
        ch.last = time;
        std::array<int16_t, 18 * 160> pcm;
        int offset = 0;
        for (const auto& b : bursts) {
            // 108 voice bits either side of the 48-bit sync/embedded signaling.
            uint8_t voice[216];
            std::copy_n(b.data() + 24, 108, voice);
            std::copy_n(b.data() + 180, 108, voice + 108);
            for (int j = 0; j < 3; ++j) {
                ch.voice.dmr(std::span<const uint8_t, 72>(voice + j * 72, 72),
                             std::span<int16_t, 160>(pcm.data() + offset, 160));
                offset += 160;
            }
        }
        sink(*call, time, pcm);
        return true;
    }

    void feed(std::span<const int16_t> input) {
        for (int16_t x : input) {
            sum += x - window[head];
            window[head] = x;
            head = (head + 1) % window.size();
            samples.push_back(sum / 5.0f);
        }
        size_t pos = 3; // retain three samples of timing margin
        while (pos + needed <= samples.size()) {
            auto sync = match(samples.data() + pos + sync_pos);
            if (sync.quality < 0.78f) { ++pos; continue; }
            size_t peak = pos;
            for (int k = 1; k <= 5; ++k) {
                auto candidate = match(samples.data() + pos + k + sync_pos);
                if (candidate.quality > sync.quality) { peak = pos + k; sync = candidate; }
            }
            // Still look for the other timeslot. Inverted data-sync patterns
            // also correlate; only a complete clear LC makes them eligible.
            pos = peak + (recover(peak, sync) ? slot - sps : 1);
        }
        samples.erase(samples.begin(), samples.begin() + (pos - 3));
        origin += pos - 3;
    }
};

DmrReceiver::DmrReceiver(Sink sink) : state_(std::make_unique<State>(std::move(sink))) {}
DmrReceiver::~DmrReceiver() = default;
void DmrReceiver::push(std::span<const int16_t> samples) {
    while (!samples.empty()) {
        auto chunk = samples.first(std::min<size_t>(samples.size(), 4096));
        state_->feed(chunk);
        samples = samples.subspan(chunk.size());
    }
}

} // namespace zdx
