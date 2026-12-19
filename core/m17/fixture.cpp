#include <codec2.h>
#include <m17.h>
#include <sndfile.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <memory>
#include <numbers>
#include <string_view>
#include <vector>

// Build a bounded offline baseband capture. Neither hardware nor an RF transmitter is used.
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::string_view kind = argv[1];
    bool mixed = kind == "mixed" || kind == "mixed-alt";
    auto mode = mixed ? CODEC2_MODE_1600 : CODEC2_MODE_3200;
    std::unique_ptr<CODEC2, decltype(&codec2_destroy)> enc(codec2_create(mode), codec2_destroy);
    if (!enc) return 2;
    uint16_t type = M17_TYPE_STREAM | M17_TYPE_VOICE | M17_TYPE_CAN(7);
    if (mixed) type |= M17_TYPE_DATA;
    if (kind == "encrypted") type |= M17_TYPE_ENCR_AES;
    if (kind == "data") type = M17_TYPE_STREAM | M17_TYPE_DATA;
    lsf_t header{};
    if (set_LSF(&header, "N0CALL", "@ALL", type, nullptr)) return 2;
    if (kind == "bad-crc") header.crc[0] ^= 1;

    std::vector<float> symbols;
    auto append = [&](frame_t frame, const uint8_t* data, int i) {
        std::array<float, SYM_PER_FRA> frame_symbols;
        uint16_t fn = i | (i == 11 ? 0x8000 : 0);
        if (gen_frame(frame_symbols.data(), data, frame, &header, i % 6, fn))
            throw std::runtime_error("frame generation failed");
        symbols.insert(symbols.end(), frame_symbols.begin(), frame_symbols.end());
    };
    if (kind != "late") append(FRAME_LSF, nullptr, 0);
    for (int i = 0; i < 12; ++i) {
        std::array<int16_t, 320> pcm;
        for (int j = 0; j < 320; ++j) {
            double phase = 2 * std::numbers::pi * (i * 320 + j) * 170 / 8000;
            pcm[j] = static_cast<int16_t>(8000 * std::sin(phase) + 4000 * std::sin(3 * phase));
        }
        uint8_t bytes[16];
        codec2_encode(enc.get(), bytes, pcm.data());
        if (mixed) std::fill_n(bytes + 8, 8, kind == "mixed" ? 0 : 255);
        else codec2_encode(enc.get(), bytes + 8, pcm.data() + 160);
        append(FRAME_STR, bytes, i);
    }
    // Non-symbol-aligned prefix, DC bias and reversed discriminator polarity.
    std::vector<float> signal(symbols.size() * 10 + 300, 250);
    for (size_t i = 0; i < symbols.size(); ++i)
        for (size_t k = 0; k < 81; ++k)
            signal[117 + i * 10 + k] += (mixed ? -12000 : 12000) * symbols[i] * rrc_taps_10[k];
    std::vector<int16_t> samples(signal.begin(), signal.end());
    SF_INFO info{};
    info.channels = 1;
    info.samplerate = 48000;
    info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
    SNDFILE* out = sf_open(argv[2], SFM_WRITE, &info);
    if (!out) return 2;
    auto n = sf_writef_short(out, samples.data(), samples.size());
    return sf_close(out) || n != static_cast<sf_count_t>(samples.size());
}
