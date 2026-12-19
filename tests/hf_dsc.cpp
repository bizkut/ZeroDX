#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
using namespace zdx::hf;

// Explicit transmission orders from M.493-16 Fig. A1-1(b), with independently
// calculated ECCs. The fixture does not call any decoder helper.
constexpr std::array distress_words{
    125, 111, 125, 110, 125, 109, 125, 108, 125, 107, 125, 106, 112, 105, 112, 104,
    36, 112, 61, 112, 23, 36, 45, 61, 60, 23, 101, 45, 14, 60, 73, 101,
    1, 14, 22, 73, 30, 1, 18, 22, 42, 30, 109, 18, 127, 42, 110, 109,
    127, 127, 127, 110
};
constexpr std::array routine_words{
    125, 111, 125, 110, 125, 109, 125, 108, 125, 107, 125, 106, 120, 105, 120, 104,
    0, 120, 36, 120, 69, 0, 99, 36, 90, 69, 100, 99, 36, 90, 61, 100,
    23, 36, 45, 61, 60, 23, 109, 45, 126, 60, 8, 109, 29, 126, 10, 8,
    126, 29, 126, 10, 126, 126, 117, 126, 92, 126, 117, 117, 117, 92
};
constexpr std::array group_words{
    125, 111, 125, 110, 125, 109, 125, 108, 125, 107, 125, 106, 114, 105, 114, 104,
    3, 114, 66, 114, 12, 3, 34, 66, 50, 12, 100, 34, 36, 50, 61, 100,
    23, 36, 45, 61, 60, 23, 109, 45, 126, 60, 8, 109, 29, 126, 10, 8,
    126, 29, 126, 10, 126, 126, 127, 126, 89, 126, 127, 127, 127, 89
};
constexpr std::array position_ack_words{
    125, 111, 125, 110, 125, 109, 125, 108, 125, 107, 125, 106, 120, 105, 120, 104,
    0, 120, 36, 120, 69, 0, 99, 36, 90, 69, 108, 99, 36, 90, 61, 108,
    23, 36, 45, 61, 60, 23, 121, 45, 126, 60, 21, 121, 23, 126, 40, 21,
    89, 23, 1, 40, 126, 89, 0, 1, 8, 126, 122, 0, 42, 8, 122, 122, 122, 42
};
constexpr std::array long_frequency_words{
    125, 111, 125, 110, 125, 109, 125, 108, 125, 107, 125, 106, 120, 105, 120, 104,
    0, 120, 36, 120, 69, 0, 99, 36, 90, 69, 100, 99, 36, 90, 61, 100,
    23, 36, 45, 61, 60, 23, 115, 45, 126, 60, 40, 115, 83, 126, 12, 40,
    31, 83, 126, 12, 126, 31, 126, 126, 126, 126, 122, 126, 68, 126, 122, 122, 122, 68
};
constexpr std::string_view distress_text = "Distress MMSI 366123456: flooding";
constexpr std::string_view routine_text = "Routine individual MMSI 366123456 to 003669999 (request)";
constexpr int64_t origin = 123456789;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string wire_bits(std::span<const int> words, int dots) {
    constexpr std::array<std::string_view, 8> check{"000", "001", "010", "011", "100", "101", "110", "111"};
    std::string bits;
    for (int i = 0; i < dots; ++i) bits += i % 2 ? '1' : '0';
    for (int value : words) {
        const auto first = bits.size();
        for (int place = 1; place < 128; place *= 2) bits += (value & place) ? '1' : '0';
        const auto zeros = std::count(bits.begin() + static_cast<std::ptrdiff_t>(first), bits.end(), '0');
        bits += check[static_cast<size_t>(zeros)];
    }
    return bits;
}

void flip_check(std::string& bits, size_t slot, size_t dots) {
    auto& c = bits[dots + slot * 10 + 9];
    c = c == '0' ? '1' : '0';
}

// Vary both the oscillator phase and the sample offset of the first bit; use
// a sample-clock skew and deterministic additive noise on the routine reference.
std::vector<int16_t> waveform(std::string_view bits, int center = 1700, bool reverse = false,
                              int prefix = 263, double samples_per_bit = 120, int noise = 0) {
    std::vector<int16_t> pcm(static_cast<size_t>(prefix));
    double phase = 1.17;
    uint32_t seed = 0x46ae7359;
    int samples = 0;
    for (size_t i = 0; i < bits.size(); ++i) {
        const bool high = (bits[i] == '0') != reverse;
        const double step = (center + (high ? 85 : -85)) * (2 * std::numbers::pi / 12000);
        const int limit = static_cast<int>(std::lround((i + 1) * samples_per_bit));
        for (; samples < limit; ++samples) {
            seed = seed * 1664525 + 1013904223;
            const int interference = (static_cast<int>(seed >> 16) - 32768) * noise / 32768;
            pcm.push_back(static_cast<int16_t>(std::lround(9000 * std::sin(phase)) + interference));
            phase += step;
            if (phase >= 2 * std::numbers::pi) phase -= 2 * std::numbers::pi;
        }
    }
    return pcm;
}

struct Results {
    std::vector<Report> reports;
    std::vector<std::string> status;
};

Results decode(std::span<const int16_t> pcm, Config config = {}) {
    Results result;
    Sink sink;
    sink.text = [](int64_t, std::string_view) { throw std::runtime_error("unexpected DSC text callback"); };
    sink.report = [&](Report report) { result.reports.push_back(std::move(report)); };
    sink.status = [&](std::string_view s) { result.status.emplace_back(s); };
    config.kind = Kind::Dsc;
    auto decoder = dsc(config, std::move(sink));
    for (size_t i = 0; i < pcm.size();) {
        const size_t size = std::min(1 + i % 773, pcm.size() - i);
        decoder->push(origin + static_cast<int64_t>(i), pcm.subspan(i, size));
        i += size;
    }
    decoder->finish();
    return result;
}

const Report& single(const Results& result, std::string_view text) {
    require(result.reports.size() == 1, "valid call must report exactly once");
    require(result.status.empty(), "valid call must not have a malformed status");
    require(result.reports[0].protocol == "DSC" && result.reports[0].text == text, "unexpected DSC report");
    return result.reports[0];
}

void rejected(std::string_view bits, const char* message) {
    const auto result = decode(waveform(bits));
    require(result.reports.empty(), message);
    require(!result.status.empty(), "recognized corrupt or incomplete call must have status");
}

// Modify both copies and regenerate ECC for a well-formed wire frame with
// different field values; layout is explicit for the two known fixtures.
void set_body(std::span<int> air, size_t payload_index, int value) {
    const size_t dx = 16 + payload_index * 2;
    const int change = air[dx] ^ value;
    air[dx] = air[dx + 5] = value;
    air[air.size() - 6] ^= change;
    air.back() ^= change;
}

void save_wav(const char* path, std::span<const int16_t> pcm) {
    std::ofstream file(path, std::ios::binary);
    const auto write = [&](uint32_t n, int count) {
        for (int i = 0; i < count; ++i) {
            file.put(static_cast<char>(n & 255));
            n >>= 8;
        }
    };
    const auto bytes = static_cast<uint32_t>(2 * pcm.size());
    file << "RIFF";
    write(36 + bytes, 4);
    file << "WAVEfmt ";
    write(16, 4); // PCM header size
    write(1, 2); // PCM
    write(1, 2); // mono
    write(12000, 4);
    write(24000, 4);
    write(2, 2);
    write(16, 2);
    file << "data";
    write(bytes, 4);
    for (int16_t sample : pcm) write(static_cast<uint16_t>(sample), 2);
    file.close();
    require(static_cast<bool>(file), "writing DSC test WAV failed");
}

void run(const char* wav_path) {
    const auto distress_bits = wire_bits(distress_words, 200);
    const auto distress_pcm = waveform(distress_bits);
    // V ID tells a DSC call from SITOR-B on the same 100 Bd 170 Hz FSK.
    {
        const auto id = zdx::hf::identify_data(waveform(distress_bits, 1500), 0, 1500, 8414500);
        if (id.mode != zdx::Mode::DSC || std::abs(id.tone_hz - 1500) > 6)
            throw std::runtime_error("V ID missed the DSC call: " + id.reason);
    }
    const auto result = decode(distress_pcm);
    const auto& first = single(result, distress_text);
    require(first.position && first.position->id == "366123456" && first.position->lat == 47.5 &&
            first.position->lon == -122.5, "explicit protected distress position decoded incorrectly");
    require(std::abs(first.tick - (origin + 263 + 200 * 120)) < 24, "wrong absolute DSC phasing tick");

    const auto routine_bits = wire_bits(routine_words, 20);
    const auto routine_pcm = waveform(routine_bits, 1811, true, 217, 119.8, 1600);
    Config reverse;
    reverse.tone = 1800;
    reverse.reverse = true;
    require(!single(decode(routine_pcm, reverse), routine_text).position, "working frequency is not a position");
    reverse.reverse = false;
    require(decode(routine_pcm, reverse).reports.empty(), "wrong RF polarity accepted");
    require(!single(decode(waveform(wire_bits(group_words, 200))),
                    "Routine group MMSI 366123456 to 036612345").position, "routine group frequency became a fix");
    require(!single(decode(waveform(wire_bits(long_frequency_words, 20))),
                    "Routine individual MMSI 366123456 to 003669999 (acknowledgement)").position,
            "seven-digit frequencies became a fix");

    constexpr std::string_view ack_text = "Urgency position acknowledgement MMSI 366123456 to 003669999";
    const auto ack = decode(waveform(wire_bits(position_ack_words, 20)));
    const auto& ack_fix = single(ack, ack_text).position;
    require(ack_fix && std::abs(ack_fix->lat + (12 + 34.0 / 60)) < 1e-6 &&
            std::abs(ack_fix->lon - (89 + 1.0 / 60)) < 1e-6, "position acknowledgement fix incorrect");
    auto denied = position_ack_words;
    for (size_t i = 13; i < 18; ++i) set_body(denied, i, 126);
    set_body(denied, 19, 88);
    set_body(denied, 20, 88);
    require(!single(decode(waveform(wire_bits(denied, 20))), ack_text).position, "position denial reported a fix");

    auto changed = routine_words;
    constexpr std::array position_pairs{55, 34, 53, 1, 22, 30}; // SW 45°30' 122°30'
    for (size_t i = 0; i < position_pairs.size(); ++i) set_body(changed, 13 + i, position_pairs[i]);
    auto calls = decode(waveform(wire_bits(changed, 200)));
    const auto& position = single(calls, routine_text).position;
    require(position && position->lat == -45.5 && position->lon == -122.5,
            "routine Pos2 format failed to recover explicit coordinates");
    set_body(changed, 17, 80);
    rejected(wire_bits(changed, 200), "out-of-range routine position accepted");
    changed = routine_words;
    set_body(changed, 4, 91);
    rejected(wire_bits(changed, 20), "nonzero MMSI padding accepted");

    auto altered = distress_words;
    for (size_t i = 6; i < 11; ++i) set_body(altered, i, 99);
    set_body(altered, 11, 88);
    set_body(altered, 12, 88);
    require(!single(decode(waveform(wire_bits(altered, 200))), distress_text).position,
            "unavailable distress coordinates produced a fix");
    for (const auto& invalid : std::array{std::array{6, 44}, std::array{7, 96}, std::array{9, 90},
                                          std::array{10, 60}, std::array{11, 24}}) {
        altered = distress_words;
        set_body(altered, static_cast<size_t>(invalid[0]), invalid[1]);
        rejected(wire_bits(altered, 200), "out-of-range distress coordinate or UTC accepted");
    }

    auto damaged = distress_bits;
    for (const size_t slot : {0, 2, 3, 4, 6, 8, 9, 10, 11, 13, 15, 12, 16, 46, 48})
        flip_check(damaged, slot, 200);
    require(single(decode(waveform(damaged)), distress_text).position.has_value(),
            "DSC diversity or nonconsecutive RX phasing recovery failed");
    flip_check(damaged, 21, 200);
    rejected(damaged, "uncorrectable symbol erasure accepted");
    damaged = distress_bits;
    for (const size_t slot : {0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15})
        flip_check(damaged, slot, 200);
    require(decode(waveform(damaged)).reports.empty(), "insufficient phasing accepted");
    require(decode(waveform(wire_bits(distress_words, 0))).reports.empty(), "missing dot pattern accepted");
    damaged = distress_bits;
    for (const size_t slot : {12, 14, 17}) flip_check(damaged, slot, 200);
    rejected(damaged, "single distress format specifier accepted");

    altered = distress_words;
    altered[21] = 22;
    rejected(wire_bits(altered, 200), "conflicting valid DX/RX symbols accepted");
    altered = distress_words;
    altered[46] = altered[51] = 111;
    rejected(wire_bits(altered, 200), "invalid ECC accepted");
    altered = distress_words;
    altered[49] = 117;
    rejected(wire_bits(altered, 200), "conflicting EOS symbols accepted");
    rejected(distress_bits.substr(0, distress_bits.size() - 10), "truncated closing sequence accepted");
    auto silent_tail = waveform(distress_bits.substr(0, distress_bits.size() - 10));
    silent_tail.resize(silent_tail.size() + 2400);
    require(decode(silent_tail).reports.empty(), "padding with silence repaired a truncated sequence");

    auto repeats = distress_pcm;
    repeats.insert(repeats.end(), distress_pcm.begin(), distress_pcm.end());
    repeats.resize(repeats.size() + 16 * 12000);
    repeats.insert(repeats.end(), distress_pcm.begin(), distress_pcm.end());
    calls = decode(repeats);
    require(calls.reports.size() == 2 && calls.reports.back().tick - calls.reports.front().tick > 15 * 12000,
            "identical calls were not deduplicated within, and only within, the repeat window");
    auto consecutive = waveform(distress_bits + distress_bits, 1700, false, 23);
    single(decode(consecutive), distress_text);
    changed = routine_words;
    set_body(changed, 14, 30);
    calls = decode(waveform(routine_bits + wire_bits(changed, 20)));
    require(calls.reports.size() == 2 && calls.reports[0].text == calls.reports[1].text,
            "distinct DSC calls with the same display text were deduplicated");

    if (wav_path) save_wav(wav_path, distress_pcm);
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
