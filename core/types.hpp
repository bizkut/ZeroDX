#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace zdx {

// Appended values keep stored mode numbers stable. JS8 is JS8Call Normal.
// RTTY..ACARS run the Radio Lab decoders on live audio (data modes).
enum class Mode { FT8, FT4, JS8, CW, WSPR, JS8Slow, JS8Fast, JS8Turbo,
                  RTTY, PSK31, PSK63, PSK125, NAVTEX, SitorB, DSC, NCDXF, SSTV, Fax, APRS, ACARS, HFDL };

inline constexpr const char* label(Mode mode) {
    constexpr const char* names[]{"FT8", "FT4", "JS8", "CW", "WSPR", "JS8 Slow", "JS8 Fast", "JS8 Turbo",
                                  "RTTY", "PSK31", "PSK63", "PSK125", "NAVTEX", "SITOR-B", "DSC", "NCDXF",
                                  "SSTV", "WeatherFax", "APRS", "ACARS", "HFDL"};
    return names[static_cast<int>(mode)];
}
// Operator order for cycling and the mode list: weak signal, text, images,
// VHF data.
inline constexpr Mode mode_order[]{Mode::FT8, Mode::FT4, Mode::JS8, Mode::JS8Slow, Mode::JS8Fast,
                                   Mode::JS8Turbo, Mode::CW, Mode::WSPR,
                                   Mode::RTTY, Mode::PSK31, Mode::PSK63, Mode::PSK125, Mode::NAVTEX,
                                   Mode::SitorB, Mode::DSC, Mode::NCDXF,
                                   Mode::SSTV, Mode::Fax, Mode::APRS, Mode::ACARS, Mode::HFDL};
constexpr bool is_js8(Mode mode) {
    return mode == Mode::JS8 || mode == Mode::JS8Slow || mode == Mode::JS8Fast || mode == Mode::JS8Turbo;
}
// FT8, FT4, JS8, CW and WSPR: amateur weak-signal modes with station logs,
// DX Hunter and band evidence. Everything else is a data mode.
constexpr bool weak_signal(Mode mode) { return static_cast<int>(mode) <= static_cast<int>(Mode::JS8Turbo); }
constexpr bool images(Mode mode) { return mode == Mode::SSTV || mode == Mode::Fax; }
constexpr bool vhf_data(Mode mode) { return mode == Mode::APRS || mode == Mode::ACARS; }
// Decoders that print characters as they arrive; the Decode page joins them.
constexpr bool text_stream(Mode mode) {
    return mode == Mode::CW || mode == Mode::RTTY || mode == Mode::PSK31 || mode == Mode::PSK63 || mode == Mode::PSK125;
}
// Command-line name: the label in lower case without spaces or dashes
// (ft8, js8slow, sitorb, weatherfax).
inline std::string mode_key(Mode mode) {
    std::string key;
    for (const char* c = label(mode); *c; ++c)
        if (*c != ' ' && *c != '-') key += char(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
    return key;
}
// Narrow places (Home tab, decode header): JS8 speeds as JS8 S/F/T, FAX, SITOR.
inline std::string short_label(Mode mode) {
    if (mode == Mode::Fax) return "FAX";
    if (mode == Mode::SitorB) return "SITOR";
    std::string name = label(mode);
    if (name.starts_with("JS8 ")) name.resize(5);
    return name;
}
// Group heading in the mode list.
constexpr const char* group(Mode mode) {
    return weak_signal(mode) ? "Weak signal" : images(mode) ? "Images" :
           vhf_data(mode) || mode == Mode::HFDL ? "Data links" : "Text";
}
// Home tab: FT8, FT4, JS8 (any speed), CW, WSPR, then one tab for data modes.
constexpr int family(Mode mode) {
    if (!weak_signal(mode)) return 5;
    return is_js8(mode) ? 2 : mode == Mode::CW ? 3 : mode == Mode::WSPR ? 4 : static_cast<int>(mode);
}
// Continuous modes: seconds AUTO waits on a receiver for a confirmed decode.
// Safety and fax services transmit on schedules, beacons every 3 minutes.
constexpr int dwell_seconds(Mode mode) {
    switch (mode) {
    case Mode::CW: return 45;
    case Mode::RTTY: case Mode::PSK31: case Mode::PSK63: case Mode::PSK125: return 60;
    case Mode::APRS: case Mode::ACARS: case Mode::HFDL: return 120;
    case Mode::NCDXF: return 180;
    case Mode::SSTV: return 300;
    case Mode::NAVTEX: case Mode::SitorB: case Mode::DSC: case Mode::Fax: return 600;
    default: return 0;
    }
}

// A labeled line of the message page.
struct MessageField {
    std::string label, value;
};
struct Message {
    std::string text;
    float hz; // Audio frequency above the USB dial, not absolute RF.
    float dt; // Seconds relative to the slot, as reported by the decoder.
    std::vector<MessageField> fields{}; // ACARS: contents by name; empty otherwise
};
using Messages = std::vector<Message>;

constexpr int sample_rate = 12000;
constexpr int slot_samples(Mode mode) {
    switch (mode) {
    case Mode::FT4: return sample_rate * 15 / 2;
    case Mode::FT8:
    case Mode::JS8: return sample_rate * 15;
    case Mode::JS8Slow: return sample_rate * 30;
    case Mode::JS8Fast: return sample_rate * 10;
    case Mode::JS8Turbo: return sample_rate * 6;
    case Mode::WSPR: return sample_rate * 120;
    default: return 0; // CW and data modes are continuous, not UTC-slotted
    }
}

} // namespace zdx
