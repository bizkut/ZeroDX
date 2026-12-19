#include "core/country.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

using namespace zdx;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

void sites(const CountryMap& map) {
    struct Probe { double lat, lon; const char* code; const char* what; };
    const std::vector<Probe> probes{
        {-38.152, 176.071, "NZ", "Rotorua"},
        {49.255, 6.558, "FR", "Brettnach"},
        {48.858, 2.339, "FR", "Paris"},
        {64.875, 25.479, "FI", "Liminka"},
        {50.45, 30.52, "UA", "Kyiv"},
        {-33.89, 151.05, "AU", "Sydney suburb"},
        {40.64, 22.94, "GR", "Thessaloniki"},
        {50.526, 6.441, "DE", "Eifel"},
        {52.63, 1.29, "GB", "Norwich"},
        {55.73, -4.86, "GB", "Ayrshire coast"},
        {39.05, -104.81, "US", "Colorado Springs"},
        {47.5596, 7.5886, "CH", "Basel"},
        {47.5933, 7.6206, "DE", "Weil am Rhein"},
        {48.5734, 7.7521, "FR", "Strasbourg"},
        {48.5728, 7.8156, "DE", "Kehl"},
        {1.29, 103.85, "SG", "Singapore"},
        {35.899, 14.514, "MT", "Valletta"},
        {21.31, -157.86, "US", "Honolulu"},
        {51.2397, 2.9123, "BE", "Oostende pier offshore"},
        {30.0, -40.0, nullptr, "mid-Atlantic"},
        {0.0, 0.0, nullptr, "Gulf of Guinea"},
    };
    for (const auto& p : probes) {
        const Country* c = map.at(p.lat, p.lon);
        if (p.code) {
            require(c && c->code == p.code,
                    std::string(p.what) + ": expected " + p.code + ", got " +
                        (c ? c->code : std::string("none")));
        } else {
            require(!c, std::string(p.what) + ": expected open sea, got " +
                            (c ? c->code : std::string("none")));
        }
    }
    const Country* eifel = map.at(50.526, 6.441);
    require(eifel == map.find("DE"), "at() and find() do not share country storage");
    require(eifel && eifel->name == "Germany", "DE name");
}

void catalog(const CountryMap& map) {
    require(map.find("DE") && map.find("DE")->name == "Germany", "find DE");
    require(map.find("XX") == nullptr && map.find("") == nullptr, "unknown code");
    const auto& all = map.countries();
    require(all.size() >= 200, "fewer than 200 countries");
    std::unordered_set<std::string> codes;
    for (size_t i = 0; i < all.size(); ++i) {
        require(codes.insert(all[i].code).second, "duplicate code " + all[i].code);
        require(all[i].code.size() == 2 && all[i].name.size() > 0, "bad country record");
        if (i) require(all[i - 1].name <= all[i].name, "countries not sorted by name");
    }
}

void files(const fs::path& real) {
    const auto dir = fs::temp_directory_path() / "zdx-country-test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    require(!CountryMap::load(dir / "missing.bin"), "loaded a missing file");

    std::ifstream src(real, std::ios::binary);
    require(bool(src), "cannot open packaged asset");
    const std::string bytes((std::istreambuf_iterator<char>(src)), std::istreambuf_iterator<char>());
    require(bytes.size() > 64, "packaged asset too small");
    std::ofstream(dir / "truncated.bin", std::ios::binary)
        << std::string_view(bytes).substr(0, bytes.size() / 2);
    require(!CountryMap::load(dir / "truncated.bin"), "loaded a truncated file");
    std::ofstream(dir / "garbage.bin", std::ios::binary) << "not a country map\n";
    require(!CountryMap::load(dir / "garbage.bin"), "loaded a garbage file");
    fs::remove_all(dir);
}
}

int main() try {
    auto map = CountryMap::load(ZDX_COUNTRIES_DATA);
    require(map.has_value(), "packaged countries asset failed to load");
    sites(*map);
    catalog(*map);
    files(ZDX_COUNTRIES_DATA);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
