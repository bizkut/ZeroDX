#pragma once
#include "core/discovery.hpp"
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zdx {
// Civil aviation AM voice band, original RF in Hz.
inline constexpr int air_low = 118'000'000, air_high = 137'000'000;

struct AirFrequency {
    std::string type, description; // as published, e.g. "TWR", "LUMPUR TWR 14R/32L"
    int published_hz = 0;           // the listed channel; an 8.33 kHz designator is not a carrier
    int carrier_hz = 0;             // the frequency to tune
};
struct Airport {
    std::string ident, iata, name;
    double lat = 0, lon = 0;
    std::vector<AirFrequency> frequencies; // ascending published_hz
};

// Carrier of a published channel. 25 kHz channels are their own carrier;
// 8.33 kHz designators x.xx5/x.x10/x.x15 map to block +0/+8.333/+16.667 kHz;
// a listing ending in 20 kHz is a truncated x.x25/x.x75 channel.
int air_carrier(int published_hz);
// Conservative reach of a ground station of this service, in km: aerodrome
// services (tower, ground, delivery, ATIS) are local, approach and area
// control reach further. An estimate, not a coverage prediction.
int air_range_km(std::string_view type);

class Airband {
public:
    // Reads the airband.tsv format written by tools/airband_data.py.
    static std::optional<Airband> load(const std::filesystem::path&);
    const std::vector<Airport>& airports() const { return airports_; }
    const std::string& source() const { return source_; }
    // Exact ICAO or IATA code first, then ICAO prefix, then name words.
    std::vector<int> search(std::string_view query, size_t limit = 50) const;
private:
    std::vector<Airport> airports_;
    std::string source_;
};

struct AirReceiver {
    Receiver receiver;
    std::optional<double> km; // unknown for receivers without a location
};
// Receivers that tune the frequency in AM, ordered local USB first, then by
// distance from the airport. Located receivers beyond the service's reach and
// public receivers without a location are excluded; your own receivers
// without a location are kept and marked unknown.
std::vector<AirReceiver> air_receivers(const Request&, const std::vector<Receiver>&, const Airport&,
                                       const AirFrequency&);
// Distance from the airport to the nearest located receiver that tunes the
// frequency, regardless of reach: to explain why none was chosen.
std::optional<double> air_nearest_km(const Request&, const std::vector<Receiver>&, const Airport&,
                                     const AirFrequency&);
}
