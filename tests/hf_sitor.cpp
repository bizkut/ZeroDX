#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx;
using namespace zdx::hf;

constexpr auto alpha = "BBBBYYY";
constexpr auto phasing2 = "YBBYYBB";
constexpr auto fixture = "\r\nZCZC IA42\r\nTEST NAVIGATION WARNING\r\nPOSITION 54-32.8N 011-16.9E\r\nNNNN\r\n\n";
constexpr auto expected = "ZCZC IA42\nTEST NAVIGATION WARNING\nPOSITION 54-32.8N 011-16.9E\nNNNN";

void check(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}

// Independent over-the-air order from M.476 Table 1 (B = high audio tone).
// Assemble transmitted traffic in wire notation, rather than using the
// decoder's bit representation or CCIR-476 table.
std::vector<std::string_view> traffic(std::string_view text) {
    constexpr std::array letters{
        "BBBYYYB", "YBYYBBB", "BYBBBYY", "BBYYBYB", "YBBYBYB", "BBYBBYY", "BYBYBBY",
        "BYYBYBB", "BYBBYYB", "BBBYBYY", "YBBBBYY", "BYBYYBB", "BYYBBBY", "BYYBBYB",
        "BYYYBBB", "BYBBYBY", "YBBBYBY", "BYBYBYB", "BBYBYYB", "YYBYBBB", "YBBBYYB",
        "YYBBBBY", "BBBYYBY", "YBYBBBY", "BBYBYBY", "BBYYYBB"};
    constexpr std::string_view marks = "-?:38().,9014'57=2/6+";
    constexpr std::string_view correspondence = "ABCEIKLMNOPQRSTUVWXYZ";
    static_assert(marks.size() == correspondence.size());
    std::vector<std::string_view> out;
    bool figures = false;
    for (const char c : text) {
        switch (c) {
        case '\r': out.emplace_back("YYYBBBB"); continue;
        case '\n': out.emplace_back("YYBBYBB"); continue;
        case ' ': out.emplace_back("YYBBBYB"); continue;
        }
        const bool needs_figures = c < 'A' || c > 'Z';
        if (needs_figures != figures) {
            out.emplace_back(needs_figures ? "YBBYBBY" : "YBYBBYB");
            figures = needs_figures;
        }
        const auto index = marks.find(c);
        check(!figures || index != marks.npos, "fixture character outside alphabet");
        const char letter = figures ? correspondence[index] : c;
        out.emplace_back(letters[letter - 'A']);
    }
    return out;
}

// The fixture writes the first copy at an even slot and the repeat exactly
// five air slots later. Unused RX slots contain phase 1; the final three DX
// slots carry alpha, the last one following the final RX.
std::vector<std::string> transmission(std::string_view text, size_t phasing_pairs = 6) {
    const auto payload = traffic(text);
    const size_t offset = phasing_pairs * 2;
    std::vector<std::string> wire(offset + 2 * (payload.size() + 3) - 1);
    for (size_t i = 0; i < wire.size(); ++i)
        wire[i] = i % 2 == 1 || i >= offset + 2 * payload.size() ? alpha : phasing2;
    for (size_t i = 0; i < payload.size(); ++i) {
        wire[offset + 2 * i] = payload[i];
        wire[offset + 2 * i + 5] = payload[i];
    }
    return wire;
}

size_t air_index(std::string_view text, std::string_view prefix) {
    check(text.starts_with(prefix), "invalid fixture error location");
    return 12 + 2 * traffic(prefix).size();
}

void flip(std::string& word, size_t bit) { word[bit] = word[bit] == 'B' ? 'Y' : 'B'; }

std::vector<int16_t> audio(const std::vector<std::string>& wire, double center = 1700,
                           bool reverse = false, int noise = 0, double period = 120) {
    std::minstd_rand random(80421);
    const auto fuzz = [&] { return noise ? static_cast<int>(random() % (2 * noise + 1)) - noise : 0; };
    std::vector<int16_t> pcm(257);
    const size_t lead = pcm.size();
    pcm.reserve(lead + static_cast<size_t>(std::ceil(wire.size() * 7 * period)) + 257);
    for (auto& sample : pcm) sample = fuzz();
    double phase = 0.518;
    size_t bits = 0;
    constexpr double rad = 2 * std::numbers::pi / sample_rate;
    for (const auto& symbol : wire) {
        check(symbol.size() == 7, "fixture symbol length");
        for (const char c : symbol) {
            const double step = rad * (center + ((c == 'B') != reverse ? 85 : -85));
            const size_t end = lead + std::llround(++bits * period);
            while (pcm.size() < end) {
                pcm.push_back(c == ' ' ? fuzz() : static_cast<int16_t>(8500 * std::sin(phase) + fuzz()));
                phase += step;
                if (phase > 2 * std::numbers::pi) phase -= 2 * std::numbers::pi;
            }
        }
    }
    for (int i = 0; i < 257; ++i) pcm.push_back(fuzz());
    return pcm;
}

struct Receiver {
    explicit Receiver(Kind kind = Kind::Navtex, int tune = 0, bool reverse = false)
        : decoder(sitor(Config{.kind = kind, .tone = tune, .reverse = reverse}, Sink{
              .text = [](int64_t, std::string_view) { throw std::runtime_error("unexpected text callback"); },
              .status = [this](std::string_view note) { statuses.emplace_back(note); },
              .report = [this](Report report) {
                  check(!report.position, "free-text position became a fix");
                  reports.push_back(std::move(report));
              },
          })) {}

    void push(std::span<const int16_t> pcm) {
        constexpr std::array<size_t, 7> chunks{1, 37, 201, 760, 11, 1499, 113};
        for (size_t i = 0; !pcm.empty(); ++i) {
            const auto n = std::min(pcm.size(), chunks[i % chunks.size()]);
            decoder->push(tick, pcm.first(n));
            pcm = pcm.subspan(n);
            tick += n;
        }
    }

    void failed(const char* description) {
        decoder->finish();
        check(reports.empty() && !statuses.empty(), description);
    }

    std::vector<Report> reports;
    std::vector<std::string> statuses;
    std::unique_ptr<Decoder> decoder;
    int64_t tick = 20'987'654'321'000;
};

void clean_and_corrected() {
    Receiver clean;
    const auto start = clean.tick;
    clean.push(audio(transmission(fixture)));
    clean.decoder->finish();
    check(clean.reports.size() == 1 && clean.reports[0].protocol == "NAVTEX" &&
          clean.reports[0].text == expected && clean.statuses.empty(), "clean NAVTEX known answer");
    const auto first_z = start + 257 + 16 * 7 * 120;
    check(std::abs(clean.reports[0].tick - first_z) < 20, "absolute NAVTEX header timestamp");

    auto wire = transmission(fixture, 4);
    flip(wire[12], 1); // first header Z, only DX is invalid
    const auto second = 8 + 2 * traffic("\r\nZCZC IA42\r\nTEST ").size();
    wire[second + 5] = "       "; // erase RX of the following body symbol
    Receiver corrected(Kind::Navtex, 1540, true);
    corrected.push(audio(wire, 1597, true, 4700, 120.17));
    corrected.decoder->finish();
    check(corrected.reports.size() == 1 && corrected.reports[0].text == expected &&
          corrected.statuses.empty(), "single-copy recovery with noise, mistuning and drift");
}

void malformed_and_truncated() {
    const auto body = air_index(fixture, "\r\nZCZC IA42\r\nTEST ");
    auto wire = transmission(fixture);
    flip(wire[body], 0);
    flip(wire[body + 5], 1);
    Receiver broken;
    broken.push(audio(wire));
    check(broken.reports.empty() && !broken.statuses.empty(), "two invalid copies accepted");
    broken.push(audio(transmission(fixture)));
    check(broken.reports.size() == 1 && broken.reports[0].text == expected,
          "damaged bulletin poisoned duplicate suppression or reacquisition");

    wire = transmission(fixture);
    wire[body + 5] = "YYBBBYB"; // valid SPACE instead of N
    Receiver conflict;
    conflict.push(audio(wire));
    conflict.failed("conflicting valid CCIR-476 symbols accepted");

    Receiver header;
    header.push(audio(transmission("ZCZC I442\r\nNOT A BULLETIN\r\nNNNN\r\n\n")));
    header.failed("invalid station/subject/serial header accepted");

    Receiver false_end;
    false_end.push(audio(transmission("ZCZC IA42\r\nTEST NNNN TOKEN\r\nNNNNX\r\n")));
    false_end.failed("partial or embedded end marker accepted");

    Receiver truncated;
    wire = transmission(fixture);
    const auto trailer = air_index(fixture,
        "\r\nZCZC IA42\r\nTEST NAVIGATION WARNING\r\nPOSITION 54-32.8N 011-16.9E\r\nNNN");
    wire.resize(trailer + 5); // no repeated final N and no logical terminator line
    truncated.push(audio(wire));
    truncated.failed("truncated NAVTEX capture accepted");

    Receiver gap;
    gap.push(audio(wire));
    gap.tick += 800'000;
    gap.push(audio(transmission(fixture)));
    check(gap.reports.size() == 1 && !gap.statuses.empty(), "capture gap combined two bulletins");
}

void duplicates() {
    Receiver receiver;
    const auto bulletin = [&](std::string_view header) {
        receiver.push(audio(transmission("ZCZC " + std::string(header) + "\r\nWARNING\r\nNNNN\r\n\n")));
    };
    bulletin("IA42");
    bulletin("IA43");
    bulletin("IA42");
    bulletin("IB42");
    bulletin("JA42");
    bulletin("IA00");
    bulletin("IA00");
    check(receiver.reports.size() == 6 && receiver.statuses.empty(), "NAVTEX duplicate identity or 00 exception");
    receiver.tick += 72LL * 3600 * 12000;
    bulletin("IA42");
    check(receiver.reports.size() == 7, "serial did not expire after 72 hours of replay time");
}

void raw_sitor_b() {
    constexpr auto raw = "\r\nCQ DE TEST\r\nKEEP NNNN TOKEN 73?\r\n";
    Receiver sitor_b(Kind::SitorB);
    sitor_b.push(audio(transmission(raw)));
    sitor_b.decoder->finish();
    check(sitor_b.reports.size() == 1 && sitor_b.reports[0].protocol == "SITOR-B" &&
          sitor_b.reports[0].text == "CQ DE TEST\nKEEP NNNN TOKEN 73?", "raw collective FEC known answer");

    auto wire = transmission(raw);
    for (size_t i = wire.size() - 1; i >= wire.size() - 5; i -= 2) wire[i] = phasing2;
    wire.emplace_back(alpha);
    for (int i = 0; i < 4; ++i) {
        wire.emplace_back(phasing2);
        wire.emplace_back(alpha);
    }
    auto next = transmission("SECOND COLLECTIVE BLOCK", 0);
    wire.insert(wire.end(), next.begin(), next.end());
    Receiver continuous(Kind::SitorB);
    continuous.push(audio(wire));
    check(continuous.reports.size() == 2 && continuous.reports[0].text == sitor_b.reports[0].text &&
          continuous.reports[1].text == "SECOND COLLECTIVE BLOCK" && continuous.statuses.empty(),
          "inter-message phasing lost or merged SITOR-B blocks");

    wire = transmission(raw);
    wire.pop_back(); // no complete three-alpha end-of-emission sequence
    Receiver incomplete(Kind::SitorB);
    incomplete.push(audio(wire));
    incomplete.failed("raw truncated block accepted");

    wire = transmission(raw);
    for (size_t i = 12; i < wire.size(); ++i)
        if (wire[i] != alpha) for (size_t j = 0; j < 7; ++j) flip(wire[i], j);
    Receiver selective(Kind::SitorB);
    selective.push(audio(wire));
    check(selective.reports.empty(), "inverted selective traffic decoded as collective");

    wire = transmission(raw, 0);
    Receiver unphased(Kind::SitorB);
    unphased.push(audio(wire, 1700, false, 4500));
    unphased.decoder->finish();
    check(unphased.reports.empty(), "unphased symbols decoded as collective");

    Receiver noise(Kind::SitorB);
    noise.push(audio(std::vector<std::string>(200, "       "), 1700, false, 9500));
    noise.decoder->finish();
    check(noise.reports.empty(), "noise decoded as collective");
}

void write_wav(const char* path) {
    const auto pcm = audio(transmission(fixture, 72));
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.exceptions(std::ios::failbit | std::ios::badbit);
    const auto little = [&](uint32_t n, int bytes) {
        for (int i = 0; i < bytes; ++i) file.put(static_cast<char>((n >> (8 * i)) & 255));
    };
    const uint32_t size = pcm.size() * sizeof(int16_t);
    file.write("RIFF", 4); little(size + 36, 4);
    file.write("WAVEfmt ", 8); little(16, 4); little(1, 2); little(1, 2);
    little(sample_rate, 4); little(sample_rate * 2, 4); little(2, 2); little(16, 2);
    file.write("data", 4); little(size, 4);
    for (const int16_t sample : pcm) little(static_cast<uint16_t>(sample), 2);
    file.close();
}
} // namespace

// V ID: a ZCZC bulletin is NAVTEX, found away from the 1700 Hz center and in
// reverse polarity; collective SITOR-B traffic without one is SITOR-B.
void identification() {
    const auto pcm = audio(transmission(fixture, 4), 1240, true, 1500);
    const auto navtex = zdx::hf::identify_data(pcm, 0, 1250);
    if (navtex.mode != zdx::Mode::NAVTEX || std::abs(navtex.tone_hz - 1240) > 6 || !navtex.reverse)
        throw std::runtime_error("V ID missed NAVTEX, its center or its polarity: " + navtex.reason);
    const auto raw = zdx::hf::identify_data(audio(transmission("\r\nCQ DE TEST\r\nKEEP NNNN TOKEN 73?\r\n", 4), 1700, false, 1500), 0, 1700);
    if (raw.mode != zdx::Mode::SitorB) throw std::runtime_error("V ID missed raw SITOR-B: " + raw.reason);
}

int main(int argc, char** argv) {
    identification();
    try {
        if (argc > 1) {
            write_wav(argv[1]);
        } else {
            clean_and_corrected();
            malformed_and_truncated();
            duplicates();
            raw_sitor_b();
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
