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

// Test-only librtlsdr boundary. Drive the production callback from a file;
// the transport must cancel the async reader before releasing its device.
struct rtlsdr_dev {
    bool open = false, streaming = false, cancelled = false;
    uint32_t rate = 0, center = 0;
    int direct = 0, ppm = 0, gain = 0;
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
int rtlsdr_set_tuner_gain_mode(rtlsdr_dev_t*, int manual) { return manual ? 0 : -1; }
int rtlsdr_set_tuner_gain(rtlsdr_dev_t* dev, int n) { dev->gain = n; return 0; }
int rtlsdr_set_center_freq(rtlsdr_dev_t* dev, uint32_t n) { dev->center = n; return 0; }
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
