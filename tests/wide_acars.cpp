#include "core/wide/wide.hpp"
#include "core/wide/acars_fields.hpp"
#include "acars_signal.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
using zdx::hf::Report;
using namespace acars_signal;

void require(bool good, const char* why) {
    if (!good) throw std::runtime_error(why);
}

std::vector<Report> decode(std::span<const int16_t> pcm, int64_t start = 90000,
                           size_t gap_at = 0, size_t block = 119) {
    std::vector<Report> reports;
    zdx::hf::Sink sink;
    sink.report = [&](Report r) { reports.push_back(std::move(r)); };
    auto decoder = zdx::hf::acars({}, std::move(sink));
    for (size_t at = 0; at < pcm.size();) {
        size_t n = std::min(1 + at % block, pcm.size() - at);
        if (at < gap_at) n = std::min(n, gap_at - at);
        decoder->push(start + int64_t(at) + (gap_at && at >= gap_at ? 100 : 0), pcm.subspan(at, n));
        at += n;
    }
    decoder->finish();
    return reports;
}

void check_demo(const Pcm& pcm, int64_t at = 90000, size_t block = 119) {
    const auto reports = decode(pcm, at, 0, block);
    require(reports.size() == 1, "expected exactly one ACARS report");
    const auto& report = reports.front();
    require(report.protocol == "ACARS" && !report.position, "ACARS is a text-only report");
    require(report.text == "Label H1 aircraft=N12345 flight=ZZ1234: TEST POSITION 12.5 -34.5 CONTACT TEST",
            "decoded ACARS fields or text differ");
    require(std::abs(report.tick - (at + 29 + int64_t(mode * 40))) <= 2, "wrong ACARS header timestamp");
}

void negative(const Bytes& bytes, const char* message) {
    require(decode(modulate(bytes, {.tail = 100})).empty(), message);
}

void tests(const Pcm& demo) {
    constexpr std::array<uint8_t, 2> k7{0xcb, 0x37};
    require(bcs(k7) == 0x6b3e, "fixture BCS disagrees with ARINC 618 §2.2.10 vector");
    check_demo(demo);
    check_demo(demo, -300, 1);
    for (int i = 0; i < 10; ++i) {
        check_demo(modulate(frame(), {.offset = .1 * i, .ppm = i % 2 ? 400.0 : -400.0,
                                       .amplitude = i % 2 ? -10000.0 : 10000.0,
                                       .noise = 2800, .bias = 2300, .tail = 18}));
    }
    const std::string long_text = "X02AFY103A" + std::string(210, 'B');
    for (double drift : {-400.0, 400.0}) {
        const auto max = decode(modulate(frame(long_text), {.offset = .7, .ppm = drift,
                .amplitude = 16000, .noise = 1800, .bias = -700, .tail = 12}));
        require(max.size() == 1 && max[0].text.ends_with(std::string(210, 'B')), "maximum-length block lost");
    }
    const auto no_text = decode(modulate(frame("", "2.N123457_\x7f" "A"), {.tail = 6}));
    require(no_text.size() == 1 && no_text[0].text == "Label _DEL aircraft=N12345", "no-text uplink lost");

    auto bad = frame();
    bad[bad.size() - 2] ^= 5;
    negative(bad, "wrong BCS accepted");
    bad = frame(); bad.back() = parity(0x7e);
    negative(bad, "wrong BCS suffix accepted");
    bad.back() = 0xff;
    negative(bad, "DEL without odd parity accepted");
    bad = frame(); bad[prekey_octets] = parity('-');
    negative(bad, "bad bit sync accepted");
    bad = frame(); bad[prekey_octets + 2] = parity(0x17);
    negative(bad, "bad character sync accepted");
    bad = frame(); bad[prekey_octets + 4] = parity(0x02);
    negative(bad, "bad SOH accepted");
    negative(frame(payload, header, 3, true), "bad character parity accepted with recomputed BCS");
    negative(frame(payload, header, 3, false, 4), "missing STX accepted");
    negative(frame(payload, header, 0x17), "non-final ETB block accepted");
    negative(frame("M01BZZ1234LATE FRAGMENT"), "final downlink fragment accepted");
    negative(frame("M01AZZ1234\x05" "NOT TEXT"), "invalid text control accepted");
    negative(frame(payload, "2.N12345\x15P14"), "AMS downlink accepted");
    negative(frame(payload, "2.N12345\x15H1!"), "invalid block ID accepted");
    negative(frame(payload, "2.N12345\x04H14"), "invalid technical acknowledgment accepted");
    negative(frame(long_text + 'B'), "overlength block accepted");
    negative(frame("TEXT MAY BE THE LAST BLOCK", "2.N123457H1A"), "ambiguous uplink text accepted");
    require(decode(modulate({}, {.noise = 14000, .lead = 12000})).empty(), "noise became a report");

    Pcm truncated = demo;
    truncated.resize(truncated.size() - 80);
    require(decode(truncated).empty(), "truncated BCS became a report at EOF");
    truncated = demo;
    truncated.resize(truncated.size() - 5);
    require(decode(truncated).empty(), "missing final DEL bit became a report at EOF");
    // The BCS has already matched when only the last bit of DEL is weak.
    truncated.resize(truncated.size() + 100);
    require(decode(truncated).size() == 1, "weak last bit lost a checked message");
    truncated = demo;
    truncated.resize(truncated.size() - 80);
    truncated.resize(truncated.size() + 100);
    require(decode(truncated).empty(), "silence completed a truncated BCS");
    require(decode(demo, 90000, demo.size() / 2).empty(), "frame emitted across a timestamp discontinuity");
    truncated.insert(truncated.end(), demo.begin(), demo.end());
    auto reports = decode(truncated);
    require(reports.size() == 1 && reports[0].tick > 90000 + int64_t(demo.size()),
            "truncated frame prevented fresh sync, or reported prematurely");

    Pcm repeated = demo;
    repeated.insert(repeated.end(), demo.begin(), demo.end());
    reports = decode(repeated);
    require(reports.size() == 2 && reports[1].tick - reports[0].tick == int64_t(demo.size()),
            "back-to-back blocks were duplicated or lost");
}

// The value under a label; empty when it is missing.
std::string value(const std::vector<zdx::MessageField>& fields, std::string_view label) {
    for (auto& f : fields) if (f.label == label) return f.value;
    return {};
}
void expect(std::string_view label, std::string_view text, std::initializer_list<std::pair<const char*, const char*>> wanted) {
    const auto fields = zdx::hf::acars_fields({.label = label, .aircraft = "9M-MVL", .flight = "MH0173", .number = "M01A",
        .text = text, .mode = '2', .ack = 0x15, .block = '4', .tick = int64_t(1797788145) * 12000});
    for (auto [name, want] : wanted)
        if (value(fields, name) != want)
            throw std::runtime_error(std::string(label) + " " + name + ": \"" + value(fields, name) + "\" instead of \"" + want + "\"");
}
void fields(const Pcm& demo) {
    // Through the decoder, from the checked frame.
    const auto reports = decode(demo);
    const auto& f = reports.at(0).fields;
    require(value(f, "Type") == "Aircraft systems (H1)" && value(f, "Flight") == "ZZ1234" && value(f, "Aircraft") == "N12345" &&
            value(f, "Message no.") == "M01A" && value(f, "Block") == "4" && value(f, "Text") == "TEST POSITION 12.5 -34.5\nCONTACT TEST" &&
            value(f, "Received").empty(), "decoded frame has wrong fields");
    // Forms received on 24 December 2026 near Kuala Lumpur.
    expect("Q0", "", {{"Type", "Link test (Q0)"}, {"Text", "None"}, {"Received", "17:35:45 UTC"}, {"Replies to", "Nothing"},
                      {"Direction", "Aircraft to ground"}, {"Mode", "2 (any ground station)"}});
    expect("_\x7f", "", {{"Type", "Acknowledgement (_DEL)"}});
    expect("80", "3C01 POSWX 0173/24 VIDP/WMKK .9M-MVL\r\n/POS N003.675E101.535", {{"Type", "Airline-defined (80)"}, {"Report", "Position and weather"},
        {"From", "VIDP"}, {"To", "WMKK"}, {"Position", "3.675 N, 101.535 E"}});
    expect("20", "MVTEAA24122613030173-24VIDPWMKK1345", {{"From", "VIDP"}, {"To", "WMKK"}, {"Arrival est.", "13:45 UTC"}});
    expect("H1", "#M1BPRG/FNMAS1459/DTWMKK,32R,98,140345,3", {{"Type", "Aircraft systems, flight management computer (H1 M1)"},
        {"Report", "Flight progress"}, {"To", "WMKK"}, {"Runway", "32R"}, {"Arrival est.", "14:03:45 UTC"}});
    expect("16", "/P1 1318,N 4.772/E102.844, 37378, 96/P2", {{"Position", "4.772 N, 102.844 E"}});
    expect("2P", "FM5 WADD,OMAA,132231,1954, +3.097,+101.021", {{"Position", "3.097 N, 101.021 E"}});
    // Fixed layouts, and nothing invented from other text.
    expect("QF", "WMKK1305WSSS", {{"Type", "Took off (QF)"}, {"From", "WMKK"}, {"To", "WSSS"}, {"Took off", "13:05 UTC"}});
    expect("QF", "WMKK2905WSS", {{"From", "WMKK"}, {"To", ""}, {"Took off", ""}});
    expect("H1", "#M1BPOSN38334W081123,SOMTO", {{"Position", "38.557 N, 81.205 W"}});
    expect("10", "N95.000 E101.000 1345", {{"Position", ""}, {"Arrival est.", ""}});
    // Text as printed by libacars 2.2.3.
    const auto ads = zdx::hf::acars_app_fields("ADS-C message:\n Basic report:\n  Lat: 52.0401764\n  Lon: -19.8038864\n  Alt: 36004 ft\n"
        "  Time: 3273.125 sec past hour (:54:33.125)\n  NAV unit redundancy: OK\n Meteo data:\n  Wind speed: 43.5 kt\n");
    require(value(ads, "Position") == "52.040 N, 19.804 W" && value(ads, "Altitude") == "36004 ft" &&
            value(ads, "Time") == "54:33 past the hour" && value(ads, "Wind speed") == "43.5 kt" &&
            ads.front().label == "Basic report" && ads.size() == 6, "ADS-C fields");
    const auto pilot = zdx::hf::acars_app_fields("FANS-1/A CPDLC Message:\n CPDLC Uplink Message:\n  Header:\n   Msg ID: 2\n"
        "   Timestamp: 22:54:22\n  Message data:\n   AT [position] CONTACT [icaounitname] [frequency]\n    VHF: 123.900 MHz\n");
    require(value(pilot, "Sent") == "22:54:22" && value(pilot, "") == "AT [position] CONTACT [icaounitname] [frequency]" &&
            value(pilot, "VHF") == "123.900 MHz", "CPDLC fields");
    require(zdx::hf::acars_app_fields("ADS-C message:\n -- CRC check failed\n Basic report:\n  Lat: 3.3\n").empty(), "failed CRC shown");
}

// At most two wrong bits, each pointed at by parity or alone in the BCS.
void repairs() {
    const std::string intact = "Label H1 aircraft=N12345 flight=ZZ1234: TEST POSITION 12.5 -34.5 CONTACT TEST";
    const size_t text = mode + header.size() + 1 + 10, checksum = frame().size() - 3;
    auto damaged = [&](std::initializer_list<std::pair<size_t, unsigned>> flips) {
        auto bytes = frame();
        for (auto [at, bit] : flips) bytes.at(at) ^= uint8_t(1u << bit);
        return decode(modulate(bytes, {.tail = 100}));
    };
    auto fixed = [&](std::initializer_list<std::pair<size_t, unsigned>> flips, const char* bits, const char* why) {
        const auto reports = damaged(flips);
        require(reports.size() == 1 && reports[0].text == "Repaired: " + intact && value(reports[0].fields, "Repaired") == bits &&
                value(reports[0].fields, "Check").empty(), why);
    };
    for (unsigned bit = 0; bit < 8; ++bit) {
        fixed({{text + 3, bit}}, "1 wrong bit corrected", "one wrong text bit not repaired");
        fixed({{mode + 4, bit}}, "1 wrong bit corrected", "one wrong registration bit not repaired");
        fixed({{checksum, bit}}, "1 wrong bit corrected", "one wrong BCS bit not repaired");
        fixed({{text, bit}, {text + 30, 7 - bit}}, "2 wrong bits corrected", "two damaged characters not repaired");
        fixed({{text + 5, bit}, {checksum + 1, bit}}, "2 wrong bits corrected", "text and BCS bits not repaired");
    }
    require(damaged({{text, 1}, {text, 2}}).empty(), "two wrong bits in one character accepted");
    require(damaged({{text, 1}, {text + 1, 1}, {text + 2, 1}}).empty(), "three damaged characters accepted");
    require(damaged({{checksum, 1}, {checksum, 3}}).empty(), "two wrong BCS bits accepted");
    const auto clean = decode(modulate(frame()));
    require(clean.at(0).text == intact && value(clean[0].fields, "Repaired").empty() &&
            value(clean[0].fields, "Check") == "CRC and parity correct", "intact message marked as repaired");
    // One bit at a twentieth of the level: weak, but right.
    auto fade = modulate(frame(), {.offset = 0, .tail = 100});
    const size_t weak = 29 + (text + 8) * 40;
    for (size_t i = weak - 3; i < weak + 8; ++i) fade[i] = int16_t(fade[i] / 20);
    const auto faded = decode(fade);
    require(faded.size() == 1 && faded[0].text.ends_with(intact), "one weak bit lost the message");
}

void le(std::ostream& out, uint32_t value, unsigned n) {
    for (unsigned i = 0; i < n; ++i) out.put(char((value >> (8 * i)) & 0xff));
}

void wav(const char* path, const Pcm& pcm) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const uint32_t bytes = uint32_t(pcm.size() * 2);
    out.write("RIFF", 4); le(out, bytes + 36, 4);
    out.write("WAVEfmt ", 8); le(out, 16, 4); le(out, 1, 2); le(out, 1, 2);
    le(out, 12000, 4); le(out, 24000, 4); le(out, 2, 2); le(out, 16, 2);
    out.write("data", 4); le(out, bytes, 4);
    for (auto sample : pcm) le(out, uint16_t(sample), 2);
    out.close();
    require(bool(out), "failed to write WAV fixture");
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc <= 2, "usage: wide_acars [OUTPUT.wav]");
        const auto demo = modulate(frame());
        tests(demo);
        fields(demo);
        repairs();
        if (argc == 2) wav(argv[1], demo);
        std::cout << "ACARS waveform tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
