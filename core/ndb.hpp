#pragma once
#include "core/station.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zdx {
// Morse identification of a non-directional beacon (NDB) from 12 kHz audio,
// with the receiver tuned USB at the published carrier so the keyed 400 or
// 1020 Hz identification tone falls into audio.
struct BeaconId {
    int tone_hz = 0;        // 0: no steady tone stood out near 400 or 1020 Hz
    float tone_db = 0;      // tone peak above the surrounding audio
    std::string text;       // everything the Morse decoder produced
    std::string ident;      // a 1-4 character group decoded at least twice
    int repeats = 0;
};
// Single E/T groups are ignored: a long dash or noise burst decodes as one.
BeaconId identify_beacon(std::span<const int16_t> pcm);

struct Beacon {
    std::string ident, country, name;
    int hz = 0;
    double lat = 0, lon = 0;
};
struct BeaconMatch {
    const Beacon* beacon;
    std::optional<double> km; // from the receiver, when its location is known
};
// Reference list from tools/ndb_data.py. Matches are estimates for display,
// never navigation information: a listed beacon may have moved or closed.
class BeaconList {
public:
    static std::optional<BeaconList> load(const std::filesystem::path&);
    // Same ident within 1 kHz of the dial, nearest to the receiver first.
    std::vector<BeaconMatch> matches(std::string_view ident, int dial_hz, std::optional<Point> receiver,
                                     size_t limit = 3) const;
    size_t size() const { return beacons_.size(); }
    const std::string& source() const { return source_; }
private:
    std::vector<Beacon> beacons_;
    std::string source_;
};
}
