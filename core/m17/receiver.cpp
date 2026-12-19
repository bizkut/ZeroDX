#include "receiver.hpp"
#include <codec2.h>
#include <m17.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

namespace zdx {
namespace {
constexpr int sps = 10; // 48 kHz / 4800 symbols/s
constexpr int frame_samples = SYM_PER_FRA * sps;
constexpr int taps = 8 * sps + 1;
constexpr int half_symbol = sps / 2;

struct Sync {
    float dc, gain, quality;
};

// Fit both discriminator bias and deviation against the eight sync symbols.
// Stream sync is the negative of LSF sync; CRC distinguishes inverted captures.
Sync correlate(const float* x) {
    float sum = 0, power = 0, dot = 0;
    for (int i = 0; i < SYM_PER_SWD; ++i) {
        const float y = x[i * sps];
        sum += y;
        power += y * y;
        dot += y * lsf_sync_symbols[i];
    }
    // LSF sync has mean 0.75 and centered sum of squares 67.5.
    const float cov = dot - 0.75f * sum;
    const float gain = cov / 67.5f;
    const float variance = power - sum * sum / SYM_PER_SWD;
    return {sum / SYM_PER_SWD - 0.75f * gain, gain,
            variance > 0 ? cov * gain / variance : 0};
}

bool valid(const lsf_t& link) {
    return LSF_CRC(&link) == ((link.crc[0] << 8) | link.crc[1]);
}
} // namespace

struct M17Receiver::State {
    explicit State(Sink callback) : sink(std::move(callback)) {}
    Sink sink;
    std::array<float, taps - 1 + 4096> raw{};
    std::vector<float> filtered;
    uint64_t origin = 0, last_sync = 0;
    viterbi_ctx_t trellis{};
    std::unique_ptr<CODEC2, decltype(&codec2_destroy)> codec{nullptr, codec2_destroy};
    M17Call call{};
    lsf_t link{};
    unsigned chunks = 0;
    int polarity = 0;
    bool signed_stream = false;

    void reset_link() {
        codec.reset();
        chunks = 0;
        polarity = 0;
    }

    void start(const lsf_t& header, int sign) {
        reset_link();
        polarity = sign;
        link = header;
        const unsigned type = (header.type[0] << 8) | header.type[1];
        // No packet, data-only, reserved or encrypted payload is speech.
        if (!(type & M17_TYPE_STREAM) || !(type & M17_TYPE_VOICE) || (type & 0x18)) return;
        const bool mixed = type & M17_TYPE_DATA;
        signed_stream = type & M17_TYPE_SIGNED;
        char src[12]{}, dst[12]{};
        decode_callsign_bytes(src, header.src);
        decode_callsign_bytes(dst, header.dst);
        call = {src, dst, int((type >> 7) & 15), mixed ? 1600 : 3200};
        codec.reset(codec2_create(mixed ? CODEC2_MODE_1600 : CODEC2_MODE_3200));
        if (!codec) throw std::runtime_error("cannot initialize Codec2");
    }

    bool frame(const float* x, Sync sync, uint64_t pos) {
        if (pos - last_sync > 6 * frame_samples + half_symbol) reset_link();
        const int sign = sync.gain > 0 ? 1 : -1;
        std::array<float, SYM_PER_PLD> symbols;
        for (int i = 0; i < SYM_PER_PLD; ++i)
            symbols[i] = (x[(i + SYM_PER_SWD) * sps] - sync.dc) / sync.gain;
        if (!polarity || sign == polarity) {
            lsf_t header{};
            decode_LSF_ctx(&trellis, &header, symbols.data());
            if (valid(header)) {
                start(header, sign);
                last_sync = pos;
                return true;
            }
            if (polarity) return false;
        }

        for (auto& y : symbols) y = -y;
        uint8_t voice[16], chunk[5], index;
        uint16_t fn;
        const auto metric = decode_str_frame_ctx(&trellis, voice, chunk, &fn, &index, symbols.data());
        if (index >= 6) return false;
        // Without an initial LSF, acquire the link from six LICH fragments.
        // Never forward audio until the reconstructed header passes its CRC.
        static_assert(sizeof(lsf_t) == 30);
        auto* part = reinterpret_cast<unsigned char*>(&link) + 5 * index;
        if (polarity && std::memcmp(part, chunk, 5) != 0) reset_link();
        if (!polarity) {
            std::memcpy(part, chunk, 5);
            chunks |= 1u << index;
            if (chunks == 0x3f && valid(link)) start(link, -sign);
        }
        last_sync = pos;
        const auto number = static_cast<uint16_t>(fn & 0x7fff);
        // Signed streams end with authentication/signature frames, not audio.
        if (codec && !(signed_stream && number >= 0x7ffb) && metric < 24u * 65535u) {
            std::array<int16_t, 320> pcm;
            codec2_decode(codec.get(), pcm.data(), voice);
            if (call.bitrate == 3200)
                codec2_decode(codec.get(), pcm.data() + 160, voice + 8);
            sink(call, number, pcm);
        }
        if (fn & 0x8000) reset_link();
        return true;
    }

    void feed(std::span<const int16_t> block) {
        std::copy(block.begin(), block.end(), raw.begin() + taps - 1);
        for (size_t i = 0; i < block.size(); ++i)
            filtered.push_back(std::inner_product(raw.data() + i, raw.data() + i + taps,
                                                  rrc_taps_10, 0.0f));
        std::memmove(raw.data(), raw.data() + block.size(), (taps - 1) * sizeof(float));

        size_t pos = 0;
        while (pos + frame_samples <= filtered.size()) {
            auto best = correlate(filtered.data() + pos);
            if (best.quality < 0.94f) { ++pos; continue; }
            size_t peak = pos;
            for (int k = 1; k <= half_symbol; ++k) {
                auto next = correlate(filtered.data() + pos + k);
                if (next.quality > best.quality) { best = next; peak = pos + k; }
            }
            if (frame(filtered.data() + peak, best, origin + peak))
                pos = peak + frame_samples - half_symbol;
            else
                pos = peak + 1;
        }
        filtered.erase(filtered.begin(), filtered.begin() + pos);
        origin += pos;
    }
};

M17Receiver::M17Receiver(Sink sink) : state_(std::make_unique<State>(std::move(sink))) {}
M17Receiver::~M17Receiver() = default;

void M17Receiver::push(std::span<const int16_t> samples) {
    while (!samples.empty()) {
        auto chunk = samples.first(std::min<size_t>(samples.size(), 4096));
        state_->feed(chunk);
        samples = samples.subspan(chunk.size());
    }
}

} // namespace zdx
