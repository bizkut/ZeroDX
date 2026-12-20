#include "core/ndb.hpp"
#include "core/cw/cw.hpp"
#include "core/types.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <fstream>
#include <map>
#include <numbers>
#include <sstream>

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
    CwDecoder decoder(out.tone_hz);
    out.text = decoder.push(pcm);
    out.text += decoder.finish();
    std::map<std::string, int> groups;
    std::istringstream words(out.text);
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
        if (count >= 2 && (count > out.repeats || (count == out.repeats && word.size() > out.ident.size()))) {
            out.ident = word;
            out.repeats = count;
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
