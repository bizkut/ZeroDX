#include "core/listen_bands.hpp"
#include "core/airband.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace zdx;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

const ListenBand& band_named(std::string_view name) {
    for (const auto& band : listen_bands()) {
        if (name == band.name) return band;
    }
    throw std::runtime_error("missing band");
}

bool is_us_cept(const ListenBand& band) { return std::string_view(band.name) == "CB US/CEPT"; }
bool is_listed(const ListenBand& band) {
    const std::string_view name = band.name;
    const bool listed = name == "CB US/CEPT" || name == "Marine VHF" || name == "Airband 8.33";
    require(listed == listed_band(band), "listed_band disagrees");
    return listed;
}

void catalogue() {
    const auto bands = listen_bands();
    std::set<std::string_view> names;
    for (const auto& band:bands) {
        require(band.name && std::strlen(band.name) > 0, "empty band name");
        require(std::strlen(band.name) <= 12, "band name longer than 12 characters");
        require(names.insert(band.name).second, "duplicate band name");
        const auto range = demod_range(band.demod, band.low);
        require(range && band.high <= range->second, "band outside its demodulator's dial range");
        require(Tuning{band.demod, band.initial, band_cut(band, band.demod)}.valid(), "invalid initial tuning");
        require(band.low < band.high && band.step > 0, "invalid bounds");
        require(band.initial >= band.low && band.initial <= band.high, "initial outside band");
        const auto label = channel_name(band, band.initial);
        require(!label.empty() && label.size() <= 12, "invalid initial channel label");
        if (is_listed(band)) {
            for (int hz : band_channels(band)) {
                const auto channel = channel_name(band, hz);
                require(!channel.empty() && channel.size() <= 12, "invalid listed channel label");
            }
            continue;
        }
        require((band.high - band.low) % band.step == 0, "bounds not aligned to step");
        require((band.initial - band.low) % band.step == 0, "initial not aligned");
        {
            for (int hz = band.low; hz <= band.high; hz += band.step) {
                const auto channel = channel_name(band, hz);
                require(!channel.empty() && channel.size() <= 12, "invalid channel label");
            }
        }
    }
    require(std::string_view(bands.front().name) == "SW 49m", "default band changed");
    require(bands.front().initial == 6070000, "default frequency changed");
}

void check_step(const ListenBand& band, int hz, int direction, int want, const char* message) {
    require(step_dial(band, hz, direction) == want, message);
}

void vhf_channels() {
    const auto& marine = band_named("Marine VHF");
    require(channel_name(marine, 156800000) == "CH 16", "marine CH 16");
    require(channel_name(marine, 156025000) == "CH 60 ship" && channel_name(marine, 160625000) == "CH 60 coast",
            "marine duplex channel 60");
    require(channel_name(marine, 156525000) == "CH 70 DSC", "marine DSC channel");
    require(channel_name(marine, 161975000) == "AIS 1" && channel_name(marine, 162025000) == "AIS 2", "AIS");
    require(channel_name(marine, 157425000) == "CH 88 ship" && channel_name(marine, 157450000).empty() &&
            channel_name(marine, 161400000).empty(), "no simplex coast side or band gap channels");
    check_step(marine, 157425000, 1, 160625000, "marine skips the gap");
    check_step(marine, 162025000, 1, 156025000, "marine wraps");
    require(band_channels(marine).size() == 57 + 35, "57 ship and 35 duplex coast frequencies");
    const auto& air = band_named("Airband 8.33");
    require(channel_name(air, 132000000) == "CH 132.005" && channel_name(air, 132008333) == "CH 132.010" &&
            channel_name(air, 132016667) == "CH 132.015" && channel_name(air, 132025000) == "CH 132.030",
            "8.33 kHz channel names");
    check_step(air, 132000000, 1, 132008333, "8.33 next carrier");
    require(band_channels(air).size() == 760 * 3, "8.33 kHz carriers");
    // Every carrier's name converts back through the airport-card mapping.
    for (int hz : band_channels(air)) {
        const auto name = channel_name(air, hz).substr(3); // "132.010"
        const int published = std::stoi(name.substr(0, name.find('.'))) * 1000000 +
                              std::stoi(name.substr(name.find('.') + 1)) * 1000;
        require(air_carrier(published) == hz, "8.33 name disagrees with air_carrier");
    }
    require(channel_name(marine, 156300000) == "CH 6" && channel_name(marine, 157400000) == "CH 28 ship" &&
            channel_name(marine, 162000000) == "CH 28 coast", "marine anchors 06 and 28");
    const auto& pmr = band_named("PMR446");
    require(channel_name(pmr, 446006250) == "CH 1" && channel_name(pmr, 446193750) == "CH 16", "PMR446 channels");
    require(band_cut(pmr, Demod::NFM) == 11000 && band_cut(band_named("2m FM R1"), Demod::NFM) == 16000,
            "PMR446 narrow, amateur repeaters wide");
    require(channel_name(band_named("2m FM R1"), 145512500) == "145512.5 kHz", "12.5 kHz raster name");
}

void regular_stepping() {
    for (const auto& band : listen_bands()) {
        if (is_listed(band)) continue;
        const int last = band.low + (band.high - band.low) / band.step * band.step;
        check_step(band, band.low, -1, last, "low wrap down");
        check_step(band, band.low, 1, band.low + band.step, "low step up");
        check_step(band, last, 1, band.low, "high wrap up");
        check_step(band, last, -1, last - band.step, "high step down");
        check_step(band, band.low - 1, 1, band.low, "below band up");
        check_step(band, band.low - 1, -1, last, "below band down wrap");
        check_step(band, last + 1, 1, band.low, "above band up wrap");
        check_step(band, last + 1, -1, last, "above band down");
        check_step(band, band.low + 1, 1, band.low + band.step, "off-grid up");
        check_step(band, band.low + 1, -1, band.low, "off-grid down");
    }

    const auto& sw49 = band_named("SW 49m");
    check_step(sw49, 6070000, 1, 6075000, "49m next");
    check_step(sw49, 6070000, -1, 6065000, "49m previous");
    check_step(sw49, 6071000, 1, 6075000, "49m off-grid up");
    check_step(sw49, 6071000, -1, 6070000, "49m off-grid down");
    check_step(sw49, 9000000, 1, 5900000, "49m far above wraps to first");
    check_step(sw49, 9000000, -1, 6200000, "49m far above down lands on last");
    check_step(sw49, 6070000, 0, 6075000, "zero direction behaves as +1");

    const auto& mw9 = band_named("MW 9k");
    check_step(mw9, 531000, 1, 540000, "MW9 anchor up");
    check_step(mw9, 531000, -1, 1710000, "MW9 anchor down wrap");
    check_step(mw9, 1710000, 1, 531000, "MW9 top wrap");
    check_step(mw9, 1710000, -1, 1701000, "MW9 top down");
    check_step(mw9, 999000, 1, 1008000, "MW9 initial up");
    check_step(mw9, 999000, -1, 990000, "MW9 initial down");

    const auto& mw10 = band_named("MW 10k");
    check_step(mw10, 530000, 1, 540000, "MW10 anchor up");
    check_step(mw10, 530000, -1, 1710000, "MW10 anchor down wrap");
    check_step(mw10, 1710000, 1, 530000, "MW10 top wrap");
    check_step(mw10, 1710000, -1, 1700000, "MW10 top down");
    check_step(mw10, 999000, 1, 1000000, "MW10 off-grid up respects 10 kHz grid");
    check_step(mw10, 999000, -1, 990000, "MW10 off-grid down respects 10 kHz grid");

    const auto& sw11 = band_named("SW 11m");
    check_step(sw11, 26100000, 1, 25670000, "SW 11m wrap");
    check_step(sw11, 26095000, 1, 26100000, "SW 11m top");
    const auto& am10 = band_named("10m USB");
    check_step(am10, 28300000, -1, 29700000, "10m wrap down");
    check_step(am10, 28300000, 1, 28301000, "10m bottom up");
    const auto& am17 = band_named("17m USB");
    check_step(am17, 18168000, 1, 18110000, "17m top wrap");
    const auto& am12 = band_named("12m USB");
    check_step(am12, 24990000, 1, 24930000, "12m top wrap");
    const auto& am80 = band_named("80m LSB");
    check_step(am80, 3600000, -1, 4000000, "80m wrap down");
}

void us_cept_cb() {
    const auto& band = band_named("CB US/CEPT");
    const ListenBand copy = band;
    require(step_dial(copy, 27255000, 1) == 27265000, "copy step_dial");
    require(channel_name(copy, 27255000) == "CH 23", "copy channel_name");

    require(channel_name(band, 26965000) == "CH 1", "US CH 1");
    require(channel_name(band, 27185000) == "CH 19", "US CH 19");
    require(channel_name(band, 27225000) == "CH 22", "US CH 22");
    require(channel_name(band, 27235000) == "CH 24", "US CH 24 irregular");
    require(channel_name(band, 27245000) == "CH 25", "US CH 25 irregular");
    require(channel_name(band, 27255000) == "CH 23", "US CH 23 irregular");
    require(channel_name(band, 27265000) == "CH 26", "US CH 26");
    require(channel_name(band, 27405000) == "CH 40", "US CH 40");
    require(channel_name(band, 27000000).empty(), "US off-grid label");
    require(channel_name(band, 27255001).empty(), "US off-channel label");
    require(channel_name(band, 26964000).empty(), "US below-band label");

    check_step(band, 26965000, -1, 27405000, "US bottom wrap down");
    check_step(band, 26965000, 1, 26975000, "US bottom up");
    check_step(band, 27405000, 1, 26965000, "US top wrap up");
    check_step(band, 27405000, -1, 27395000, "US top down");
    check_step(band, 27255000, 1, 27265000, "US CH23 next RF");
    check_step(band, 27255000, -1, 27245000, "US CH23 previous RF");
    check_step(band, 27225000, 1, 27235000, "US CH22 next is CH24");
    check_step(band, 27235000, 1, 27245000, "US CH24 next is CH25");
    check_step(band, 27245000, 1, 27255000, "US CH25 next is CH23");
    check_step(band, 27235000, -1, 27225000, "US CH24 previous is CH22");
    check_step(band, 27000000, 1, 27005000, "US off-grid up skips gap");
    check_step(band, 27000000, -1, 26985000, "US off-grid down skips gap");
    check_step(band, 28000000, 1, 26965000, "US far above up wraps");
    check_step(band, 28000000, -1, 27405000, "US far above down lands on last");
    check_step(band, 26000000, 1, 26965000, "US far below up lands on first");
    check_step(band, 26000000, -1, 27405000, "US far below down wraps");

    std::set<std::string> labels;
    std::vector<int> frequencies;
    int hz = band.low;
    for (int i = 0; i < 40; ++i) {
        frequencies.push_back(hz);
        labels.insert(channel_name(band, hz));
        hz = step_dial(band, hz, 1);
    }
    require(hz == band.low, "US plan must contain exactly 40 channels");
    require(labels.size() == 40, "US channel labels must be unique");
    require(frequencies.back() == band.high, "US last channel must be band high");
    require(std::is_sorted(frequencies.begin(), frequencies.end()), "US traversal not ascending RF");
}

void uk_cb() {
    const auto& band = band_named("CB UK 40");
    require(channel_name(band, 27601250) == "CH 1", "UK CH 1");
    require(channel_name(band, 27781250) == "CH 19", "UK CH 19");
    require(channel_name(band, 27991250) == "CH 40", "UK CH 40");
    require(channel_name(band, 27601251).empty(), "UK off-channel label");
    require(channel_name(band, 27900000).empty(), "UK off-grid label");

    check_step(band, 27601250, 1, 27611250, "UK CH1 up");
    check_step(band, 27601250, -1, 27991250, "UK CH1 down wrap");
    check_step(band, 27991250, 1, 27601250, "UK CH40 up wrap");
    check_step(band, 27991250, -1, 27981250, "UK CH40 down");
    check_step(band, 27786250, 1, 27791250, "UK off-grid up");
    check_step(band, 27786250, -1, 27781250, "UK off-grid down");
    check_step(band, 27000000, 1, 27601250, "UK below up lands on first");
    check_step(band, 27000000, -1, 27991250, "UK below down wraps");
    check_step(band, 28000000, 1, 27601250, "UK above up wraps");
    check_step(band, 28000000, -1, 27991250, "UK above down lands on last");
}

void labels() {
    require(channel_name(band_named("SW 49m"), 6070000) == "6070 kHz", "SW 49m label");
    require(channel_name(band_named("SW 49m"), 5900000) == "5900 kHz", "SW 49m low label");
    require(channel_name(band_named("SW 49m"), 6200000) == "6200 kHz", "SW 49m high label");
    require(channel_name(band_named("SW 49m"), 6071000).empty(), "SW off-grid label");
    require(channel_name(band_named("SW 49m"), 6205000).empty(), "SW out-of-band label");
    require(channel_name(band_named("MW 9k"), 999000) == "999 kHz", "MW9 label");
    require(channel_name(band_named("MW 10k"), 1000000) == "1000 kHz", "MW10 label");
    require(channel_name(band_named("MW 10k"), 999000).empty(), "MW10 off-grid label");
    require(channel_name(band_named("80m LSB"), 3850000) == "3850 kHz", "80m label");
    require(channel_name(band_named("20m USB"), 14150000) == "14150 kHz", "20m label");
    require(channel_name(band_named("10m USB"), 29700000) == "29700 kHz", "10m label");
    require(channel_name(band_named("10m USB"), 29700500).empty(), "10m off-grid label");
}

} // namespace

int main() {
    catalogue();
    regular_stepping();
    vhf_channels();
    us_cept_cb();
    uk_cb();
    labels();
}
