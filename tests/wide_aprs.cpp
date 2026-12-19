#include "core/wide/wide.hpp"
#include "aprs_signal.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx::hf;
using namespace aprs_signal;
constexpr int64_t origin = 987654321;
constexpr std::string_view payload = "!4730.00N/12230.00W>ZeroDX APRS bench";
constexpr std::string_view header = "N0CALL-12>APZDX,WIDE1-1*,WIDE2-2:";

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Signal {
    int lead = 37;
    double phase = 0.93;
    double bit_samples = 10;
    int noise = 0;
    int dc = 0;
    double mark_amp = 9500;
    double space_amp = 9500;
    double offset = 0;
    bool mark = false;
};

std::vector<int16_t> waveform(std::string_view bits, Signal signal = {}) {
    uint32_t rng = 0xa6358b97;
    const auto noise = [&] {
        rng = rng * 1664525 + 1013904223;
        return (static_cast<int>(rng >> 16) - 32768) * signal.noise / 32768;
    };
    std::vector<int16_t> pcm;
    for (int i = 0; i < signal.lead; ++i) pcm.push_back(static_cast<int16_t>(signal.dc + noise()));
    int made = 0;
    for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i] == '0') signal.mark = !signal.mark;
        const double step = ((signal.mark ? 1200 : 2200) + signal.offset) * (2 * std::numbers::pi / 12000);
        const double amp = signal.mark ? signal.mark_amp : signal.space_amp;
        const auto end = static_cast<int>(std::lround((i + 1) * signal.bit_samples));
        for (; made < end; ++made) {
            pcm.push_back(static_cast<int16_t>(std::lround(amp * std::sin(signal.phase)) + signal.dc + noise()));
            signal.phase += step;
            if (signal.phase > 2 * std::numbers::pi) signal.phase -= 2 * std::numbers::pi;
        }
    }
    return pcm;
}

std::vector<Report> decode(std::span<const int16_t> pcm, size_t split = 109) {
    std::vector<Report> reports;
    Sink sink;
    sink.report = [&](Report r) { reports.push_back(std::move(r)); };
    auto decoder = aprs(Config{.kind = Kind::Aprs}, std::move(sink));
    for (size_t i = 0; i < pcm.size();) {
        const size_t n = std::min(1 + i % split, pcm.size() - i);
        decoder->push(origin + static_cast<int64_t>(i), pcm.subspan(i, n));
        i += n;
    }
    decoder->finish();
    return reports;
}

const Report& one(const std::vector<Report>& reports) {
    require(reports.size() == 1 && reports[0].protocol == "APRS", "expected exactly one APRS report");
    return reports[0];
}

void fix(const Report& r, std::string_view id, double lat, double lon) {
    require(r.position && r.position->id == id && std::abs(r.position->lat - lat) < 1e-8 &&
            std::abs(r.position->lon - lon) < 1e-8, "incorrect explicit APRS fix");
}

void save_wav(const char* path, std::span<const int16_t> pcm) {
    std::ofstream out(path, std::ios::binary);
    const auto little = [&](uint32_t value, int size) {
        while (size-- > 0) {
            out.put(static_cast<char>(value & 0xff));
            value >>= 8;
        }
    };
    const auto data_bytes = static_cast<uint32_t>(pcm.size() * 2);
    out << "RIFF";
    little(36 + data_bytes, 4);
    out << "WAVEfmt ";
    little(16, 4);
    little(1, 2);
    little(1, 2);
    little(12000, 4);
    little(24000, 4);
    little(2, 2);
    little(16, 2);
    out << "data";
    little(data_bytes, 4);
    for (const auto sample : pcm) little(static_cast<uint16_t>(sample), 2);
    out.close();
    require(static_cast<bool>(out), "writing APRS WAV failed");
}

void run(const char* wav) {
    constexpr std::array<uint8_t, 9> crc_check{'1','2','3','4','5','6','7','8','9'};
    require(fcs(byte_bits(crc_check)) == 0x7609, "invalid fixture CRC-16/X.25 check value");
    const auto packet = ui(payload);
    const auto clean = frame(packet);
    const auto pcm = waveform(clean);
    const auto reports = decode(pcm, 1);
    const auto& report = one(reports);
    require(report.text == std::string(header) + std::string(payload), "AX.25 path/SSID/text is incorrect");
    require(std::abs(report.tick - (origin + 37 + (flag_count - 1) * 80)) < 5,
            "wrong APRS opening-flag timestamp");
    fix(report, "N0CALL-12", 47.5, -122.5);

    for (int phase = 0; phase < 12; ++phase) {
        const double twist = phase % 2 == 0 ? 0.63 : 1.54;
        const auto impaired = waveform(clean, {.lead = 17 + phase, .phase = phase * 0.51,
            .bit_samples = 10 + 0.045 * (phase % 2 == 0 ? 1 : -1), .noise = 2100, .dc = -4000,
            .mark_amp = 9500 * twist, .space_amp = 9500, .offset = phase - 6.0, .mark = phase % 2 != 0});
        const auto decoded = decode(impaired);
        fix(one(decoded), "N0CALL-12", 47.5, -122.5);
    }

    const auto timed = ui("@232145h3456.79S310201.50E>overlay", false);
    const auto timed_reports = decode(waveform(frame(timed)));
    fix(one(timed_reports), "N0CALL-12", -(34 + 56.79 / 60), 102 + 1.50 / 60);
    fix(one(decode(waveform(frame(ui("/092345z1230.00S/05615.00E-"))))), "N0CALL-12", -12.5, 56.25);
    fix(one(decode(waveform(frame(ui("=9000.00N\\18000.00E-"))))), "N0CALL-12", 90, 180);
    fix(one(decode(waveform(frame(ui(";LEADER   *091530z4730.00N/12230.00W>"))))), "LEADER", 47.5, -122.5);
    fix(one(decode(waveform(frame(ui(")Aid #2!4730.00N/12230.00WA"))))), "Aid #2", 47.5, -122.5);

    for (const std::string_view text : {
             ">IO91SX/- grid status", "[IO91SX]", ":N0CALL   :!4730.00N/12230.00W>",
             "}N0CALL>APRS:!4730.00N/12230.00W>", "!4723.  N/12230.00W>", "!4730.00N/12230.0 W>",
             "!/5L!!<*e7>7P[", "`abc12345", "$GPGLL,4730.00,N,12230.00,W,092204,A", "!4730.00N/12230.00W",
             "!4730.00Nx12230.00W>", "!4730.00N/12230.00W ", "!4760.00N/12230.00W>",
             "!9101.00S/12230.00W>", "!9000.01N/12230.00W>", "!4730.00N/18000.01W>",
             "!4730.00N/18100.00E>", "!4730.00n/12230.00W>", "!4730.00N/12230.00Q>",
             "!0000.00N\\00000.00W.", "/002500z4730.00N/12230.00W>", "@092460/4730.00N/12230.00W>",
             "@236000h4730.00N/12230.00W>", "@010203x4730.00N/12230.00W>",
             ";LEADER   _091530z4730.00N/12230.00W>", ")Aid #2_4730.00N/12230.00WA",
             ")AB!4730.00N/12230.00WA", ";         *091530z4730.00N/12230.00W>"}) {
        const auto decoded = decode(waveform(frame(ui(text))));
        const auto& row = one(decoded);
        require(!row.position && row.text.ends_with(text), "non-position or incomplete position created a fix");
    }
    require(!one(decode(waveform(frame(ui(">destination address is a grid", false, "IO91SX"))))).position,
            "destination address grid became a fix");
    const auto text_only = decode(waveform(frame(ui(">Test\r\n", false))));
    require(one(text_only).text == "N0CALL-12>APZDX:>Test", "terminal CR/LF leaked into APRS text");

    const auto direct = ui(">direct frame", false);
    auto shared = clean + body(direct);
    shared += flag;
    const auto paired = decode(waveform(shared));
    require(paired.size() == 2 && paired[1].text == "N0CALL-12>APZDX:>direct frame" && !paired[1].position,
            "two valid packets sharing an HDLC flag did not decode separately");
    const auto stuffed = body(ui(">stuffing ~~~~~~"));
    const auto stuffing = decode(waveform(preamble() + stuffed + std::string(flag)));
    require(one(stuffing).text.ends_with(">stuffing ~~~~~~"), "transparent HDLC bit stuffing corrupted payload");
    require(decode(waveform(frame(packet, true))).empty(), "bad FCS accepted");
    require(decode(waveform(clean.substr(0, clean.size() - 1))).empty(), "partial closing flag accepted");
    auto cut = waveform(clean.substr(0, clean.size() - 1));
    cut.resize(cut.size() + 500);
    require(decode(cut).empty(), "a silent tail completed a truncated closing flag");
    require(decode(waveform(preamble() + body(packet) + "0" + std::string(flag))).empty(),
            "a non-octet-aligned HDLC frame was accepted");
    require(decode(waveform(preamble() + body(packet) + "111111111111111" + std::string(flag))).empty(),
            "an aborted HDLC frame was accepted");
    auto recovered = frame(packet, true) + body(direct);
    recovered += flag;
    require(one(decode(waveform(recovered))).text == "N0CALL-12>APZDX:>direct frame",
            "a corrupt packet prevented receiving the next packet");
    // This information field's FCS ends in five ones. The trailing stuffed
    // zero is mandatory even when the next on-air bit starts the closing flag.
    auto missing_stuff = body(ui(">stuffing 13"));
    require(missing_stuff.ends_with("111110"), "invalid terminal stuffing test fixture");
    missing_stuff.pop_back();
    require(decode(waveform(preamble() + missing_stuff + std::string(flag))).empty(),
            "a missing terminal stuffed zero was accepted");
    require(decode(waveform(std::string(1400, '0'), {.noise = 3000})).empty(), "unframed audio created a report");
    require(decode(waveform("", {.lead = 12000, .noise = 12000})).empty(), "noise alone created a report");

    auto bytes = packet;
    bytes[0] |= 1;
    require(decode(waveform(frame(bytes))).empty(), "malformed shifted AX.25 address was accepted");
    bytes = packet;
    bytes[6] |= 1;
    require(decode(waveform(frame(bytes))).empty(), "early AX.25 address stop was accepted");
    bytes = packet;
    bytes[27] &= 0xfe;
    require(decode(waveform(frame(bytes))).empty(), "missing AX.25 address stop was accepted");
    bytes = packet;
    bytes[28] = 0x13; // AX.25 UI with P/F set is not the APRS control byte.
    require(decode(waveform(frame(bytes))).empty(), "non-APRS AX.25 control field was accepted");
    bytes = packet;
    bytes[29] = 0xcc;
    require(decode(waveform(frame(bytes))).empty(), "non-APRS AX.25 protocol ID was accepted");
    require(decode(waveform(frame(ui("!\x01garbled")))).empty(), "opaque data was emitted as APRS text");
    require(decode(waveform(frame(ui(std::string(257, 'a'))))).empty(), "oversized information field was accepted");
    auto long_path = ui(std::string(256, 'a'));
    long_path[27] &= 0xfe;
    std::vector<uint8_t> extra_hops;
    for (int i = 0; i < 6; ++i) address(extra_hops, "RELAY", i == 5 ? 0x61 : 0x60);
    long_path.insert(long_path.begin() + 28, extra_hops.begin(), extra_hops.end());
    const std::string long_header = "N0CALL-12>APZDX,WIDE1-1*,WIDE2-2,RELAY,RELAY,RELAY,RELAY,RELAY,RELAY:";
    require(one(decode(waveform(frame(long_path)))).text == long_header + std::string(256, 'a'),
            "maximum standard AX.25 frame was not recovered");
    long_path[69] &= 0xfe;
    long_path.insert(long_path.begin() + 70, extra_hops.end() - 7, extra_hops.end());
    long_path.resize(79 + 32); // Exceed only the address count, not the overall frame size.
    require(decode(waveform(frame(long_path))).empty(), "more than eight digipeater addresses were accepted");

    if (wav) save_wav(wav, pcm);
}
} // namespace

int main(int argc, char** argv) {
    try {
        run(argc > 1 ? argv[1] : nullptr);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
