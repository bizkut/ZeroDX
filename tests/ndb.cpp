#include "core/ndb.hpp"
#include "core/types.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace zdx;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

const std::map<char, std::string> morse{{'A', ".-"}, {'B', "-..."}, {'L', ".-.."}, {'O', "---"},
                                        {'X', "-..-"}, {'Y', "-.--"}, {'Z', "--.."}, {'T', "-"}, {'E', "."}, {'W', ".--"}, {'3', "...--"}};

// A keyed identification tone as heard in USB at the carrier: the ID sent
// `repeats` times at `wpm`, each followed by `dash_s` of steady tone (some
// beacons send a long dash) and silence until the next ID, in white noise.
std::vector<int16_t> beacon(const std::string& id, int tone, int repeats, double every_s, double dash_s = 0,
                            double wpm = 7, unsigned seed = 1) {
    const int unit = int(1.2 / wpm * sample_rate);
    std::vector<int16_t> pcm(size_t(every_s * repeats * sample_rate + 2 * sample_rate), 0);
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0, 700);
    for (auto& s : pcm) s = int16_t(std::lround(noise(rng)));
    auto key = [&](size_t start, size_t length) {
        for (size_t i = start; i < start + length && i < pcm.size(); ++i)
            pcm[i] = int16_t(std::clamp(pcm[i] + 6000 * std::sin(2 * std::numbers::pi * tone * double(i) / sample_rate), -32768.0, 32767.0));
    };
    for (int r = 0; r < repeats; ++r) {
        size_t at = size_t((0.5 + r * every_s) * sample_rate);
        for (char c : id) {
            for (char e : morse.at(c)) {
                const int length = e == '.' ? unit : 3 * unit;
                key(at, size_t(length));
                at += size_t(length + unit);
            }
            at += size_t(2 * unit);
        }
        if (dash_s > 0) key(at + size_t(3 * unit), size_t(dash_s * sample_rate));
    }
    return pcm;
}

// A weak beacon keyed with measured timings (ms) rather than ideal Morse:
// AW at 382 kHz near Seattle (Dec 2026) sent 140 ms dots, 380 ms dashes, 120 ms
// gaps inside a letter and 340 ms between letters, every 6 s, its 1022 Hz tone
// about 15 dB above the noise in 20 ms.
std::vector<int16_t> measured_beacon(const std::string& id, int tone, double amplitude, int repeats, double every_s,
                                     int dot_ms, int dash_ms, int element_ms, int letter_ms, unsigned seed) {
    std::vector<int16_t> pcm(size_t((every_s * repeats + 2) * sample_rate), 0);
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0, 700);
    for (auto& s : pcm) s = int16_t(std::lround(noise(rng)));
    const auto ms = [](int v) { return size_t(v) * sample_rate / 1000; };
    for (int r = 0; r < repeats; ++r) {
        size_t at = size_t((0.5 + r * every_s) * sample_rate);
        for (char c : id) {
            for (char e : morse.at(c)) {
                const size_t length = ms(e == '.' ? dot_ms : dash_ms);
                for (size_t i = at; i < at + length && i < pcm.size(); ++i)
                    pcm[i] = int16_t(std::clamp(pcm[i] + amplitude * std::sin(2 * std::numbers::pi * tone * double(i) / sample_rate),
                                                -32768.0, 32767.0));
                at += length + ms(element_ms);
            }
            at += ms(letter_ms - element_ms);
        }
    }
    return pcm;
}

void identification() {
    // The live CW decoder split this beacon's elements into separate letters
    // (E T T E ...); the slow keying reader reads it.
    for (unsigned seed : {11u, 12u, 13u}) {
        auto aw = identify_beacon(measured_beacon("AW", 1022, 250, 9, 6, 140, 380, 120, 340, seed));
        require(std::abs(aw.tone_hz - 1022) <= 4 && aw.ident == "AW" && aw.repeats >= 5,
                "weak slow beacon not read: [" + aw.text + "] -> " + aw.ident);
    }
    // A steady, unkeyed 1022 Hz tone fading slowly in noise (a carrier with
    // continuous modulation) has no keying: no ID.
    {
        std::vector<int16_t> steady(size_t(60 * sample_rate));
        std::mt19937 rng(21);
        std::normal_distribution<double> noise(0, 700);
        for (size_t i = 0; i < steady.size(); ++i) {
            const double t = double(i) / sample_rate, fade = 0.6 + 0.4 * std::sin(2 * std::numbers::pi * 0.15 * t);
            steady[i] = int16_t(std::clamp(noise(rng) + 400 * fade * std::sin(2 * std::numbers::pi * 1022 * t), -32768.0, 32767.0));
        }
        const auto s = identify_beacon(steady);
        require(s.tone_hz && s.ident.empty(), "steady fading tone produced an ID: [" + s.text + "] -> " + s.ident);
    }
    auto a = identify_beacon(beacon("XYZ", 1020, 3, 15));
    require(std::abs(a.tone_hz - 1020) <= 4 && a.ident == "XYZ" && a.repeats >= 2,
            "1020 Hz ID not identified: [" + a.text + "] -> " + a.ident);
    auto b = identify_beacon(beacon("AB", 400, 3, 15, 4.0, 7, 2));
    require(std::abs(b.tone_hz - 400) <= 4 && b.ident == "AB",
            "400 Hz ID with long dashes not identified: [" + b.text + "] -> " + b.ident);
    auto c = identify_beacon(beacon("LO3", 1020, 3, 12, 0, 10, 3));
    require(c.ident == "LO3", "alphanumeric ID: [" + c.text + "] -> " + c.ident);
    // IDs of only E and T exist (TT, TE, ET, EE in the list) and must stay readable.
    auto tt = identify_beacon(beacon("TT", 400, 3, 12));
    require(tt.ident == "TT" && tt.repeats == 3, "E/T-only ID: [" + tt.text + "] -> " + tt.ident);
    auto te = identify_beacon(beacon("TE", 400, 3, 12));
    require(te.ident == "TE", "E/T-only ID: [" + te.text + "] -> " + te.ident);
    // EE has one mark length only: at 7 wpm its dots read as dashes at about
    // 20 wpm (T T ...). That gives no ID, never a wrong one.
    auto ee = identify_beacon(beacon("EE", 400, 3, 12));
    require(ee.ident.empty(), "EE produced an ID: " + ee.ident);
    // Back to back with no word gap, TTTTTT is TT x3, not T x6.
    auto tt_tight = identify_beacon(beacon("TT", 400, 3, 1.8, 0, 12, 5));
    require(tt_tight.ident == "TT", "back-to-back E/T-only ID: [" + tt_tight.text + "] -> " + tt_tight.ident);
    // At 7 wpm XYZ lasts 7.2 s; every 7.8 s leaves no word gap between IDs.
    auto tight = identify_beacon(beacon("XYZ", 1020, 3, 7.8, 0, 7, 4));
    require(tight.ident == "XYZ" && tight.repeats == 3, "back-to-back IDs: [" + tight.text + "] -> " + tight.ident);
    auto once = identify_beacon(beacon("XYZ", 1020, 1, 50));
    require(once.tone_hz && once.ident.empty(), "an ID heard once was reported");
    std::vector<int16_t> quiet(size_t(40 * sample_rate));
    std::mt19937 rng(7);
    std::normal_distribution<double> noise(0, 700);
    for (auto& s : quiet) s = int16_t(std::lround(noise(rng)));
    auto none = identify_beacon(quiet);
    require(!none.tone_hz && none.ident.empty(), "noise produced a beacon tone or ID");
}

void reference(const fs::path& real) {
    const auto dir = fs::temp_directory_path() / "zdx-ndb-test";
    fs::create_directories(dir);
    std::ofstream(dir / "n.tsv") << "# Lab\nXYZ\t350000\t50.0\t0.0\tGB\tNear\nXYZ\t350500\t40.0\t0.0\tES\tFar\n"
                                    "XYZ\t352000\t50.0\t1.0\tFR\tOther frequency\nABC\t350000\t50.0\t0.0\tGB\tOther ident\n";
    auto list = BeaconList::load(dir / "n.tsv");
    require(list && list->size() == 4 && list->source() == "Lab", "fixture load");
    auto m = list->matches("XYZ", 350000, Point{51.0, 0.0});
    require(m.size() == 2 && m[0].beacon->name == "Near" && m[1].beacon->name == "Far" && m[0].km && *m[0].km < 120,
            "matches must share ident, lie within 1 kHz and sort by distance");
    require(!list->matches("XYZ", 350000, std::nullopt).front().km, "distance without a receiver location");
    fs::remove_all(dir);
    auto all = BeaconList::load(real);
    require(all && all->size() > 6000, "packaged beacon list missing");
}
}

int main() try {
    identification();
    reference(ZDX_NDB_DATA);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
