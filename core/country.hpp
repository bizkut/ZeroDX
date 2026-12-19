#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace zdx {
struct Country {
    std::string code, name; // ISO 3166-1 alpha-2 ("DE"), English short name ("Germany")
};

// Offline country lookup for receiver antenna coordinates. Loads
// assets/countries.bin built by tools/countries_data.py from Natural Earth
// admin-0 countries (public domain). Asset format, little-endian integers:
//
//   Line 1: "# ZeroDX countries v1 source=<geojson> natural_earth=<version>
//            commit=<sha> generated=<YYYY-MM-DD>\n" (single line)
//   uint32 country_count
//   country_count records sorted by English name:
//     uint8  code_len (2), code bytes (uppercase ASCII)
//     uint8  name_len, name bytes (UTF-8 English short name)
//     uint16 polygon_count (>= 1)
//     per polygon:
//       uint16 ring_count (>= 1; first ring exterior, rest holes)
//       per ring:
//         uint32 point_count (>= 4; last point repeats the first)
//         int32 first_lat_milli, first_lon_milli (degrees * 1000)
//         (point_count - 1) x (zigzag varint dlat_milli, dlon_milli)
//
// Coordinates are quantized to 0.001 degrees and rings simplified with
// Douglas-Peucker (0.01 degrees) when the asset is generated.
class CountryMap {
public:
    // Reads the asset written by tools/countries_data.py; nullopt if missing or
    // malformed (including truncated or trailing bytes).
    static std::optional<CountryMap> load(const std::filesystem::path&);
    // The country whose land contains the point; else the nearest country
    // border within 30 km (coastal antennas, piers, small islands); else
    // nullptr (open sea).
    const Country* at(double lat, double lon) const;
    // Every country in the map, sorted by name.
    const std::vector<Country>& countries() const { return countries_; }
    // By ISO code, nullptr if unknown.
    const Country* find(std::string_view code) const;

private:
    struct Pt { float lat, lon; };
    struct Ring { uint32_t first, count; }; // closure point included: p[count-1] == p[0]
    struct Poly {
        uint32_t first_ring, ring_count;
        uint16_t country;
        double min_lat, max_lat, min_lon, max_lon;
    };
    struct Segment { uint32_t a; uint16_t country; }; // points_[a] -> points_[a + 1]

    std::vector<Pt> points_;
    std::vector<Ring> rings_;
    std::vector<Poly> polys_;
    std::vector<Country> countries_;
    std::unordered_map<std::string, uint32_t> by_code_;
    // 1 degree x 1 degree cells over segments, for the 30 km border fallback.
    std::vector<Segment> segments_;
    std::vector<uint32_t> cell_offsets_, cell_segments_;
};
}
