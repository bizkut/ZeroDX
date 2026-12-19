#include "core/listen_bands.hpp"
#include "core/scan.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace zdx {
namespace {

// SW broadcast meter bands follow the ITU HF broadcasting allocations:
// https://www.itu.int/en/ITU-R/terrestrial/broadcast/Pages/Bands.aspx
// 5 kHz AM raster. MW grids are anchored at 531 kHz (9 kHz) and 530 kHz
// (10 kHz) and both end at 1710 kHz. Amateur ranges are the US phone segments
// from the ARRL band plan: https://www.arrl.org/band-plan
// CB US/CEPT uses the FCC 40-channel table (47 CFR 95.963,
// https://www.ecfr.gov/current/title-47/section-95.963): channels 23/24/25
// are 27.255/27.235/27.245 MHz, so channel order is irregular in RF.
// CEPT uses the same 40 frequencies (DARC table,
// https://dl6dj.darc.de/CB-Kanal-Freq.pdf). UK 27/81 is the linear 40-channel
// 10 kHz plan from Ofcom IR 2027:
// https://www.ofcom.org.uk/siteassets/resources/documents/spectrum/interface-requirements/ir_2027.pdf?v=335197
constexpr ListenBand bands[] = {
    {"SW 49m",   5900000,  6200000,  6070000, 5000, Demod::AM},
    {"SW 120m",  2300000,  2495000,  2300000, 5000, Demod::AM},
    {"SW 90m",   3200000,  3400000,  3200000, 5000, Demod::AM},
    {"SW 75m",   3900000,  4000000,  3900000, 5000, Demod::AM},
    {"SW 60m",   4750000,  5060000,  4750000, 5000, Demod::AM},
    {"SW 41m",   7200000,  7450000,  7200000, 5000, Demod::AM},
    {"SW 31m",   9400000,  9900000,  9400000, 5000, Demod::AM},
    {"SW 25m",  11600000, 12100000, 11600000, 5000, Demod::AM},
    {"SW 22m",  13570000, 13870000, 13570000, 5000, Demod::AM},
    {"SW 19m",  15100000, 15830000, 15100000, 5000, Demod::AM},
    {"SW 16m",  17480000, 17900000, 17480000, 5000, Demod::AM},
    {"SW 15m",  18900000, 19020000, 18900000, 5000, Demod::AM},
    {"SW 13m",  21450000, 21850000, 21450000, 5000, Demod::AM},
    {"SW 11m",  25670000, 26100000, 25670000, 5000, Demod::AM},
    {"MW 9k",     531000,  1710000,   999000, 9000, Demod::AM},
    {"MW 10k",    530000,  1710000,  1000000, 10000, Demod::AM},
    {"80m LSB",  3600000,  4000000,  3850000, 1000, Demod::LSB},
    {"40m LSB",  7125000,  7300000,  7200000, 1000, Demod::LSB},
    {"20m USB", 14150000, 14350000, 14200000, 1000, Demod::USB},
    {"17m USB", 18110000, 18168000, 18130000, 1000, Demod::USB},
    {"15m USB", 21200000, 21450000, 21300000, 1000, Demod::USB},
    {"12m USB", 24930000, 24990000, 24950000, 1000, Demod::USB},
    {"10m USB", 28300000, 29700000, 28400000, 1000, Demod::USB},
    {"CB US/CEPT", 26965000, 27405000, 27185000, 10000, Demod::AM},
    {"CB UK 40",   27601250, 27991250, 27781250, 10000, Demod::AM},
    // Civil aviation VHF AM on the 25 kHz grid (ICAO Annex 10 Vol. V);
    // 8.33 kHz carriers are tuned from airport frequency cards.
    {"Airband",   118000000, 136975000, 121500000, 25000, Demod::AM},
    // Region 1 LF broadcasting, 9 kHz channels 153-279 kHz (GE75 plan);
    // few transmitters remain, so the initial channel claims no station.
    {"LW 9k",        153000,    279000,    153000,  9000, Demod::AM},
    // Non-directional beacons, 190-535 kHz on a 0.5 kHz raster. USB at the
    // carrier puts the keyed 400/1020 Hz identification tone into audio.
    {"NDB",          190000,    535000,    350000,   500, Demod::USB},
    // VHF/UHF FM, appended so saved memories keep their bank indices.
    // Broadcasting: 87.5-108 MHz on 100 kHz (ITU-R BS.412), Japan 76-95 MHz.
    {"FM bcast",   87500000, 108000000,  87500000, 100000, Demod::WFM},
    {"FM Japan",   76000000,  95000000,  76000000, 100000, Demod::WFM},
    // ITU-R RR Appendix 18 channels, 25 kHz; initial channel 16 (distress
    // and calling). Listed by channel, see marine_channels().
    {"Marine VHF", 156025000, 162025000, 156800000, 25000, Demod::NFM},
    // PMR446: 16 channels 446.00625-446.19375 MHz, 12.5 kHz spacing and
    // 2.5 kHz deviation (ECC/DEC/(15)05).
    {"PMR446",    446006250, 446193750, 446006250, 12500, Demod::NFM, 11000},
    // Amateur FM: IARU Region 1 12.5 kHz rasters with calling channels
    // 145.500 and 433.500 MHz; Regions 2/3 on a 5 kHz tuning step, initial
    // 146.520 and 446.000 MHz (US national simplex). Repeaters often still
    // use 5 kHz deviation, so the filter starts at the 25 kHz channel.
    {"2m FM R1",  144000000, 146000000, 145500000, 12500, Demod::NFM},
    {"2m FM R2/3", 144000000, 148000000, 146520000, 5000, Demod::NFM},
    {"70cm FM R1", 430000000, 440000000, 433500000, 12500, Demod::NFM},
    {"70cm FM R2/3", 420000000, 450000000, 446000000, 5000, Demod::NFM},
    // 10 m FM: 29.510-29.700 MHz, 29.600 MHz simplex calling (IARU R1 and
    // ARRL band plans).
    {"10m FM",     29510000,  29700000,  29600000, 10000, Demod::NFM},
    // US/Canada weather radio, 162.400-162.550 MHz.
    {"NOAA WX",   162400000, 162550000, 162550000, 25000, Demod::NFM},
    // ICAO Annex 10 Vol. V 8.33 kHz channels (Europe): three carriers per
    // 25 kHz block, named x.005/x.010/x.015. Listed, see air833_channels().
    {"Airband 8.33", 118000000, 136991667, 121500000, 8333, Demod::AM},
};

struct CbChannel {
    int hz;
    int number;
};

// Sorted by ascending RF, not channel number.
constexpr CbChannel us_cept_channels[] = {
    {26965000, 1},  {26975000, 2},  {26985000, 3},  {27005000, 4},
    {27015000, 5},  {27025000, 6},  {27035000, 7},  {27055000, 8},
    {27065000, 9},  {27075000, 10}, {27085000, 11}, {27105000, 12},
    {27115000, 13}, {27125000, 14}, {27135000, 15}, {27155000, 16},
    {27165000, 17}, {27175000, 18}, {27185000, 19}, {27205000, 20},
    {27215000, 21}, {27225000, 22}, {27235000, 24}, {27245000, 25},
    {27255000, 23}, {27265000, 26}, {27275000, 27}, {27285000, 28},
    {27295000, 29}, {27305000, 30}, {27315000, 31}, {27325000, 32},
    {27335000, 33}, {27345000, 34}, {27355000, 35}, {27365000, 36},
    {27375000, 37}, {27385000, 38}, {27395000, 39}, {27405000, 40},
};

constexpr std::string_view cb_us_cept_name = "CB US/CEPT";
constexpr std::string_view cb_uk_name = "CB UK 40";
constexpr std::string_view marine_name = "Marine VHF";
constexpr std::string_view pmr_name = "PMR446";
constexpr std::string_view air833_name = "Airband 8.33";

std::string_view name_of(const ListenBand& band) { return band.name ? band.name : ""; }

// Appendix 18 numbering on the 25 kHz ship raster from 156.025 MHz: odd
// steps are channels 01-28, even steps 60-88. Duplex channels add a coast
// frequency 4.6 MHz higher; 87 and 88 upper are AIS 1 and AIS 2.
constexpr int marine_base = 156025000, marine_duplex = 4600000;
int marine_number(int step) { return step % 2 ? 1 + step / 2 : 60 + step / 2; }
bool marine_has_coast(int n) {
    return (n >= 1 && n <= 5) || n == 7 || (n >= 18 && n <= 28) || (n >= 60 && n <= 66) || n >= 78;
}

const std::vector<int>& marine_channels() {
    static const std::vector<int> list = [] {
        std::vector<int> out;
        for (int step = 0; step <= 56; ++step) out.push_back(marine_base + step * 25000);
        for (int step = 0; step <= 56; ++step)
            if (marine_has_coast(marine_number(step))) out.push_back(marine_base + marine_duplex + step * 25000);
        return out;
    }();
    return list;
}

// Carriers rounded to Hz: block, block + 8333, block + 16667.
const std::vector<int>& air833_channels() {
    static const std::vector<int> list = [] {
        std::vector<int> out;
        for (int block = 118000000; block <= 136975000; block += 25000)
            for (int k = 0; k < 3; ++k) out.push_back(block + int(std::lround(k * 25000 / 3.0)));
        return out;
    }();
    return list;
}

std::span<const int> listed(const ListenBand& band) {
    const auto name = name_of(band);
    if (name == marine_name) return marine_channels();
    if (name == air833_name) return air833_channels();
    return {};
}

} // namespace

ScanKind scan_kind(const ListenBand& band) {
    if (band.demod == Demod::WFM) return ScanKind::Broadcast;
    if (band.demod == Demod::NFM || (band.demod == Demod::AM && band.low > 30000000)) return ScanKind::Activity;
    if (band.demod == Demod::AM) return ScanKind::Carrier;
    return ScanKind::None;
}

ScanPlan scan_plan(const ListenBand& band) {
    ScanPlan plan{band_channels(band), band.step};
    switch (scan_kind(band)) {
    case ScanKind::Broadcast:
        // The central 100 kHz of a station; neighbours 100 kHz away leak less.
        plan.settle_ms = plan.measure_ms = 300;
        plan.bandwidth = 100000;
        break;
    case ScanKind::Activity:
        // Most of the channel, short dwell: transmissions last seconds.
        plan.settle_ms = plan.measure_ms = 200;
        plan.bandwidth = std::min(band.step * 4 / 5, band.demod == Demod::AM ? 6000 : band_cut(band, band.demod));
        break;
    default: break;
    }
    return plan;
}

std::span<const ListenBand> listen_bands() { return bands; }

int step_dial(const ListenBand& band, int hz, int direction) {
    if (const auto list = listed(band); !list.empty()) {
        if (direction < 0) {
            auto it = std::ranges::lower_bound(list, hz);
            return it == list.begin() ? list.back() : it[-1];
        }
        auto it = std::ranges::upper_bound(list, hz);
        return it == list.end() ? list.front() : *it;
    }
    if (name_of(band) == cb_us_cept_name) {
        const auto first = std::begin(us_cept_channels);
        const auto last = std::end(us_cept_channels);
        if (direction < 0) {
            auto it = std::lower_bound(first, last, hz,
                [](const CbChannel& channel, int value) { return channel.hz < value; });
            return it == first ? last[-1].hz : it[-1].hz;
        }
        auto it = std::upper_bound(first, last, hz,
            [](int value, const CbChannel& channel) { return value < channel.hz; });
        return it == last ? first->hz : it->hz;
    }

    const long long first = band.low;
    const long long last = first + (band.high - first) / band.step * band.step;
    if (direction < 0) {
        if (hz <= first || hz > last) return static_cast<int>(last);
        return static_cast<int>(first + static_cast<long long>(hz - first - 1) / band.step * band.step);
    }
    if (hz < first) return static_cast<int>(first);
    if (hz >= last) return static_cast<int>(first);
    return static_cast<int>(first + (static_cast<long long>(hz - first) / band.step + 1) * band.step);
}

bool listed_band(const ListenBand& band) { return !listed(band).empty() || name_of(band) == cb_us_cept_name; }

int listen_band(std::string_view name) {
    const auto list = listen_bands();
    for (size_t i = 0; i < list.size(); ++i)
        if (name == list[i].name) return int(i);
    return -1;
}

std::vector<int> band_channels(const ListenBand& band) {
    std::vector<int> out;
    for (int hz = step_dial(band, band.low - 1, 1); out.empty() || hz > out.back(); hz = step_dial(band, hz, 1))
        out.push_back(hz);
    return out;
}

std::string channel_name(const ListenBand& band, int hz) {
    const auto name = name_of(band);
    if (name == cb_us_cept_name) {
        for (const auto& channel : us_cept_channels) {
            if (channel.hz == hz) return "CH " + std::to_string(channel.number);
        }
        return {};
    }
    if (name == marine_name) {
        if (!std::ranges::binary_search(marine_channels(), hz)) return {};
        const bool coast = hz >= marine_base + marine_duplex;
        const int n = marine_number((hz - marine_base - (coast ? marine_duplex : 0)) / 25000);
        if (coast && n >= 87) return n == 87 ? "AIS 1" : "AIS 2";
        const auto ch = "CH " + std::to_string(n);
        if (n == 70) return ch + " DSC";
        return marine_has_coast(n) ? ch + (coast ? " coast" : " ship") : ch;
    }
    if (name == air833_name) {
        if (!std::ranges::binary_search(air833_channels(), hz)) return {};
        const int block = hz - (hz - 118000000) % 25000, k = int(std::lround((hz - block) / (25000 / 3.0)));
        const int named = block + 5000 * (k + 1); // ICAO channel name, kHz grid
        char text[16];
        std::snprintf(text, sizeof text, "CH %d.%03d", named / 1000000, named / 1000 % 1000);
        return text;
    }
    if (hz < band.low || hz > band.high || (hz - band.low) % band.step) return {};
    if (name == cb_uk_name || name == pmr_name) return "CH " + std::to_string((hz - band.low) / band.step + 1);
    if (hz % 1000) return std::to_string(hz / 1000) + "." + std::to_string(hz % 1000 / 100) + " kHz";
    return std::to_string(hz / 1000) + " kHz";
}

} // namespace zdx
