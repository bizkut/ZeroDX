#pragma once
#include "core/types.hpp"
#include <optional>
#include <string_view>

namespace zdx {
struct Point { double lat, lon; };
struct Station {
    std::string call, grid, country;
};
// Reported transmitter only. Never infer a position from a callsign prefix.
Station station(Mode mode, std::string_view text);
std::string country_of(std::string_view call);
// True when free text contains an amateur callsign with a known prefix, the
// evidence that decoded RTTY/PSK/CW text is a station and not noise.
bool mentions_callsign(std::string_view text);
std::optional<Point> maidenhead(std::string_view grid);
double distance_km(Point from, Point to);
// Region 0 means unknown (union); 1..3 are the ITU regions. Zero outside amateur bands.
int band_meters(int hz, int region = 0);
}
