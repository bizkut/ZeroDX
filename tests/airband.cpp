#include "core/airband.hpp"
#include "core/listen.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace zdx;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

Receiver spy(std::string id, std::string device, double lat, double lon, int64_t low, int64_t high) {
    Receiver r;
    r.source = Source::Spy;
    r.id = id; r.host = id; r.device = std::move(device);
    r.public_directory = true; r.idle = true; r.capacity = 1; r.can_control = true; r.bandwidth = 2000000;
    r.low = low; r.high = high; r.lat = lat; r.lon = lon;
    return r;
}

void carriers() {
    require(air_carrier(118100000) == 118100000, "25 kHz channel moved");
    require(air_carrier(132005000) == 132000000, "8.33 designator .005");
    require(air_carrier(132010000) == 132008333, "8.33 designator .010");
    require(air_carrier(132015000) == 132016667, "8.33 designator .015");
    require(air_carrier(132040000) == 132041667, "8.33 designator .040");
    require(air_carrier(118120000) == 118125000, "truncated 118.12 is 118.125");
    require(air_range_km("TWR") < air_range_km("APP") && air_range_km("APP") < air_range_km("CTR"), "service reach order");
}

void tuning() {
    require(Tuning{Demod::AM, 121500000, 4000}.valid(), "airband AM rejected");
    require(!Tuning{Demod::USB, 121500000, 2400}.valid(), "airband USB accepted");
    require(!Tuning{Demod::AM, 50000000, 4000}.valid(), "50 MHz AM accepted");
    auto hfplus = spy("hf", "AirspyHF+", 0, 0, 0, 1700000000);
    require(tunable(hfplus, 118000000, 137000000) && tunable(hfplus, 7000000, 7010000), "HF+ ranges");
    require(!tunable(hfplus, 50000000, 50010000) && !tunable(hfplus, 300000000, 300010000), "HF+ gap or top accepted");
}

void data(const fs::path& real) {
    const auto dir = fs::temp_directory_path() / "zdx-airband-test";
    fs::create_directories(dir);
    std::ofstream(dir / "a.tsv") << "# Lab\nA\tWMKK\tKUL\t2.7456\t101.7100\tKuala Lumpur International Airport\n"
                                    "F\tTWR\t118500000\tLUMPUR TWR\nF\tA/D\t119450000\tLUMPUR APP\n"
                                    "A\tWMSA\tSZB\t3.1306\t101.5490\tSultan Abdul Aziz Shah Airport\nF\tTWR\t118600000\tSUBANG TWR\n"
                                    "A\tXXXX\t\t0\t0\tEmpty\n";
    auto db = Airband::load(dir / "a.tsv");
    require(db && db->airports().size() == 2 && db->source() == "Lab", "fixture load or empty airport kept");
    require(db->search("wmkk") == std::vector<int>{0} && db->search("KUL") == std::vector<int>{0}, "code search");
    require(db->search("WM").size() == 2 && db->search("lumpur") == std::vector<int>{0}, "prefix or name search");
    std::ofstream(dir / "bad.tsv") << "A\tWMKK\tKUL\t2.7\t101.7\tX\nF\tTWR\t50313000\tWRONG BAND\n";
    require(!Airband::load(dir / "bad.tsv"), "accepted a frequency outside the airband");
    fs::remove_all(dir);

    auto all = Airband::load(real);
    require(all && all->airports().size() > 10000, "packaged airport data missing or small");
    const auto& kk = all->airports()[all->search("WMKK").front()];
    require(kk.ident == "WMKK" && kk.frequencies.size() >= 5, "WMKK frequencies");
}

void receivers() {
    const Airport kk{"WMKK", "KUL", "Kuala Lumpur", 2.7456, 101.71,
                     {{"TWR", "TWR", 118500000, 118500000}, {"A/D", "APP", 119450000, 119450000}}};
    std::vector<Receiver> rx{
        spy("near-hf+", "AirspyHF+", 2.9, 101.7, 0, 1700000000),   // ~17 km
        spy("mid-rtl", "RTL-SDR", 3.9, 101.7, 24000000, 1800000000),  // ~130 km
        spy("far", "AirspyOne", -6.2, 106.8, 24000000, 1800000000),   // ~1,140 km
        spy("unlocated", "RTL-SDR", 0, 0, 24000000, 1800000000),
        spy("busy", "RTL-SDR", 2.8, 101.7, 24000000, 1800000000),
    };
    rx[3].lat.reset(); rx[3].lon.reset();
    rx[4].idle = false;
    Receiver kiwi; kiwi.id = "kiwi"; kiwi.host = "kiwi"; kiwi.lat = 2.75; kiwi.lon = 101.7; // HF only
    rx.push_back(kiwi);
    Receiver usb; usb.source = Source::Usb; usb.id = "usb"; usb.host = "0"; usb.low = 24000000; usb.high = 1766000000;
    usb.hf_verified = false;
    rx.push_back(usb);
    Request req;
    auto ids = [&](const AirFrequency& f) {
        std::vector<std::string> out;
        for (const auto& r : air_receivers(req, rx, kk, f)) out.push_back(r.receiver.id);
        return out;
    };
    require(ids(kk.frequencies[0]) == std::vector<std::string>{"usb", "near-hf+"}, "tower: local first, then nearest in reach");
    require(ids(kk.frequencies[1]) == std::vector<std::string>{"usb", "near-hf+", "mid-rtl"}, "approach reach");
    rx.erase(rx.begin(), rx.begin() + 2);
    rx.pop_back();
    require(ids(kk.frequencies[0]).empty(), "an out-of-reach receiver was offered");
    const auto nearest = air_nearest_km(req, rx, kk, kk.frequencies[0]);
    require(nearest && *nearest > 1000 && *nearest < 1300, "nearest distance for the explanation");
}
}

int main() try {
    carriers();
    tuning();
    data(ZDX_AIRBAND_DATA);
    receivers();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
