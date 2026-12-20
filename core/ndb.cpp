#include "core/ndb.hpp"
#include "core/cw/cw.hpp"
#include "core/types.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <fstream>
#include <map>
#include <initializer_list>
#include <numbers>
#include <optional>
#include <sstream>
#include <tuple>

namespace zdx {
namespace {
// Average power at f with a Goertzel filter per 1 s block (about 1 Hz wide),
// narrow enough to find a carrier keyed well below the audio noise.
double tone_power(std::span<const int16_t> pcm, double hz) {
    constexpr int block = sample_rate;
    const double k = 2 * std::cos(2 * std::numbers::pi * hz / sample_rate);
    double total = 0;
    int blocks = 0;
    for (size_t start = 0; start + block <= pcm.size(); start += block, ++blocks) {
        double s1 = 0, s2 = 0;
        for (int i = 0; i < block; ++i) {
            const double s0 = pcm[start + i] + k * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        total += s1 * s1 + s2 * s2 - k * s1 * s2;
    }
    return blocks ? total / blocks : 0;
}

// Strongest tone in [low, high] in 1 Hz steps, against the median of the
// 300-1500 Hz audio sampled every 25 Hz. Returns {Hz, dB}.
std::pair<int, float> strongest(std::span<const int16_t> pcm, int low, int high) {
    std::vector<double> floor;
    for (int hz = 300; hz <= 1500; hz += 25) floor.push_back(tone_power(pcm, hz));
    std::nth_element(floor.begin(), floor.begin() + floor.size() / 2, floor.end());
    const double median = std::max(floor[floor.size() / 2], 1e-9);
    int best = low;
    double peak = 0;
    for (int hz = low; hz <= high; ++hz)
        if (const double p = tone_power(pcm, hz); p > peak) { peak = p; best = hz; }
    return {best, float(10 * std::log10(std::max(peak, 1e-9) / median))};
}

// Beacons key slowly (about 5-10 wpm) at a known pitch. Read the keying from
// the tone level in 20 ms steps (40 ms average): marks are runs above a
// threshold with hysteresis between the noise floor and the tone level, blips
// and dropouts up to 40 ms are removed, and the dot length is learned from the
// marks themselves (two clusters, dashes at least twice as long). Gaps under
// 1.8 dots join elements, under 5 dots letters; longer gaps and steady tone
// over 1.5 s separate words. The live CW decoder estimates speed from every
// blip, so on a weak beacon (AW 382 kHz, 1022 Hz tone about 15 dB above the
// noise, 140 ms dots, 120 ms element gaps) it split every element into its own
// letter. Returns "" when the marks have only one length (EE, TT): those are
// left to the CW decoder. Returns nothing when the tone is not keyed at all:
// fewer than 4 marks under 1.5 s, or marks of irregular length (under 65%
// within 35% of a dot or dash length; a weak keyed AW in noise measured
// 0.79-0.88, a steady fading tone 0.50), as when a steady tone fades in and out
// and flutters at the threshold. The CW decoder read such fades as E/T groups
// and repeated a false "TE".
std::optional<std::string> read_keying(std::span<const int16_t> pcm, int tone_hz) {
    constexpr int block = sample_rate / 50;
    const size_t blocks = pcm.size() / block;
    if (blocks < 50) return std::string();
    std::vector<double> power(blocks);
    const double w = 2 * std::numbers::pi * tone_hz / sample_rate;
    for (size_t b = 0; b < blocks; ++b) {
        double re = 0, im = 0;
        for (int i = 0; i < block; ++i) {
            const double phase = w * double(b * block + size_t(i));
            re += pcm[b * block + size_t(i)] * std::cos(phase);
            im -= pcm[b * block + size_t(i)] * std::sin(phase);
        }
        power[b] = re * re + im * im;
    }
    std::vector<double> level(blocks);
    for (size_t b = 0; b < blocks; ++b)
        level[b] = 10 * std::log10(std::max((power[b] + power[b ? b - 1 : 0]) / 2, 1e-9));
    auto sorted = level;
    std::ranges::sort(sorted);
    const double noise = sorted[blocks / 5], top = sorted[blocks * 95 / 100];
    if (top - noise < 6) return std::string();
    const double on = noise + 0.55 * (top - noise), off = noise + 0.4 * (top - noise);
    struct Run { bool mark; int length; };
    std::vector<Run> runs;
    bool mark = false;
    for (double v : level) {
        mark = mark ? v > off : v > on;
        if (runs.empty() || runs.back().mark != mark) runs.push_back({mark, 0});
        ++runs.back().length;
    }
    // Merge neighbours of a removed run.
    const auto clean = [&runs](bool kind, int longest) {
        std::vector<Run> out;
        for (size_t i = 0; i < runs.size(); ++i) {
            const bool inner = i > 0 && i + 1 < runs.size();
            if (inner && runs[i].mark == kind && runs[i].length <= longest) {
                out.back().length += runs[i].length + runs[i + 1].length;
                ++i;
            } else if (!out.empty() && out.back().mark == runs[i].mark) out.back().length += runs[i].length;
            else out.push_back(runs[i]);
        }
        runs = std::move(out);
    };
    clean(false, 2);
    clean(true, 2);
    constexpr int steady = 75; // 1.5 s of tone is not a dash
    std::vector<double> marks;
    for (size_t i = 1; i + 1 < runs.size(); ++i)
        if (runs[i].mark && runs[i].length < steady) marks.push_back(std::log(runs[i].length));
    if (marks.size() < 4) return std::nullopt;
    // Keyed marks have one or two lengths; count those near one of them.
    const auto regular = [&marks](std::initializer_list<double> lengths) {
        const double near = std::log(1.35);
        const auto close = std::ranges::count_if(marks, [&](double m) {
            return std::ranges::any_of(lengths, [&](double l) { return std::abs(m - l) <= near; });
        });
        return double(close) >= 0.65 * double(marks.size());
    };
    // Two clusters of log lengths.
    double a = *std::ranges::min_element(marks), b = *std::ranges::max_element(marks);
    if (b - a < std::log(2.0)) {
        auto sorted_marks = marks;
        std::ranges::nth_element(sorted_marks, sorted_marks.begin() + long(sorted_marks.size() / 2));
        if (!regular({sorted_marks[sorted_marks.size() / 2]})) return std::nullopt;
        return std::string();
    }
    for (int iteration = 0; iteration < 10; ++iteration) {
        double sa = 0, sb = 0;
        int na = 0, nb = 0;
        for (double m : marks) (std::abs(m - a) <= std::abs(m - b) ? (sa += m, ++na) : (sb += m, ++nb));
        if (!na || !nb) return std::string();
        a = sa / na;
        b = sb / nb;
    }
    if (b - a < std::log(2.0)) return std::string();
    if (!regular({a, b})) return std::nullopt;
    const double dot = std::exp(a), split = std::exp((a + b) / 2);
    std::string text, symbol;
    const auto letter = [&] {
        if (symbol.empty()) return;
        const char c = morse_character(symbol);
        text += c ? c : '*';
        symbol.clear();
    };
    const auto word = [&] {
        letter();
        if (!text.empty() && text.back() != ' ') text += ' ';
    };
    for (size_t i = 1; i + 1 < runs.size(); ++i) {
        const auto& r = runs[i];
        if (r.mark) {
            if (r.length >= steady) word();
            else symbol += r.length < split ? '.' : '-';
        } else if (r.length >= 5 * dot) word();
        else if (r.length >= 1.8 * dot) letter();
    }
    word();
    while (!text.empty() && text.back() == ' ') text.pop_back();
    return text;
}

// The most repeated 1-4 character group in text, heard at least twice.
std::pair<std::string, int> repeated_ident(const std::string& text) {
    std::pair<std::string, int> out;
    std::map<std::string, int> groups;
    std::istringstream words(text);
    for (std::string word; words >> word;) {
        if (!std::ranges::all_of(word, [](unsigned char c) { return std::isalnum(c); })) continue;
        // IDs keyed back to back leave no word gap: "XYZXYZXYZ" is XYZ x3.
        // Use the shortest period that tiles the whole group, but never a
        // lone E or T (not IDs): "TT" is the beacon TT, "TTTT" is TT x2.
        size_t period = word.size();
        for (size_t p = 1; p <= 4 && p < word.size(); ++p)
            if (word.size() % p == 0 && word == word.substr(p) + word.substr(0, p) &&
                !(p == 1 && (word[0] == 'E' || word[0] == 'T'))) { period = p; break; }
        const auto id = word.substr(0, period);
        if (id.size() > 4 || id == "E" || id == "T") continue;
        groups[id] += int(word.size() / period);
    }
    for (const auto& [word, count] : groups)
        if (count >= 2 && (count > out.second || (count == out.second && word.size() > out.first.size())))
            out = {word, count};
    return out;
}
}

BeaconId identify_beacon(std::span<const int16_t> pcm) {
    BeaconId out;
    // Published NDB identification tones: 400 Hz or 1020 Hz, allowing some
    // transmitter and tuning tolerance.
    const auto low = strongest(pcm, 360, 440), high = strongest(pcm, 970, 1070);
    const auto& tone = high.second >= low.second ? high : low;
    constexpr float minimum_db = 10;
    if (tone.second < minimum_db) return out;
    out.tone_hz = tone.first;
    out.tone_db = tone.second;
    // The slow keying reader first; the CW decoder when it reads no ID, unless
    // the tone is not keyed at all.
    const auto keyed = read_keying(pcm, out.tone_hz);
    if (!keyed) return out;
    out.text = *keyed;
    std::tie(out.ident, out.repeats) = repeated_ident(out.text);
    if (out.ident.empty()) {
        CwDecoder decoder(out.tone_hz);
        out.text = decoder.push(pcm);
        out.text += decoder.finish();
        std::tie(out.ident, out.repeats) = repeated_ident(out.text);
    }
    return out;
}

std::optional<BeaconList> BeaconList::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return {};
    BeaconList list;
    std::string line;
    auto number = [](std::string_view text, auto& value) {
        auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        return error == std::errc{} && end == text.data() + text.size();
    };
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line[0] == '#') { if (list.source_.empty()) list.source_ = line.substr(std::min<size_t>(2, line.size())); continue; }
        std::vector<std::string_view> f;
        for (size_t start = 0;;) {
            const auto tab = line.find('\t', start);
            f.push_back(std::string_view(line).substr(start, tab - start));
            if (tab == line.npos) break;
            start = tab + 1;
        }
        Beacon b;
        if (f.size() != 6 || f[0].empty() || !number(f[1], b.hz) || !number(f[2], b.lat) || !number(f[3], b.lon))
            return {};
        b.ident = f[0];
        b.country = f[4];
        b.name = f[5];
        list.beacons_.push_back(std::move(b));
    }
    if (list.beacons_.empty()) return {};
    return list;
}

std::vector<BeaconMatch> BeaconList::matches(std::string_view ident, int dial_hz, std::optional<Point> receiver,
                                             size_t limit) const {
    std::vector<BeaconMatch> out;
    for (const auto& b : beacons_)
        if (b.ident == ident && std::abs(b.hz - dial_hz) <= 1000)
            out.push_back({&b, receiver ? std::optional(distance_km(*receiver, {b.lat, b.lon})) : std::nullopt});
    std::ranges::sort(out, {}, [](const BeaconMatch& m) { return m.km.value_or(0); });
    if (out.size() > limit) out.resize(limit);
    return out;
}
}
