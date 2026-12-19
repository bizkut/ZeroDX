#include "core/station.hpp"

#include <cmath>
#include <stdexcept>
#include <string>

using namespace zdx;

namespace {
void require(bool condition, std::string_view context) {
    if (!condition) throw std::runtime_error(std::string(context));
}

void near(double actual, double expected, std::string_view context, double epsilon = 1e-9) {
    require(std::abs(actual - expected) < epsilon, context);
}

void center(std::string_view grid, double lat, double lon) {
    const auto point = maidenhead(grid);
    require(point.has_value(), grid);
    near(point->lat, lat, grid);
    near(point->lon, lon, grid);
}

void geography() {
    center("FN42", 42.5, -71.0);
    center("fn42aA", 42.0 + 1.0 / 48, -72.0 + 1.0 / 24);
    center("JN58td27", 48.15625, 11.6041666666667);
    center("AA00", -89.5, -179.0);
    center("RR99xx99", 90.0 - 1.0 / 480, 180.0 - 1.0 / 240);
    for (auto bad : {"", "FN", "FN420", "FN42AAA", "FN42AA999", "SN42", "FS42", "FN4X",
                     "FN42YA", "FN42AY", "FN42AABC", " FN42", "FN42 ", "FN42.1"})
        require(!maidenhead(bad), bad);

    near(distance_km({0, 0}, {0, 1}), 111.1950802335, "equatorial degree", 1e-6);
    near(distance_km({0, 179}, {0, -179}), 222.390160467, "antimeridian", 1e-6);
    near(distance_km({0, -179}, {0, 539}), 222.390160467, "unwrapped longitude", 1e-6);
    near(distance_km({0, 0}, {0, 180}), 20015.114442, "antipodes", 1e-6);
    near(distance_km({90, 50}, {90, -90}), 0, "longitudes at pole");
    const auto home = *maidenhead("FN42");
    const auto dx = *maidenhead("JN58");
    near(distance_km(home, home), 0, "same locator");
    near(distance_km(home, dx), 6112.60532929, "Boston to Munich locator centers", 1e-6);
    near(distance_km(dx, home), 6112.60532929, "reverse path", 1e-6);
}

void vhf_bands() {
    require(band_meters(50313000) == 6 && band_meters(53000000, 1) == 0 && band_meters(53000000, 2) == 6,
            "6 m regional edges");
    require(band_meters(144174000) == 2 && band_meters(147000000, 1) == 0 && band_meters(147000000, 3) == 2,
            "2 m regional edges");
    require(band_meters(5357000) == 60 && band_meters(5287200) == 0, "60 m is the WRC-15 segment only");
}

void band_edges() {
    struct Band { int meters, low, high; };
    constexpr Band common[] = {
        {2200, 135700, 137800}, {630, 472000, 479000}, {60, 5351500, 5366500},
        {30, 10100000, 10150000}, {20, 14000000, 14350000}, {17, 18068000, 18168000},
        {15, 21000000, 21450000}, {12, 24890000, 24990000}, {10, 28000000, 29700000},
    };
    for (int region = 0; region <= 3; ++region) {
        for (const auto& b : common) {
            require(band_meters(b.low, region) == b.meters && band_meters(b.high, region) == b.meters,
                    "band edges are inclusive");
            require(band_meters(b.low - 1, region) == 0 && band_meters(b.high + 1, region) == 0,
                    "frequencies just beyond a band must not be classified");
        }
    }
    require(band_meters(1800000, 1) == 0 && band_meters(1810000, 1) == 160, "Region 1 160 m start");
    require(band_meters(1800000, 2) == 160 && band_meters(1800000, 3) == 160 &&
            band_meters(1800000) == 160 && band_meters(2000001) == 0, "160 m receive envelope");
    require(band_meters(3800000, 1) == 80 && band_meters(3800001, 1) == 0, "Region 1 80 m edge");
    require(band_meters(3900000, 3) == 80 && band_meters(3900001, 3) == 0, "Region 3 80 m edge");
    require(band_meters(4000000, 2) == 80 && band_meters(4000000) == 80 && band_meters(4000001) == 0,
            "Region 2 and union 80 m edge");
    require(band_meters(7200000, 1) == 40 && band_meters(7200000, 3) == 40 &&
            band_meters(7200001, 1) == 0 && band_meters(7200001, 3) == 0, "Regions 1 and 3 40 m edge");
    require(band_meters(7300000, 2) == 40 && band_meters(7300000) == 40 && band_meters(7300001) == 0,
            "Region 2 and union 40 m edge");
    require(!band_meters(-1) && !band_meters(0) && !band_meters(40000000) && !band_meters(14074000, 4),
            "invalid and out-of-scope frequencies or region");
}

void prefixes() {
    struct Example { std::string_view call, country; };
    constexpr Example examples[] = {
        {" wd4lht ", "United States"}, {"VA3ABC", "Canada"}, {"XE1ABC", "Mexico"},
        {"HP1ABC", "Panama"}, {"PY2APK", "Brazil"}, {"LU1ABC", "Argentina"}, {"CE3ABC", "Chile"},
        {"F4ABC", "France"}, {"DL1ABC", "Germany"}, {"I1ABC", "Italy"}, {"G3ABC", "England"},
        {"GM4ABC", "Scotland"}, {"GS0ABC", "Scotland"}, {"2W0ABC", "Wales"}, {"GI0ABC", "Northern Ireland"},
        {"EI3ABC", "Ireland"}, {"UR5ABC", "Ukraine"}, {"UA0ABC", "Russia"}, {"UN7ABC", "Kazakhstan"},
        {"A45ABC", "Oman"}, {"4Z5ABC", "Israel"}, {"ZS6ABC", "South Africa"},
        {"3DA0ABC", "Eswatini"}, {"3D2ABC", "Fiji"}, {"5N7ABC", "Nigeria"},
        {"ET3ABC", "Ethiopia"}, {"9J2ABC", "Zambia"}, {"7X2ABC", "Algeria"},
        {"VU2ABC", "India"}, {"4S7ABC", "Sri Lanka"}, {"9N1ABC", "Nepal"},
        {"HS0ABC", "Thailand"}, {"9W2ABC", "Malaysia"}, {"9M6ABC", "East Malaysia"},
        {"DU1ABC", "Philippines"}, {"YC1ABC", "Indonesia"}, {"BH4ABC", "China"},
        {"BV2ABC", "Taiwan"}, {"VR2ABC", "Hong Kong"}, {"XX9ABC", "Macao"},
        {"HL1ABC", "South Korea"}, {"JA1ABC", "Japan"}, {"VK2ABC", "Australia"},
        {"KH6ABC", "Hawaii"}, {"NH2ABC", "Guam"}, {"KH9ABC", "Wake Island"},
        {"KL7ABC", "Alaska"}, {"KP4ABC", "Puerto Rico"}, {"NP2ABC", "US Virgin Islands"},
        {"KG4AB", "Guantanamo Bay"}, {"KG4ABC", "United States"},
        {"EA8ABC", "Canary Islands"}, {"EA6ABC", "Balearic Islands"}, {"CT3ABC", "Madeira"}, {"CU2ABC", "Azores"},
        {"OH0ABC", "Åland Islands"}, {"HB0ABC", "Liechtenstein"}, {"SV9ABC", "Crete"},
        {"PJ4ABC", "Bonaire"}, {"FJ4ABC", "Saint Barthélemy"}, {"VP9ABC", "Bermuda"},
        {"FK8ABC", "New Caledonia"}, {"ZL7ABC", "Chatham Islands"}, {"ZL2ABC", "New Zealand"},
        {"ea8/w1aw/p", "Canary Islands"}, {"K1ABC/VE3", "Canada"}, {"F/K1ABC", "France"},
        {"VP2E/K1ABC", "Anguilla"}, {"K1ABC/VK9X", "Christmas Island"},
        {"K1ABC/P", "United States"}, {"K1ABC/7", "United States"}, {"K1ABC/QRP", "United States"},
        {"<PJ4/K1ABC>", "Bonaire"},
    };
    for (const auto& example : examples) require(country_of(example.call) == example.country, example.call);
    for (auto unknown : {"", "RR73", "<...>", "Q9ABC", "TO1ABC", "PJ8ABC", "K1ABC/MM", "K1ABC/AM",
                         "K1ABC//P", "/K1ABC", "K1ABC/", "K1ABC/QX", "K1ABC/DL1ABC", "CW K1ABC"})
        require(country_of(unknown).empty(), unknown);
}

void heard(Mode mode, std::string_view text, std::string_view call, std::string_view grid,
           std::string_view country) {
    const auto tx = station(mode, text);
    require(tx.call == call && tx.grid == grid && tx.country == country, text);
}

void messages() {
    for (Mode mode : {Mode::FT8, Mode::FT4}) {
        heard(mode, "CQ W1AW FN31", "W1AW", "FN31", "United States");
        heard(mode, " cq\tDx   ZL2ABC rf72\r\n", "ZL2ABC", "RF72", "New Zealand");
        heard(mode, "CQ RU AB5XS EM12", "AB5XS", "EM12", "United States"); // WSJT-X audio fixture
        heard(mode, "CQ POTA VE3ABC FN03", "VE3ABC", "FN03", "Canada");
        heard(mode, "CQ 290 EA8ABC IL18", "EA8ABC", "IL18", "Canary Islands");
        heard(mode, "CQ EA8/K1ABC", "EA8/K1ABC", "", "Canary Islands");
        heard(mode, "CQ G0ABC/P IO91", "G0ABC/P", "IO91", "England");
        heard(mode, "CQ Q9ABC", "Q9ABC", "", "");
        heard(mode, "WD9IGY KX1X 73", "KX1X", "", "United States");
        heard(mode, "W7BOB KJ7G RR73", "KJ7G", "", "United States");
        heard(mode, "W9JA PY2APK RRR", "PY2APK", "", "Brazil");
        heard(mode, "W1AW DL1ABC R JN58", "DL1ABC", "JN58", "Germany");
        heard(mode, "<...> DL1ABC R-11", "DL1ABC", "", "Germany");
        heard(mode, "W1AW <DL1ABC> +00", "DL1ABC", "", "Germany");
        heard(mode, "TU; KB0VHA KA1YQC R 539 MA", "KA1YQC", "", "United States");
        heard(mode, "NZ7P WA7JAY 589 CA", "WA7JAY", "", "United States");
        for (auto invalid : {"", "W1AW", "CQ DX", "CQ DX <...> FN31", "W1AW <...> FN31", "CQ FN42AB",
                             "CQ 29 K1ABC FN42", "CQ K1A FN42AA", "CQ RR73", "CQ W1AW FN31 XYZ",
                             "W1AW DL1ABC JN58 NOT A GRID", "W1AW DL1ABC +99", "HEARD W1AW FN31", "K1ABC <UNKNOWN> FN42"})
            heard(mode, invalid, "", "", "");
    }
    // RR73 is a valid Maidenhead cell in contexts where the field cannot be a signoff.
    center("RR73", 83.5, 175.0);
    heard(Mode::WSPR, "WD4LHT EL89 30", "WD4LHT", "EL89", "United States"); // pinned WSPR recording
    heard(Mode::WSPR, "PJ4/K1ABC  7", "PJ4/K1ABC", "", "Bonaire");
    heard(Mode::WSPR, "<PJ4/K1ABC> fk52ud 37", "PJ4/K1ABC", "FK52UD", "Bonaire");
    heard(Mode::WSPR, "WD4LHT RR73 30", "WD4LHT", "RR73", "United States");
    for (auto invalid : {"<...> FK52UD 37", "WD4LHT ZZ89 30", "WD4LHT EL89 39", "WD4LHT EL89 30 extra",
                         "WD4LHT EL89", "WD4LHT 30", "WD4LHT EL89XA 30", "WD4LHT EL89 63",
                         "<PJ4/K1ABC> 37", "PJ4/K1ABC FK52 37"})
        heard(Mode::WSPR, invalid, "", "", "");

    heard(Mode::JS8, "WO7I: ND7M HEARTBEAT SNR +11", "WO7I", "", "United States"); // hard-tone fixture
    heard(Mode::JS8, "WO7I: @HB HEARTBEAT CN87", "WO7I", "CN87", "United States");
    heard(Mode::JS8, "EA8/K1ABC: @ALLCALL CQ CQ CQ IL18", "EA8/K1ABC", "IL18", "Canary Islands");
    heard(Mode::JS8, "VK2ABC: @ALLCALL CQ DX QF56", "VK2ABC", "QF56", "Australia");
    heard(Mode::JS8, "WO7I: ND7M MSG MY FRIEND IS IN FN42", "WO7I", "", "United States");
    heard(Mode::JS8, "WO7I: @ALLCALL CQ CN87 IS A NICE GRID", "WO7I", "", "United States");
    for (auto invalid : {":FOR GOD SO LOVED THE WORLD", "ND7M WO7I FN42", "<...>: @HB HEARTBEAT CN87",
                         "RELAY MSG WO7I: @HB HEARTBEAT CN87", "WO7I:CN87"})
        heard(Mode::JS8, invalid, "", "", "");
    heard(Mode::CW, "CQ CQ DE WD4LHT EL89", "", "", "");
}
} // namespace

int main() {
    geography();
    band_edges();
    vhf_bands();
    prefixes();
    messages();
}
