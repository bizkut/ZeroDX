#include "core/airband.hpp"
#include "core/listen.hpp"
#include "core/station.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <tuple>

namespace zdx {
namespace {
std::vector<std::string_view> split(std::string_view line) {
    std::vector<std::string_view> out;
    for (size_t start = 0;;) {
        const auto tab = line.find('\t', start);
        out.push_back(line.substr(start, tab - start));
        if (tab == line.npos) return out;
        start = tab + 1;
    }
}
template <typename T> bool number(std::string_view text, T& value) {
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}
std::string upper(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = char(std::toupper(static_cast<unsigned char>(c)));
    return out;
}
bool starts(std::string_view type, std::initializer_list<std::string_view> prefixes) {
    return std::ranges::any_of(prefixes, [&](auto p) { return type.starts_with(p); });
}
Tuning tuning(const AirFrequency& f) { return {Demod::AM, f.carrier_hz, 4000}; }
}

int air_carrier(int hz) {
    switch (hz % 25000) {
    case 5000: return hz - 5000;
    case 10000: return hz - 10000 + 8333;
    case 15000: return hz - 15000 + 16667;
    case 20000: return hz + 5000;
    default: return hz;
    }
}

int air_range_km(std::string_view type) {
    const auto t = upper(type);
    if (starts(t, {"TWR", "GND", "DEL", "CLD", "CLNC", "ATIS", "AFIS", "UNIC", "CTAF", "RMP", "APRON", "MULT", "AWOS", "ASOS"}))
        return 80;
    if (starts(t, {"APP", "DEP", "A/D", "RDR", "RADAR", "TMA", "ARR"})) return 200;
    if (starts(t, {"CTR", "CNTR", "ACC", "FIS", "INFO", "AREA"})) return 300;
    return 150;
}

std::optional<Airband> Airband::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return {};
    Airband db;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line[0] == '#') { if (db.source_.empty()) db.source_ = line.substr(std::min<size_t>(2, line.size())); continue; }
        const auto f = split(line);
        if (f[0] == "A" && f.size() == 6) {
            Airport a{std::string(f[1]), std::string(f[2]), std::string(f[5])};
            if (!number(f[3], a.lat) || !number(f[4], a.lon) || a.ident.empty()) return {};
            db.airports_.push_back(std::move(a));
        } else if (f[0] == "F" && f.size() == 4 && !db.airports_.empty()) {
            AirFrequency freq{std::string(f[1]), std::string(f[3])};
            if (!number(f[2], freq.published_hz) || freq.published_hz < air_low || freq.published_hz > air_high) return {};
            freq.carrier_hz = air_carrier(freq.published_hz);
            db.airports_.back().frequencies.push_back(std::move(freq));
        } else return {};
    }
    std::erase_if(db.airports_, [](const Airport& a) { return a.frequencies.empty(); });
    if (db.airports_.empty()) return {};
    return db;
}

std::vector<int> Airband::search(std::string_view query, size_t limit) const {
    const auto q = upper(query);
    std::vector<std::tuple<int, int>> hits; // rank, index
    if (q.empty()) return {};
    for (int i = 0; i < int(airports_.size()); ++i) {
        const auto& a = airports_[i];
        int rank;
        if (a.ident == q || a.iata == q) rank = 0;
        else if (a.ident.starts_with(q)) rank = 1;
        else if (upper(a.name).find(q) != std::string::npos) rank = 2;
        else continue;
        hits.emplace_back(rank, i);
    }
    std::ranges::stable_sort(hits);
    std::vector<int> out;
    for (auto [rank, index] : hits) {
        if (out.size() == limit) break;
        out.push_back(index);
    }
    return out;
}

std::vector<AirReceiver> air_receivers(const Request& req, const std::vector<Receiver>& receivers,
                                       const Airport& airport, const AirFrequency& freq) {
    std::vector<AirReceiver> out;
    const Point at{airport.lat, airport.lon};
    const int reach = air_range_km(freq.type);
    for (auto& r : listen_receivers(req, receivers, tuning(freq))) {
        std::optional<double> km;
        if (r.lat && r.lon) km = distance_km(at, {*r.lat, *r.lon});
        if (km ? *km > reach : r.public_directory) continue; // a public receiver must be located
        out.push_back({std::move(r), km});
    }
    std::ranges::stable_sort(out, {}, [](const AirReceiver& a) {
        return std::tuple{a.receiver.source != Source::Usb, !a.km.has_value(), a.km.value_or(0)};
    });
    return out;
}

std::optional<double> air_nearest_km(const Request& req, const std::vector<Receiver>& receivers,
                                     const Airport& airport, const AirFrequency& freq) {
    std::optional<double> best;
    for (const auto& r : listen_receivers(req, receivers, tuning(freq)))
        if (r.lat && r.lon) {
            const double km = distance_km({airport.lat, airport.lon}, {*r.lat, *r.lon});
            if (!best || km < *best) best = km;
        }
    return best;
}
}
