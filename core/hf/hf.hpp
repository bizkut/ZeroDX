#pragma once
#include "core/types.hpp"
#include <memory>
#include <optional>
#include <string_view>

namespace zdx::hf {
// Report timestamps use the Slots clock (12 kHz). Audio decoders consume
// PCM16 at 12 kHz unless explicitly marked as flat 48 kHz discriminators.
enum class Kind { Rtty, Psk31, Psk63, Psk125, Sstv, Fax, Beacon,
                  Navtex, SitorB, MarineRtty, Dsc, Selcal, Volmet, Hfdl,
                  Am, Nfm, Wfm, Aprs, Ais, Acars, Vdl2, Adsb, Pocsag, Flex,
                  Ism, Rs41, Dmr, Dstar, M17, Ysf, Multi };
struct Config {
    Kind kind = Kind::Rtty;
    int tone = 0; // Hz: upper tone for amateur RTTY, center for maritime FSK, carrier for BPSK/CW.
    bool reverse = false;
    int dial = 0; // original RF USB dial Hz, before any upconverter
    bool timed = false; // true only when the input has a known/estimated UTC reference
    bool short_stop = false; // RTTY 5N1 instead of 5N1.5
    bool us_tty = false; // national USTTY FIGS; international ITA2 otherwise
    int slot = 0; // DMR: 0 for mobile/simplex or auto, 1/2 for repeater slots
    int deemphasis = 50; // WFM microseconds
};
struct Image {
    std::string mode;
    int width = 0, height = 0, rows = 0; // rows contains only fully recovered scanlines
    bool complete = false;
    int64_t start = 0;
    std::vector<uint8_t> rgb; // row major RGB888, at least width*rows*3 bytes
};
struct Fix {
    double lat, lon;
    std::string id; // identifier from the same validated message, not an inferred location
};
struct Report {
    int64_t tick;
    std::string protocol, text;
    std::optional<Fix> position;
    std::vector<MessageField> fields{}; // for the message page, see Message
};
struct Sink {
    // Callbacks are synchronous. The image is borrowed until this call returns.
    std::function<void(int64_t, std::string_view)> text;
    std::function<void(const Image&)> image;
    std::function<void(std::string_view)> status;
    // One ownership transfer per frame, including interrupted rasters. The
    // receiver can now reuse its working buffers without copying the image.
    std::function<void(Image&&)> frame;
    // Only complete, integrity-checked reports may carry structured coordinates.
    std::function<void(Report)> report;
    std::function<void(std::span<const int16_t>)> audio;
};
class Decoder {
public:
    virtual ~Decoder() = default;
    virtual void push(int64_t tick, std::span<const int16_t> pcm) = 0;
    // Finalize this segment on EOF or gap. Never report partial data as complete.
    // The caller then discards this decoder and constructs another after a gap.
    virtual void finish() = 0;
};
std::unique_ptr<Decoder> rtty(Config config, Sink sink);
std::unique_ptr<Decoder> psk(Config config, Sink sink);
std::unique_ptr<Decoder> sstv(Config config, Sink sink);
std::unique_ptr<Decoder> fax(Config config, Sink sink);
std::unique_ptr<Decoder> beacon(Config config, Sink sink);
std::unique_ptr<Decoder> sitor(Config config, Sink sink);
std::unique_ptr<Decoder> dsc(Config config, Sink sink);
std::unique_ptr<Decoder> selcal(Config config, Sink sink);
std::unique_ptr<Decoder> make(Config config, Sink sink);
}
