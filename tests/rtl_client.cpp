#include "core/ftx/ftx.hpp"
#include "core/rtl_tcp.hpp"
#include "core/rtl_usb.hpp"
#include "core/slots.hpp"
#include <rtl-sdr.h>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <tuple>

// Test-only librtlsdr boundary. Drive the production callback from a file;
// the transport must cancel the async reader before releasing its device.
struct rtlsdr_dev {
    bool open = false, streaming = false, cancelled = false;
    uint32_t rate = 0, center = 0;
    int direct = 0, ppm = 0, gain = 0;
    // FC0013 oscillator calibration: tracks the frequency unless frozen.
    enum rtlsdr_tuner tuner = RTLSDR_TUNER_FC0013;
    int frozen = -1, register_reads = 0, opens = 0;
    bool manual = false;
} radio;
static std::ifstream recording;
extern "C" {
uint32_t rtlsdr_get_device_count() { return 1; }
const char* rtlsdr_get_device_name(uint32_t) { return "fixture"; }
int rtlsdr_get_device_usb_strings(uint32_t, char*, char*, char* serial) { std::strcpy(serial, "123"); return 0; }
int rtlsdr_get_usb_strings(rtlsdr_dev_t*, char*, char*, char* serial) { return rtlsdr_get_device_usb_strings(0, nullptr, nullptr, serial); }
int rtlsdr_open(rtlsdr_dev_t** out, uint32_t i) {
    if (i || radio.open) return -6;
    radio.open = true;
    ++radio.opens;
    *out = &radio;
    return 0;
}
int rtlsdr_close(rtlsdr_dev_t* dev) { if (dev->streaming) std::abort(); dev->open = false; return 0; }
int rtlsdr_set_sample_rate(rtlsdr_dev_t* dev, uint32_t n) { dev->rate = n; return 0; }
uint32_t rtlsdr_get_sample_rate(rtlsdr_dev_t* dev) { return dev->rate; }
int rtlsdr_set_freq_correction(rtlsdr_dev_t* dev, int n) { dev->ppm = n; return 0; }
int rtlsdr_get_freq_correction(rtlsdr_dev_t* dev) { return dev->ppm; }
int rtlsdr_set_direct_sampling(rtlsdr_dev_t* dev, int n) { dev->direct = n; return 0; }
int rtlsdr_get_direct_sampling(rtlsdr_dev_t* dev) { return dev->direct; }
int rtlsdr_set_tuner_gain_mode(rtlsdr_dev_t* dev, int manual) { dev->manual = manual; return 0; }
int rtlsdr_set_tuner_gain(rtlsdr_dev_t* dev, int n) { dev->gain = n; return 0; }
int rtlsdr_set_center_freq(rtlsdr_dev_t* dev, uint32_t n) { dev->center = n; return 0; }
enum rtlsdr_tuner rtlsdr_get_tuner_type(rtlsdr_dev_t* dev) { return dev->tuner; }
void rtlsdr_set_i2c_repeater(rtlsdr_dev_t*, int) {}
int rtlsdr_i2c_write_fn(void*, uint8_t, uint8_t* buf, int len) { return *buf == 0x0e ? len : -1; }
int rtlsdr_i2c_read_fn(void* dev, uint8_t, uint8_t* buf, int len) {
    auto& r = *static_cast<rtlsdr_dev_t*>(dev);
    ++r.register_reads;
    *buf = uint8_t(0x40 | (r.frozen >= 0 ? r.frozen : r.center < 100'000'000 ? 53 : 25));
    return len;
}
int rtlsdr_reset_buffer(rtlsdr_dev_t* dev) { dev->cancelled = false; return 0; }
int rtlsdr_cancel_async(rtlsdr_dev_t* dev) { dev->cancelled = true; return 0; }
int rtlsdr_read_async(rtlsdr_dev_t* dev, rtlsdr_read_async_cb_t cb, void* ctx, uint32_t, uint32_t) {
    dev->streaming = true;
    std::array<unsigned char, 8191> data;
    while (!dev->cancelled && recording.read(reinterpret_cast<char*>(data.data()), data.size()))
        cb(data.data(), data.size(), ctx);
    dev->streaming = false;
    return dev->cancelled ? 0 : -4;
}
}

int main(int argc, char** argv) {
    using namespace zdx;
    if (argc != 3) return 2;
    try {
        const RtlConfig config{139080000, 240000, -3, 0, 197}; // 125 MHz upconverter
        bool complete = false;
        Slots slots(Mode::FT4, [&](Slot&& slot) {
            if (slot.start != 0) throw std::runtime_error("incorrect first slot");
            for (auto& msg : decode_ftx(Mode::FT4, slot.samples))
                std::cout << msg.text << " " << (config.center_hz - 125000000 + int(msg.hz)) << '\n';
            complete = true;
        });
        UsbDemod demod([&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
            slots.push(seq, sample_rate, tick, pcm);
            return !complete;
        });
        auto sink = [&](uint32_t seq, double rate, std::span<const IQ> block) {
            return demod.push(seq, rate, 0, block);
        };
        if (std::string_view(argv[1]) == "usb") {
            recording.open(argv[2], std::ios::binary);
            receive_usb("serial:123", config, sink);
            if (radio.open || !radio.cancelled || radio.center != config.center_hz ||
                radio.gain != 197 || radio.ppm != -3) throw std::runtime_error("USB configuration or cancellation failed");
        } else if (std::string_view(argv[1]) == "retune") {
            // Captures on one opening, each at its own frequency and rate.
            const auto three = [&](uint32_t hz, uint32_t rate) {
                RtlConfig c = config;
                c.center_hz = hz;
                c.rate = rate;
                recording = std::ifstream(argv[2], std::ios::binary);
                int blocks = 0;
                receive_usb("0", c, [&](uint32_t seq, double r, std::span<const IQ>) {
                    if (seq != uint32_t(blocks) || r != rate) throw std::runtime_error("sequence or rate did not restart");
                    return ++blocks < 3;
                });
                if (radio.center != hz || radio.rate != rate || blocks != 3) throw std::runtime_error("retune failed");
            };
            {
                RtlKeepOpen outer;
                three(100000000, 1024000);
                { RtlKeepOpen inner; three(101000000, 960000); }
                if (radio.opens != 1 || !radio.open) throw std::runtime_error("reopened between captures");
                RtlKeepOpen::close();
                if (radio.open) throw std::runtime_error("idle dongle not released");
                three(102000000, 960000);
#ifdef rtlsdr_STATIC
                radio.frozen = 32; // the open dongle freezes
                std::string error;
                try { three(103000000, 960000); } catch (const std::exception& e) { error = e.what(); }
                if (error != "RTL-SDR tuner stuck: replug the dongle" || radio.open)
                    throw std::runtime_error("missed a freeze between captures");
                radio.frozen = -1;
                three(103000000, 960000); // replugged
#endif
            }
            if (radio.open) throw std::runtime_error("left open");
            three(104000000, 960000);
            if (radio.open) throw std::runtime_error("kept open without being asked");
            // The FC0013 gain replaces automatic gain only, and only there.
            for (auto [tuner, gain, manual, expected] :
                 {std::tuple{RTLSDR_TUNER_FC0013, std::optional<int>{}, true, 58}, {RTLSDR_TUNER_FC0013, 197, true, 197},
                  {RTLSDR_TUNER_R820T, {}, false, 0}}) {
                RtlConfig fm = config;
                fm.gain_tenths = gain;
                fm.fc0013_gain_tenths = 58;
                radio = {};
                radio.tuner = tuner;
                recording = std::ifstream(argv[2], std::ios::binary);
                receive_usb("0", fm, [](uint32_t, double, std::span<const IQ>) { return false; });
                if (radio.manual != manual || radio.gain != expected) throw std::runtime_error("wrong FC0013 gain");
            }
            return 0;
        } else if (std::string_view(argv[1]) == "stuck") {
#ifdef rtlsdr_STATIC
            // A frozen FC0013 is refused before streaming, whatever its value;
            // other tuners are never probed.
            for (int code : {0, 45, 63}) {
                radio.frozen = code;
                std::string error;
                try { receive_usb("0", config, sink); } catch (const std::exception& e) { error = e.what(); }
                if (error != "RTL-SDR tuner stuck: replug the dongle" || radio.open)
                    throw std::runtime_error("frozen at " + std::to_string(code) + ": " + error);
            }
            radio.tuner = RTLSDR_TUNER_R820T;
            radio.register_reads = 0;
            recording.open(argv[2], std::ios::binary);
            receive_usb("0", config, sink);
            if (radio.register_reads) throw std::runtime_error("probed an R820T as an FC0013");
#else
            return 0; // system librtlsdr: no access to tuner registers
#endif
        } else {
            receive_rtl_tcp("127.0.0.1", std::stoi(argv[2]), config, sink);
            if (slots.gaps() != 1) throw std::runtime_error("did not invalidate partial slot after reconnect");
        }
        return complete ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
