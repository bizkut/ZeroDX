#include "rtl_usb.hpp"

#include <libusb.h>
#include <rtl-sdr.h>

#include <array>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#ifdef rtlsdr_STATIC
// Internal to the bundled librtlsdr, which reports no PLL lock for the FC0013.
extern "C" {
void rtlsdr_set_i2c_repeater(rtlsdr_dev_t* dev, int on);
int rtlsdr_i2c_write_fn(void* dev, uint8_t addr, uint8_t* buf, int len);
int rtlsdr_i2c_read_fn(void* dev, uint8_t addr, uint8_t* buf, int len);
}
#endif

namespace zdx {
namespace {

std::string usb_error(int result) {
    switch (result) {
    case LIBUSB_ERROR_ACCESS: return "permission denied; check USB device permissions";
    case LIBUSB_ERROR_BUSY: return "device busy (another application or kernel driver)";
    case LIBUSB_ERROR_NO_DEVICE: return "dongle disconnected";
    default: return "USB error " + std::to_string(result);
    }
}

struct Selection {
    uint32_t index;
    std::string_view serial;
};

Selection select_device(std::string_view device) {
    const bool by_serial = device.starts_with("serial:");
    if (by_serial) device.remove_prefix(7);
    if (device.empty()) throw std::runtime_error("Specify an RTL-SDR USB index or serial");

    const auto count = rtlsdr_get_device_count();
    if (count == 0) throw std::runtime_error("No RTL-SDR USB dongles found");
    if (!by_serial && device.find_first_not_of("0123456789") == std::string_view::npos) {
        uint32_t index;
        const auto parsed = std::from_chars(device.data(), device.data() + device.size(), index);
        if (parsed.ec != std::errc{} || index >= count)
            throw std::runtime_error("No RTL-SDR USB dongle at index " + std::string(device));
        return {index, {}};
    }

    std::optional<uint32_t> match;
    int unreadable = 0;
    // Read USB string descriptors without initializing or claiming any dongle.
    for (uint32_t i = 0; i < count; ++i) {
        std::array<char, 256> serial{};
        const int result = rtlsdr_get_device_usb_strings(i, nullptr, nullptr, serial.data());
        if (result != 0) {
            if (!unreadable || result == LIBUSB_ERROR_ACCESS) unreadable = result;
        } else if (device == serial.data()) {
            if (match) throw std::runtime_error("Ambiguous RTL-SDR USB serial " + std::string(device) +
                                                "; specify a device index");
            match = i;
        }
    }
    if (unreadable)
        throw std::runtime_error("Cannot verify RTL-SDR USB serial: " + usb_error(unreadable) +
                                 "; specify a device index");
    if (!match) throw std::runtime_error("No RTL-SDR USB dongle with serial " + std::string(device));
    return {*match, device};
}

void check(int result, const char* operation) {
    if (result != 0)
        throw std::runtime_error(std::string("RTL-SDR USB: ") + operation +
                                 " failed (" + std::to_string(result) + ")");
}

#ifdef rtlsdr_STATIC
// The FC0013's oscillator calibration (register 0x0e, 6 bits) after tuning.
std::optional<int> fc0013_calibration(rtlsdr_dev_t* dev, uint32_t hz) {
    if (rtlsdr_set_center_freq(dev, hz) != 0) return {};
    constexpr uint8_t address = 0xc6;
    uint8_t value = 0x0e;
    rtlsdr_set_i2c_repeater(dev, 1);
    const bool read = rtlsdr_i2c_write_fn(dev, address, &value, 1) >= 0 &&
                      rtlsdr_i2c_read_fn(dev, address, &value, 1) >= 0;
    rtlsdr_set_i2c_repeater(dev, 0);
    return read ? std::optional(value & 0x3f) : std::nullopt;
}

// An FC0013 can freeze: it accepts every frequency but keeps receiving the
// same one, until it loses power (seen on 2026-12-24; a USB reset did not
// help). Its calibration tracks the oscillator, so 96 and 110 MHz must differ:
// 53 and 26 on the dongle measured, and 63 when it cannot lock.
void check_tuner(rtlsdr_dev_t* dev) {
    if (rtlsdr_get_tuner_type(dev) != RTLSDR_TUNER_FC0013) return;
    const auto low = fc0013_calibration(dev, 96'000'000), high = fc0013_calibration(dev, 110'000'000);
    if (!low || !high) return; // a USB fault fails the real tuning with its own error
    const auto railed = [](int code) { return code == 0 || code == 0x3f; };
    if (railed(*low) || railed(*high) || std::abs(*low - *high) < 10)
        throw std::runtime_error("RTL-SDR tuner stuck: replug the dongle");
}
#endif

struct Capture {
    rtlsdr_dev_t* device;
    double rate;
    RtlBytes bytes;
    bool stopped = false;
    std::exception_ptr failure{};

    static void receive(unsigned char* data, uint32_t size, void* context) noexcept {
        auto& capture = *static_cast<Capture*>(context);
        if (capture.stopped) return;
        try {
            if (capture.bytes.push({data, size}, capture.rate)) return;
        } catch (...) {
            capture.failure = std::current_exception();
        }
        capture.stopped = true;
        rtlsdr_cancel_async(capture.device);
    }
};

} // namespace

std::vector<std::string> rtl_devices() {
    const auto count = rtlsdr_get_device_count();
    std::vector<std::string> devices;
    devices.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        std::array<char, 256> serial{};
        const int result = rtlsdr_get_device_usb_strings(i, nullptr, nullptr, serial.data());
        auto description = std::to_string(i) + ": " + rtlsdr_get_device_name(i);
        if (result != 0) description += " (serial unavailable: " + usb_error(result) + ")";
        else if (serial.front()) description += " (serial:" + std::string(serial.data()) + ")";
        devices.push_back(std::move(description));
    }
    return devices;
}

namespace {
using Dongle = std::unique_ptr<rtlsdr_dev_t, decltype(&rtlsdr_close)>;

// The dongle kept open between captures, and the device string that opened it.
std::mutex idle_mutex;
Dongle idle{nullptr, &rtlsdr_close};
std::string idle_device;
thread_local int keep_open = 0;

Dongle open_dongle(const std::string& device) {
    {
        std::lock_guard lock(idle_mutex);
        if (idle && idle_device == device) return std::move(idle);
        idle.reset();
    }
    const auto selected = select_device(device);
    rtlsdr_dev_t* raw = nullptr;
    const int opened = rtlsdr_open(&raw, selected.index);
    if (opened != 0) {
        const auto reason = opened == -1 ? "dongle missing or USB I/O failed" : usb_error(opened);
        throw std::runtime_error("Cannot open RTL-SDR USB index " + std::to_string(selected.index) +
                                 ": " + reason);
    }
    Dongle handle(raw, &rtlsdr_close);
    if (!selected.serial.empty()) {
        std::array<char, 256> serial{};
        if (rtlsdr_get_usb_strings(raw, nullptr, nullptr, serial.data()) != 0 ||
            selected.serial != serial.data())
            throw std::runtime_error("RTL-SDR USB dongle changed during selection");
    }
    return handle;
}

// Returns the sample rate granted.
uint32_t configure(rtlsdr_dev_t* raw, const RtlConfig& config) {
    if (rtlsdr_get_freq_correction(raw) != config.ppm)
        check(rtlsdr_set_freq_correction(raw, config.ppm), "set frequency correction");
    check(rtlsdr_set_sample_rate(raw, config.rate), "set sample rate");
    const auto actual_rate = rtlsdr_get_sample_rate(raw);
    // The RTL2832 divider quantizes non-integral crystal/rate ratios.
    if (actual_rate == 0 || std::abs(double(actual_rate) - config.rate) > 1)
        throw std::runtime_error("RTL-SDR USB sample rate readback: requested " +
                                 std::to_string(config.rate) + " Hz, got " +
                                 std::to_string(actual_rate) + " Hz");
    if (rtlsdr_get_direct_sampling(raw) != config.direct)
        check(rtlsdr_set_direct_sampling(raw, config.direct), "set direct sampling");
    if (!config.direct) {
        auto gain = config.gain_tenths;
        if (!gain && rtlsdr_get_tuner_type(raw) == RTLSDR_TUNER_FC0013) gain = config.fc0013_gain_tenths;
        check(rtlsdr_set_tuner_gain_mode(raw, gain.has_value()), "set gain mode");
        if (gain) check(rtlsdr_set_tuner_gain(raw, *gain), "set gain");
    }
    return actual_rate;
}

void capture(rtlsdr_dev_t* raw, uint32_t center_hz, uint32_t rate, IqSink sink) {
#ifdef rtlsdr_STATIC
    if (!rtlsdr_get_direct_sampling(raw)) check_tuner(raw); // it can freeze between captures
#endif
    check(rtlsdr_set_center_freq(raw, center_hz), "tune");
    check(rtlsdr_reset_buffer(raw), "reset sample buffers");

    Capture capture{raw, double(rate), RtlBytes(std::move(sink))};
    const int result = rtlsdr_read_async(raw, Capture::receive, &capture, 8, 16384);
    // librtlsdr can return a libusb cancellation status even after a normal stop.
    if (capture.failure) std::rethrow_exception(capture.failure);
    if (!capture.stopped) {
        const auto reason = result == 0 || result == -1 ? "dongle disconnected or transfer failed"
                                                        : usb_error(result);
        throw std::runtime_error("RTL-SDR USB capture ended unexpectedly: " + reason);
    }
}

} // namespace

RtlKeepOpen::RtlKeepOpen() { ++keep_open; }
RtlKeepOpen::~RtlKeepOpen() { if (!--keep_open) close(); }
void RtlKeepOpen::close() {
    std::lock_guard lock(idle_mutex);
    idle.reset();
}

void receive_usb(const std::string& device, const RtlConfig& config, IqSink sink) {
    if (config.direct < 0 || config.direct > 2)
        throw std::runtime_error("RTL-SDR USB direct sampling must be 0, 1 or 2");
    // A failure closes the dongle.
    auto dongle = open_dongle(device);
    const auto rate = configure(dongle.get(), config);
    capture(dongle.get(), config.center_hz, rate, std::move(sink));
    if (!keep_open) return;
    std::lock_guard lock(idle_mutex);
    idle = std::move(dongle);
    idle_device = device;
}

} // namespace zdx
