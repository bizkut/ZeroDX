#include "core/wide/wide.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace zdx::hf;

void require(bool condition, const char* why) {
    if (!condition) throw std::runtime_error(why);
}

// Independent waveform encoder: polynomial division and delay registers per
// Yaesu rev 1.02 figures 4-25, 4-26, 4-27 and appendix B, not decoder helpers.
unsigned crc(std::span<const uint8_t> bytes) {
    unsigned remainder = 0;
    auto bit = [&](unsigned value) {
        remainder = (remainder << 1) | value;
        if (remainder & 0x10000) remainder ^= 0x11021;
    };
    for (uint8_t b : bytes)
        for (int i = 7; i >= 0; --i) bit((b >> i) & 1);
    for (int i = 0; i < 16; ++i) bit(0);
    return remainder ^ 0xffff;
}

void append_bits(std::vector<unsigned>& bits, unsigned value, int width) {
    while (width--) bits.push_back((value >> width) & 1);
}

unsigned golay(unsigned data) {
    unsigned remainder = data << 11;
    for (int i = 22; i >= 11; --i)
        if (remainder & (1U << i)) remainder ^= 0xc75U << (i - 11);
    const unsigned word = (data << 11) | remainder;
    return (word << 1) | (std::popcount(word) % 2);
}

std::vector<unsigned> encode(std::vector<unsigned> bits) {
    bits.insert(bits.end(), 4, 0);
    std::vector<unsigned> trellis;
    unsigned a = 0, b = 0, c = 0, d = 0;
    for (const unsigned in : bits) {
        trellis.push_back(((in ^ c ^ d) << 1) | (in ^ a ^ b ^ d));
        d = c;
        c = b;
        b = a;
        a = in;
    }
    std::vector<unsigned> air;
    const size_t width = trellis.size() / 20;
    for (size_t col = 0; col < width; ++col)
        for (size_t row = 0; row < 20; ++row) air.push_back(trellis[row * width + col]);
    return air;
}

std::vector<unsigned> fich(std::array<uint8_t, 4> fields, bool bad_crc, unsigned word_error) {
    const unsigned check = crc(fields) ^ unsigned(bad_crc);
    const unsigned words[] = {
        unsigned(fields[0]) * 16 + (fields[1] >> 4),
        unsigned(fields[1] & 15) * 256 + fields[2],
        unsigned(fields[3]) * 16 + (check >> 12),
        check & 0xfff,
    };
    std::vector<unsigned> bits;
    append_bits(bits, golay(words[0]) ^ word_error, 24);
    for (int i = 1; i < 4; ++i) append_bits(bits, golay(words[i]), 24);
    return encode(std::move(bits));
}

std::vector<unsigned> dch(std::string_view text, bool bad_crc = false) {
    require(text.size() == 10 || text.size() == 20, "fixture field length");
    std::vector<uint8_t> bytes;
    // PN9 initial bits 100100111, then recurrence x[n] = x[n-5] xor x[n-9].
    std::vector<unsigned> pn{1,0,0,1,0,0,1,1,1};
    while (pn.size() < 8 * text.size()) pn.push_back(pn[pn.size() - 5] ^ pn[pn.size() - 9]);
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned whitening = 0;
        for (size_t j = 0; j < 8; ++j) whitening = (whitening << 1) | pn[i * 8 + j];
        bytes.push_back(static_cast<uint8_t>(text[i] ^ whitening));
    }
    std::vector<unsigned> bits;
    for (uint8_t b : bytes) append_bits(bits, b, 8);
    append_bits(bits, crc(bytes) ^ unsigned(bad_crc), 16);
    return encode(std::move(bits));
}

using Frame = std::array<unsigned, 480>;
Frame frame(std::array<uint8_t, 4> fields, bool bad_crc = false, unsigned word_error = 0) {
    Frame out{};
    constexpr uint8_t sync[] = {0xd4, 0x71, 0xc9, 0x63, 0x4d};
    size_t i = 0;
    for (uint8_t byte : sync)
        for (unsigned n : {6, 4, 2, 0}) out[i++] = (byte >> n) & 3;
    const auto encoded = fich(fields, bad_crc, word_error);
    std::copy(encoded.begin(), encoded.end(), out.begin() + 20);
    return out;
}

void payload(Frame& out, const std::vector<unsigned>& data, size_t segment, size_t offset) {
    for (size_t i = 0; i < data.size(); i += segment)
        std::copy_n(data.begin() + i, segment, out.begin() + 120 + (i / segment) * 72 + offset);
}

// Independent TX root-raised-cosine pulse (rolloff .2, eight symbols total),
// centered at sample 5 of each 10-sample symbol. One knob reverses polarity.
std::vector<int16_t> pcm(std::span<const Frame> frames, bool inverted = false) {
    constexpr double pi = std::numbers::pi_v<double>, rolloff = 0.2;
    std::array<double, 81> pulse{};
    for (int i = -40; i <= 40; ++i) {
        const double t = i / 10.0;
        pulse[i + 40] = i == 0 ? 1 + rolloff * (4 / pi - 1)
            : (std::sin(pi * t * (1 - rolloff)) + 4 * rolloff * t * std::cos(pi * t * (1 + rolloff)))
                / (pi * t * (1 - 16 * rolloff * rolloff * t * t));
    }
    constexpr size_t lead = 143;
    std::vector<double> signal(lead + frames.size() * 4800 + 100, 2700);
    const double gain = inverted ? -1950 : 1950;
    constexpr int levels[] = {1, 3, -1, -3};
    for (size_t n = 0; n < frames.size(); ++n)
        for (size_t s = 0; s < frames[n].size(); ++s)
            for (size_t i = 0; i < pulse.size(); ++i)
                signal[lead + n * 4800 + 10 * s + i - 35] += pulse[i] * gain * levels[frames[n][s]];
    std::vector<int16_t> out;
    out.reserve(signal.size());
    uint32_t rng = 0xd471c963;
    for (double sample : signal) {
        rng = rng * 1664525U + 1013904223U;
        const int noise = static_cast<int>(rng >> 21) - 1024;
        out.push_back(static_cast<int16_t>(std::lround(sample) + noise));
    }
    return out;
}

struct Replay {
    std::vector<Report> reports;
    std::unique_ptr<Decoder> decoder;
    explicit Replay() {
        Sink sink;
        sink.report = [&](Report report) {
            require(report.protocol == "YSF" && !report.position, "unexpected report type or coordinates");
            require(reports.empty() || reports.back().tick < report.tick, "non-monotonic report ticks");
            reports.push_back(std::move(report));
        };
        sink.audio = [](std::span<const int16_t>) { throw std::runtime_error("unexpected YSF audio"); };
        decoder = ysf(Config{Kind::Ysf}, std::move(sink));
    }
};

std::vector<Report> decode(std::span<const int16_t> samples, size_t chunk = 113) {
    Replay run;
    for (size_t at = 0; at < samples.size(); at += chunk)
        run.decoder->push(4000 + static_cast<int64_t>(at), samples.subspan(at, std::min(chunk, samples.size() - at)));
    run.decoder->finish();
    return std::move(run.reports);
}

bool has(const Report& r, const char* what) { return r.text.find(what) != std::string::npos; }

void synthetic() {
    constexpr std::array<uint8_t, 9> check{'1','2','3','4','5','6','7','8','9'};
    require(crc(check) == 0xce3c && golay(0x800) == 0x800c75, "encoder check vectors");
    constexpr std::array<uint8_t, 4> metadata{0x2c, 0x07, 0x56, 0xce};
    auto header = frame(metadata, false, 0x800810); // three errors in one Golay word
    header[22] ^= 2; // errors in separated on-air dibits, outside Golay's input
    header[52] ^= 1;
    payload(header, dch("N0DST     N0SRC/P   "), 36, 0);
    payload(header, dch("N0DOWN    N0UP      "), 36, 36);
    auto dn = frame({0x60, 0x0d, 2, 0});
    payload(dn, dch("N1SRC     "), 20, 0);
    auto vd1 = frame({0x60, 2, 0, 0});
    payload(vd1, dch("CQ        N1VD      "), 36, 0);
    auto data = frame({0x60, 1, 1, 0});
    payload(data, dch("CQ        N2DATA    "), 36, 0);
    payload(data, dch("N2DOWN    N2UP      "), 36, 36);
    auto subheader = frame({0x64, 1, 3, 0});
    const auto id = dch("               aAbB1");
    std::copy(id.begin(), id.end(), subheader.begin() + 120);
    auto term = frame({0xa4, 5, 2, 0});
    payload(term, dch("*****aBc01N2TERM    "), 36, 0);
    payload(term, dch("X2BAD     Y2BAD     ", true), 36, 36);
    auto bad_dch = frame({0x60, 0x0d, 2, 0});
    payload(bad_dch, dch("N3BAD     ", true), 20, 0);
    auto non_callsign = frame({0x60, 0x37, 2, 0});
    payload(non_callsign, dch("N4DATA    "), 20, 0); // DN FN=6 is data, not a callsign
    auto bad_ascii = frame({0x60, 0x0d, 2, 0});
    payload(bad_ascii, dch("N3\nLOG    "), 20, 0);
    const std::array frames{header, dn, vd1, data, subheader, term, bad_dch, non_callsign, bad_ascii};
    const auto samples = pcm(frames, true);
    const auto reports = decode(samples);
    require(reports.size() == frames.size(), "clean/back-to-back frame count");
    require(std::abs(reports[0].tick - 1035) <= 1 && std::abs(reports[1].tick - 2235) <= 1,
            "frame timestamps do not use the 12 kHz clock");
    require(has(reports[0], "header V/D2 frame=0/7 block=0/0 call=individual cs=2 deviation=narrow route=2 path=internet sql=off code=78") &&
            has(reports[0], "dst=N0DST src=N0SRC/P down=N0DOWN up=N0UP"), "FICH/callsign known answer after both FEC stages");
    require(has(reports[1], "communications V/D2 frame=1/5") && has(reports[1], "src=N1SRC") &&
            !has(reports[1], "N0SRC"), "DN DCH or stale identity");
    require(has(reports[2], "communications V/D1") && has(reports[2], "dst=CQ src=N1VD"), "V/D1 CSD1");
    require(has(reports[3], "communications Data FR") && has(reports[3], "dst=CQ src=N2DATA down=N2DOWN up=N2UP"), "Data FR CSD1/CSD2");
    require(has(reports[4], "communications Voice FR frame=0/1") && has(reports[4], "rem-src-id=aAbB1"), "Voice FR subheader CSD3");
    require(has(reports[5], "terminator V/D2") && has(reports[5], "dst-id=***** src-id=aBc01 src=N2TERM") &&
            !has(reports[5], "down=") && !has(reports[5], "up="), "radio IDs or CRC-invalid CSD2 leaked");
    require(!has(reports[6], "src="), "bad DN data CRC leaked callsign");
    require(!has(reports[7], "src=") && !has(reports[7], "dst="), "uninterpreted payload leaked data");
    require(!has(reports[8], "src="), "CRC-valid non-printable callsign leaked");

    const auto corrupt = pcm(std::array{header, frame(metadata, true), frame(metadata, false, 0x900810), dn});
    const auto recovered = decode(corrupt, 1);
    require(recovered.size() == 2 && has(recovered[0], "src=N0SRC/P") && has(recovered[1], "src=N1SRC"),
            "bad FICH CRC or uncorrectable Golay published a report, or resync failed");
    const auto one = pcm(std::span(&header, 1));
    require(decode(std::span(one).first(143 + 4790)).empty(), "EOF mid-frame published metadata");
    std::array<int16_t, 9600> noise;
    uint32_t state = 0x5a4e921b;
    for (auto& sample : noise) {
        state = state * 1664525U + 1013904223U;
        sample = static_cast<int16_t>(static_cast<int>(state >> 18) - 8192);
    }
    require(decode(noise).empty(), "noise alone published metadata");
    const auto contiguous = decode(samples, samples.size());
    require(contiguous.size() == reports.size(), "PCM block size changed the frame count");
    for (size_t i = 0; i < reports.size(); ++i)
        require(contiguous[i].tick == reports[i].tick && contiguous[i].text == reports[i].text,
                "PCM block size changed the reports");
}

void reference(const char* path) {
    std::ifstream input(path, std::ios::binary);
    require(input.is_open(), "cannot open pinned YSF discriminator reference");
    Replay run;
    std::array<uint8_t, 2 * 2717> bytes;
    std::array<int16_t, 2717> pcm;
    int64_t tick = 0;
    while (input) {
        input.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
        const size_t count = static_cast<size_t>(input.gcount());
        require(count % 2 == 0, "incomplete PCM sample in reference");
        for (size_t i = 0; i < count / 2; ++i)
            pcm[i] = std::bit_cast<int16_t>(static_cast<uint16_t>(bytes[2 * i] | (bytes[2 * i + 1] << 8)));
        run.decoder->push(tick, std::span(pcm).first(count / 2));
        tick += count / 2;
    }
    require(input.eof() && !input.bad() && tick == 2111488, "unexpected pinned reference size");
    run.decoder->finish();
    const auto seen = [&](const char* field) {
        return std::any_of(run.reports.begin(), run.reports.end(), [&](const Report& r) { return has(r, field); });
    };
    std::cout << "YSF pinned reference: " << run.reports.size() << " validated frames\n";
    // Callsign expectations are independently documented in pinned DSDcc's messagefile.md.
    require(run.reports.size() > 100 &&
            seen("communications V/D2 frame=0/7 block=0/0 call=group cs=2 deviation=wide"),
            "reference FICH decode insufficient");
    require(seen("src=F6FCE") && seen("dst=**********") && seen("down=F5ZOO-R1") && seen("up=F5ZOO-R1") &&
            seen("rem-src-id=E55vv"), "reference CSD known answer missing");
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc <= 2, "usage: wide_ysf [path/to/ysf_f5zoo.dis]");
        synthetic();
        if (argc == 2) reference(argv[1]);
        std::cout << "YSF streaming and FEC/CRC checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
