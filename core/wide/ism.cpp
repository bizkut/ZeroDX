#include "wide.hpp"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace zdx::hf {
namespace {
// WH2 (433.92 MHz): https://lucsmall.com/2012/04/29/weather-station-hacking-part-2/
// Legacy WH1080 PWM/OOK (868.35 MHz) and CRC:
// https://www.pittnerovi.cz/jiri/hobby/electronics/meteo/index.html
// WH1080/WH1081 weather data fields and observed 8-one preamble:
// https://www.susa.net/wordpress/2012/08/raspberry-pi-reading-wh1081-weather-sensors-using-an-rfm01-and-rfm12b/
constexpr int Rate = 250000;
constexpr int EnvelopeSamples = 16; // 64 us per envelope block
constexpr int ShortMin = 5, ShortMax = 12; // nominal 500 us = bit 1
constexpr int LongMin = 17, LongMax = 29; // nominal 1500 us = bit 0
constexpr int GapMax = 22; // nominal 1000 us
constexpr int FrameGap = 25;
constexpr int RepeatWindow = 2 * Rate / EnvelopeSamples;

enum class Format { Wh2, Wh1080 };

bool crc_ok(std::span<const uint8_t> codeword) {
    // MSB-first CRC-8, polynomial 0x31 (x^8+x^5+x^4+1), init 0.
    uint8_t crc = 0;
    for (const auto byte : codeword) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = uint8_t((crc << 1) ^ ((crc & 0x80) ? 0x31 : 0));
    }
    return crc == 0;
}

class WeatherOok final : public IQDecoder {
public:
    WeatherOok(Format format, int64_t start_tick, Sink sink)
        : format_(format), payload_size_(format == Format::Wh2 ? 5 : 10),
          gap_min_(format == Format::Wh2 ? 10 : 6), start_tick_(start_tick), sink_(std::move(sink)) {}

    void push(std::span<const uint8_t> cu8) override {
        if (!sink_.report) return;
        for (size_t n = 0; n < cu8.size(); n += 2) {
            const int i = int(cu8[n]) - 128, q = int(cu8[n + 1]) - 128;
            energy_ += i*i + q*q;
            if (++samples_ == EnvelopeSamples) {
                envelope(energy_ / EnvelopeSamples);
                ++block_;
                samples_ = energy_ = 0;
            }
        }
    }

    // A complete report requires a measured end-of-frame gap, never EOF padding.
    void finish() override {}

private:
    void envelope(int power) {
        if (block_ == 0) noise_q8_ = power * 256;
        const int noise = noise_q8_ / 256;
        const int margin = std::max(12, noise * 3 / 2);
        if (!high_) {
            // Once synchronized, use the preceding symbol's contrast too, so
            // brief in-band interference between pulses cannot become an edge.
            const int rise_margin = bits_ >= 0 && leading_ && block_ - fall_ < FrameGap
                ? std::max(margin, (reference_ - noise) / 5) : margin;
            if (power >= noise + rise_margin) {
                if (!edge_) {
                    edge_ = true;
                    peak_ = power;
                    return;
                }
                edge_ = false;
                high_ = true;
                peak_ = std::max(peak_, power);
                rise_ = block_ - 1;
                const int64_t gap = rise_ - fall_;
                if (gap >= FrameGap) {
                    close_frame();
                    packet_start_ = rise_;
                    bits_ = leading_ = 0;
                } else if (gap < gap_min_ || gap > GapMax || bits_ == payload_size_ * 8) {
                    bits_ = -1;
                }
                return;
            }
            edge_ = false;
            // Track the idle floor without adapting to the OOK carrier itself.
            noise_q8_ += (power * 256 - noise_q8_) / 32;
            if (bits_ >= 0 && block_ - fall_ >= FrameGap) close_frame();
            return;
        }

        // Falling threshold uses a fraction of the current pulse's contrast;
        // two consecutive blocks on either side suppress isolated spikes/notches.
        if (power < noise + std::max(margin / 2, (peak_ - noise) / 4)) {
            if (!edge_) {
                edge_ = true;
                return;
            }
            edge_ = high_ = false;
            fall_ = block_ - 1;
            if (bits_ < 0) return;
            const int64_t width = fall_ - rise_;
            const bool one = width >= ShortMin && width <= ShortMax;
            if (!one && (width < LongMin || width > LongMax)) {
                bits_ = -1;
                return;
            }
            reference_ = peak_;
            add_bit(one);
        } else {
            edge_ = false;
            peak_ = std::max(peak_, power);
            if (block_ - rise_ > LongMax) {
                // A carrier lasting longer than any symbol is not a frame. Let
                // the detector reacquire its idle level after an RF level step.
                high_ = false;
                fall_ = block_;
                bits_ = -1;
                noise_q8_ = power * 256;
            }
        }
    }

    void add_bit(bool one) {
        if (!bits_) {
            // WH2 starts 0x4 after eight ones. WH1080 starts 0xA after
            // seven or eight ones, so its leading run includes one data bit.
            const bool weather = format_ == Format::Wh1080;
            if (one) {
                if (++leading_ > (weather ? 9 : 8)) bits_ = -1;
            } else if (leading_ < 8 || leading_ > (weather ? 9 : 8)) {
                bits_ = -1;
            } else {
                bytes_[0] = weather ? 0b10 : 0b0;
                bits_ = weather ? 2 : 1;
            }
            return;
        }
        auto& byte = bytes_[bits_ / 8];
        byte = bits_ % 8 ? uint8_t((byte << 1) | unsigned(one)) : uint8_t(one);
        ++bits_;
    }

    void close_frame() {
        if (bits_ == payload_size_ * 8) report();
        bits_ = -1;
    }

    void report() {
        const bool weather = format_ == Format::Wh1080;
        const auto codeword = std::span(bytes_).first(size_t(payload_size_));
        if ((bytes_[0] >> 4) != (weather ? 0xa : 4) || !crc_ok(codeword)) return;
        const unsigned id = ((bytes_[0] & 0xf) << 4) | (bytes_[1] >> 4);
        const unsigned raw = ((bytes_[1] & 0xf) << 8) | bytes_[2];
        const unsigned humidity = bytes_[3];
        const int temperature = weather ? int(raw & 0x3ff) - 400
                              : (raw & 0x800) ? -int(raw & 0x7ff) : int(raw);
        // WH2 bundled with WH1170 is rated -40.0 to +65.0 C; the WH1080
        // offset code itself is limited to -40.0 to +62.3 C.
        // https://www.foshk.com/weather_station/wh1170.html
        if (humidity > 100 || temperature < -400 || temperature > 650) return;

        // The first byte is implicit in the format and station ID. Compare all
        // remaining data bytes (excluding CRC) without hashing or allocating.
        uint64_t payload = 0;
        for (auto byte : codeword.subspan(1, codeword.size() - 2))
            payload = (payload << 8) | byte;
        auto& previous = recent_[id];
        if (previous.payload == payload && packet_start_ - previous.start < RepeatWindow) return;
        previous = {packet_start_, payload};

        const unsigned magnitude = unsigned(temperature < 0 ? -temperature : temperature);
        char text[144];
        const auto length = std::snprintf(text, sizeof(text), "id=%u temperature=%s%u.%u C humidity=%u%%",
                                          id, temperature < 0 ? "-" : "",
                                          magnitude / 10, magnitude % 10, humidity);
        if (weather) {
            const unsigned wind = bytes_[4] * 34u, gust = bytes_[5] * 34u; // 0.34 m/s/count
            const unsigned rain = (((bytes_[6] & 0xf) << 8) | bytes_[7]) * 3u; // 0.3 mm/count
            const unsigned direction = (bytes_[8] & 0xf) * 225u; // 22.5 degrees/step
            std::snprintf(text + length, sizeof(text) - size_t(length),
                          " wind=%u.%02u m/s gust=%u.%02u m/s direction=%u.%u deg rain_total=%u.%u mm battery=%s",
                          wind / 100, wind % 100, gust / 100, gust % 100,
                          direction / 10, direction % 10, rain / 10, rain % 10,
                          bytes_[8] & 0x10 ? "low" : "ok");
        }
        sink_.report({start_tick_ + packet_start_ * EnvelopeSamples * 12000 / Rate,
                      weather ? "Fine Offset WH1080" : "Fine Offset WH2", text, std::nullopt});
    }

    struct Recent { int64_t start = -RepeatWindow; uint64_t payload = 0; };
    std::array<Recent, 256> recent_{};
    std::array<uint8_t, 10> bytes_{};
    Format format_;
    int payload_size_, gap_min_;
    int64_t start_tick_;
    Sink sink_;
    int64_t block_ = 0, rise_ = 0, fall_ = 0, packet_start_ = 0;
    int samples_ = 0, energy_ = 0, noise_q8_ = 0, peak_ = 0, reference_ = 0;
    int bits_ = -1, leading_ = 0;
    bool high_ = false, edge_ = false;
};
} // namespace

std::unique_ptr<IQDecoder> ism(Config config, int rate, int64_t start_tick, Sink sink) {
    if (rate != Rate) throw std::invalid_argument("ISM replay requires 250000 complex samples/s");
    if (config.dial == 433920000)
        return std::make_unique<WeatherOok>(Format::Wh2, start_tick, std::move(sink));
    if (config.dial >= 868100000 && config.dial <= 868500000)
        return std::make_unique<WeatherOok>(Format::Wh1080, start_tick, std::move(sink));
    throw std::invalid_argument("Unsupported ISM replay RF center");
}
} // namespace zdx::hf
