#include "core/station.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace zdx {
namespace {
using Text = std::string_view;
constexpr Text space = " \t\r\n";

constexpr char upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; }
constexpr bool alpha(char c) { return upper(c) >= 'A' && upper(c) <= 'Z'; }
constexpr bool digit(char c) { return c >= '0' && c <= '9'; }
bool is(Text a, Text b) { return std::ranges::equal(a, b, {}, upper); } // b is upper case
bool starts(Text text, Text prefix) { return is(text.substr(0, prefix.size()), prefix); }

Text trim(Text text) {
    const auto first = text.find_first_not_of(space);
    if (first == Text::npos) return {};
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

Text word(Text& text) {
    const auto first = text.find_first_not_of(space);
    if (first == Text::npos) { text = {}; return {}; }
    text.remove_prefix(first);
    const Text token = text.substr(0, text.find_first_of(space));
    text.remove_prefix(token.size());
    return token;
}

Text unbracket(Text text) {
    if (text.size() >= 2 && text.front() == '<' && text.back() == '>')
        return text.substr(1, text.size() - 2);
    return text;
}

bool base_call(Text call) {
    if (call.size() < 3 || call.size() > 11) return false;
    std::size_t i = digit(call.front());
    const auto first_letter = i;
    while (i < call.size() && alpha(call[i])) ++i;
    if (i == first_letter || i - first_letter > 2) return false;
    const auto first_digit = i;
    while (i < call.size() && digit(call[i])) ++i;
    return i > first_digit && i < call.size() && std::ranges::all_of(call.substr(i), alpha);
}

bool operating_prefix(Text part) {
    if (part.empty() || part.size() > 4) return false;
    return std::ranges::any_of(part, alpha) &&
           std::ranges::all_of(part, [](char c) { return alpha(c) || digit(c); });
}

struct Call {
    Text base, prefix;
    bool mobile_without_country = false;
};

bool named_portable_prefix(Text part);

std::optional<Call> split_call(Text text) {
    Call call;
    for (;;) {
        const auto slash = text.find('/');
        const Text part = text.substr(0, slash);
        if (!call.base.empty() && (is(part, "MM") || is(part, "AM"))) {
            call.mobile_without_country = true;
        } else if (!call.base.empty() &&
                   (is(part, "P") || is(part, "M") || is(part, "R") || is(part, "A") ||
                    is(part, "QRP") || is(part, "QRPP") || is(part, "LH") ||
                    (part.size() <= 2 && !part.empty() && std::ranges::all_of(part, digit)))) {
            // Operating condition or local call area, not a country override.
        } else if (base_call(part)) {
            if (call.base.empty()) {
                call.base = part;
            } else {
                // VP2E and VK9X, for example, look like short calls themselves.
                const bool prefix_first = named_portable_prefix(call.base);
                if (!call.prefix.empty() || prefix_first == named_portable_prefix(part)) return {};
                call.prefix = prefix_first ? call.base : part;
                if (prefix_first) call.base = part;
            }
        } else if (slash != Text::npos || !call.base.empty()) {
            if (!call.prefix.empty() || !operating_prefix(part)) return {};
            call.prefix = part;
        } else {
            return {};
        }
        if (slash == Text::npos) break;
        text.remove_prefix(slash + 1);
    }
    if (call.base.empty()) return {};
    return call;
}

// Original rules assembled from allocation facts, not a call or DXCC database.
// ITU Radio Regulations Appendix 42: https://www.itu.int/gladapp/Allocation/CallSigns
// Amateur exceptions: IARU QSL bureaus (https://www.iaru.org/on-the-air/qsl-bureau-2),
// CEPT T/R 61-01 Annexes 2/4 (https://docdb.cept.org/download/4541), and selected
// territory identifiers checked against https://www.arrl.org/country-lists-prefixes.
// Each range is inclusive within one first character; a two-character rule
// also covers its calls with a longer district number or event suffix.
struct Series {
    Text first, last, country;
    constexpr Series(Text key, Text label) : first(key), last(key), country(label) {}
    constexpr Series(Text from, Text to, Text label) : first(from), last(to), country(label) {}
};
constexpr Series series[] = {
    {"2A", "2Z", "United Kingdom"},
    {"3A", "Monaco"}, {"3B", "Mauritius"}, {"3C", "Equatorial Guinea"},
    {"3D", "Fiji"}, {"3E", "3F", "Panama"}, {"3G", "Chile"},
    {"3H", "3U", "China"}, {"3V", "Tunisia"}, {"3W", "Vietnam"},
    {"3X", "Guinea"}, {"3Y", "Norway"}, {"3Z", "Poland"},
    {"4A", "4C", "Mexico"}, {"4D", "4I", "Philippines"}, {"4J", "4K", "Azerbaijan"},
    {"4L", "Georgia"}, {"4M", "Venezuela"}, {"4O", "Montenegro"},
    {"4P", "4S", "Sri Lanka"}, {"4T", "Peru"}, {"4V", "Haiti"},
    {"4W", "Timor-Leste"}, {"4X", "Israel"}, {"4Z", "Israel"},
    {"5A", "Libya"}, {"5B", "Cyprus"}, {"5C", "5G", "Morocco"},
    {"5H", "5I", "Tanzania"}, {"5J", "5K", "Colombia"}, {"5L", "5M", "Liberia"},
    {"5N", "5O", "Nigeria"}, {"5P", "5Q", "Denmark"}, {"5R", "5S", "Madagascar"},
    {"5T", "Mauritania"}, {"5U", "Niger"}, {"5V", "Togo"}, {"5W", "Samoa"},
    {"5X", "Uganda"}, {"5Y", "5Z", "Kenya"},
    {"6A", "6B", "Egypt"}, {"6C", "Syria"}, {"6D", "6J", "Mexico"},
    {"6K", "6N", "South Korea"}, {"6O", "Somalia"}, {"6P", "6S", "Pakistan"},
    {"6T", "6U", "Sudan"}, {"6V", "6W", "Senegal"}, {"6X", "Madagascar"},
    {"6Y", "Jamaica"}, {"6Z", "Liberia"},
    {"7A", "7I", "Indonesia"}, {"7J", "7N", "Japan"}, {"7O", "Yemen"},
    {"7P", "Lesotho"}, {"7Q", "Malawi"}, {"7R", "Algeria"}, {"7S", "Sweden"},
    {"7T", "7Y", "Algeria"}, {"7Z", "Saudi Arabia"},
    {"8A", "8I", "Indonesia"}, {"8J", "8N", "Japan"}, {"8O", "Botswana"},
    {"8P", "Barbados"}, {"8Q", "Maldives"}, {"8R", "Guyana"}, {"8S", "Sweden"},
    {"8T", "8Y", "India"}, {"8Z", "Saudi Arabia"},
    {"9A", "Croatia"}, {"9B", "9D", "Iran"}, {"9E", "9F", "Ethiopia"},
    {"9G", "Ghana"}, {"9H", "Malta"}, {"9I", "9J", "Zambia"}, {"9K", "Kuwait"},
    {"9L", "Sierra Leone"}, {"9M", "Malaysia"}, {"9N", "Nepal"},
    {"9O", "9T", "Democratic Republic of the Congo"}, {"9U", "Burundi"},
    {"9V", "Singapore"}, {"9W", "Malaysia"}, {"9X", "Rwanda"}, {"9Y", "9Z", "Trinidad and Tobago"},
    {"A2", "Botswana"}, {"A3", "Tonga"}, {"A4", "Oman"}, {"A5", "Bhutan"}, {"A6", "United Arab Emirates"},
    {"A7", "Qatar"}, {"A8", "Liberia"}, {"A9", "Bahrain"}, {"AA", "AL", "United States"},
    {"AM", "AO", "Spain"}, {"AP", "AS", "Pakistan"}, {"AT", "AW", "India"}, {"AX", "Australia"},
    {"AY", "AZ", "Argentina"},
    {"C2", "Nauru"}, {"C3", "Andorra"}, {"C4", "Cyprus"}, {"C5", "Gambia"},
    {"C6", "Bahamas"}, {"C8", "C9", "Mozambique"}, {"CA", "CE", "Chile"}, {"CF", "CK", "Canada"},
    {"CL", "CM", "Cuba"}, {"CN", "Morocco"}, {"CO", "Cuba"}, {"CP", "Bolivia"},
    {"CQ", "CU", "Portugal"}, {"CV", "CX", "Uruguay"}, {"CY", "CZ", "Canada"},
    {"D2", "D3", "Angola"}, {"D4", "Cabo Verde"}, {"D5", "Liberia"}, {"D6", "Comoros"},
    {"D7", "D9", "South Korea"}, {"DA", "DR", "Germany"}, {"DS", "DT", "South Korea"},
    {"DU", "DZ", "Philippines"},
    {"E2", "Thailand"}, {"E3", "Eritrea"}, {"E4", "Palestine"}, {"E5", "Cook Islands"},
    {"E6", "Niue"}, {"E7", "Bosnia and Herzegovina"}, {"EA", "EH", "Spain"},
    {"EI", "EJ", "Ireland"}, {"EK", "Armenia"}, {"EL", "Liberia"}, {"EM", "EO", "Ukraine"},
    {"EP", "EQ", "Iran"}, {"ER", "Moldova"}, {"ES", "Estonia"}, {"ET", "Ethiopia"},
    {"EU", "EW", "Belarus"}, {"EX", "Kyrgyzstan"}, {"EY", "Tajikistan"}, {"EZ", "Turkmenistan"},
    {"H2", "Cyprus"}, {"H3", "Panama"}, {"H4", "Solomon Islands"}, {"H6", "H7", "Nicaragua"}, {"H8", "H9", "Panama"},
    {"HA", "Hungary"}, {"HB", "Switzerland"}, {"HC", "HD", "Ecuador"}, {"HE", "Switzerland"},
    {"HF", "Poland"}, {"HG", "Hungary"}, {"HH", "Haiti"}, {"HI", "Dominican Republic"},
    {"HJ", "HK", "Colombia"}, {"HL", "South Korea"}, {"HM", "North Korea"}, {"HN", "Iraq"},
    {"HO", "HP", "Panama"}, {"HQ", "HR", "Honduras"}, {"HS", "Thailand"}, {"HT", "Nicaragua"},
    {"HU", "El Salvador"}, {"HV", "Vatican City"}, {"HW", "HY", "France"}, {"HZ", "Saudi Arabia"},
    {"J2", "Djibouti"}, {"J3", "Grenada"}, {"J4", "Greece"}, {"J5", "Guinea-Bissau"},
    {"J6", "Saint Lucia"}, {"J7", "Dominica"}, {"J8", "Saint Vincent and the Grenadines"},
    {"JA", "JS", "Japan"}, {"JT", "JV", "Mongolia"}, {"JW", "Svalbard"}, {"JX", "Jan Mayen"},
    {"JY", "Jordan"}, {"JZ", "Indonesia"},
    {"L2", "L9", "Argentina"}, {"LA", "LN", "Norway"}, {"LO", "LW", "Argentina"},
    {"LX", "Luxembourg"}, {"LY", "Lithuania"}, {"LZ", "Bulgaria"},
    {"OA", "OC", "Peru"}, {"OD", "Lebanon"}, {"OE", "Austria"}, {"OF", "OJ", "Finland"},
    {"OK", "OL", "Czech Republic"}, {"OM", "Slovakia"}, {"ON", "OT", "Belgium"},
    {"OU", "OZ", "Denmark"},
    {"P2", "Papua New Guinea"}, {"P3", "Cyprus"}, {"P4", "Aruba"}, {"P5", "P9", "North Korea"},
    {"PA", "PI", "Netherlands"}, {"PK", "PO", "Indonesia"}, {"PP", "PY", "Brazil"}, {"PZ", "Suriname"},
    {"S2", "S3", "Bangladesh"}, {"S5", "Slovenia"}, {"S6", "Singapore"}, {"S7", "Seychelles"},
    {"S8", "South Africa"}, {"S9", "Sao Tome and Principe"}, {"SA", "SM", "Sweden"},
    {"SN", "SR", "Poland"}, {"ST", "Sudan"}, {"SU", "Egypt"}, {"SV", "SZ", "Greece"},
    {"T2", "Tuvalu"}, {"T3", "Kiribati"}, {"T4", "Cuba"}, {"T5", "Somalia"}, {"T6", "Afghanistan"},
    {"T7", "San Marino"}, {"T8", "Palau"}, {"TA", "TC", "Türkiye"}, {"TD", "Guatemala"},
    {"TE", "Costa Rica"}, {"TF", "Iceland"}, {"TG", "Guatemala"}, {"TH", "France"},
    {"TI", "Costa Rica"}, {"TJ", "Cameroon"}, {"TK", "Corsica"}, {"TL", "Central African Republic"},
    {"TM", "France"}, {"TN", "Republic of the Congo"}, {"TP", "TQ", "France"},
    {"TR", "Gabon"}, {"TS", "Tunisia"}, {"TT", "Chad"}, {"TU", "Côte d'Ivoire"},
    {"TV", "TW", "France"}, {"TY", "Benin"}, {"TZ", "Mali"},
    {"UA", "UI", "Russia"}, {"UJ", "UM", "Uzbekistan"}, {"UN", "UQ", "Kazakhstan"}, {"UR", "UZ", "Ukraine"},
    {"V2", "Antigua and Barbuda"}, {"V3", "Belize"}, {"V4", "Saint Kitts and Nevis"},
    {"V5", "Namibia"}, {"V6", "Micronesia"}, {"V7", "Marshall Islands"}, {"V8", "Brunei"},
    {"VA", "VG", "Canada"}, {"VH", "VN", "Australia"}, {"VO", "Canada"},
    {"VR", "Hong Kong"}, {"VT", "VW", "India"}, {"VX", "VY", "Canada"}, {"VZ", "Australia"},
    {"XA", "XI", "Mexico"}, {"XJ", "XO", "Canada"}, {"XP", "Greenland"}, {"XQ", "XR", "Chile"},
    {"XS", "China"}, {"XT", "Burkina Faso"}, {"XU", "Cambodia"}, {"XV", "Vietnam"},
    {"XW", "Laos"}, {"XX", "Macao"}, {"XY", "XZ", "Myanmar"},
    {"Y2", "Y9", "Germany"}, {"YA", "Afghanistan"}, {"YB", "YH", "Indonesia"}, {"YI", "Iraq"},
    {"YJ", "Vanuatu"}, {"YK", "Syria"}, {"YL", "Latvia"}, {"YM", "Türkiye"}, {"YN", "Nicaragua"},
    {"YO", "YR", "Romania"}, {"YS", "El Salvador"}, {"YT", "YU", "Serbia"}, {"YV", "YY", "Venezuela"},
    {"Z2", "Zimbabwe"}, {"Z3", "North Macedonia"}, {"Z6", "Kosovo"}, {"Z8", "South Sudan"},
    {"ZA", "Albania"}, {"ZB", "Gibraltar"}, {"ZF", "Cayman Islands"}, {"ZJ", "Jersey"},
    {"ZK", "ZM", "New Zealand"}, {"ZP", "Paraguay"}, {"ZR", "ZU", "South Africa"}, {"ZV", "ZZ", "Brazil"},
};
static_assert(std::ranges::is_sorted(series, {}, &Series::first));

struct Prefix {
    Text key, country;
};
// More-specific prefixes precede their parents. Do not split territories whose
// calls share a prefix without reliable further information (e.g. JD1, TX/TO).
constexpr Prefix territories[] = {
    {"1A0", "Sovereign Military Order of Malta"}, {"3B6", "Agalega and Saint Brandon"},
    {"3B7", "Agalega and Saint Brandon"}, {"3B9", "Rodrigues"}, {"3C0", "Annobón"}, {"3DA", "Eswatini"},
    {"4U1ITU", "ITU Headquarters"}, {"4U1UN", "United Nations Headquarters"},
    {"9M6", "East Malaysia"}, {"9M8", "East Malaysia"}, {"9W6", "East Malaysia"}, {"9W8", "East Malaysia"},
    {"CY0", "Sable Island"}, {"CY9", "Saint Paul Island"},
    {"CT3", "Madeira"}, {"CS3", "Madeira"}, {"CR9", "Madeira"}, {"CT8", "Azores"}, {"CU", "Azores"},
    {"FG", "Guadeloupe"}, {"FH", "Mayotte"}, {"FJ", "Saint Barthélemy"}, {"FK", "New Caledonia"},
    {"FM", "Martinique"}, {"FO", "French Polynesia"}, {"FP", "Saint Pierre and Miquelon"},
    {"FR", "Réunion"}, {"FS", "Saint Martin"}, {"FT", "French Southern and Antarctic Lands"},
    {"FW", "Wallis and Futuna"}, {"FY", "French Guiana"},
    {"HB0", "Liechtenstein"}, {"HC8", "Galápagos Islands"}, {"HD8", "Galápagos Islands"},
    {"IM0", "Sardinia"}, {"IS0", "Sardinia"}, {"OH0", "Åland Islands"}, {"OJ0", "Market Reef"},
    {"OY", "Faroe Islands"}, {"OX", "Greenland"},
    {"PJ2", "Curaçao"}, {"PJ4", "Bonaire"}, {"PJ5", "Sint Eustatius"}, {"PJ6", "Saba"}, {"PJ7", "Sint Maarten"},
    {"R1FJ", "Franz Josef Land"},
    {"SV5", "Dodecanese"}, {"SV9", "Crete"}, {"TI9", "Cocos Island"},
    {"VK9C", "Cocos (Keeling) Islands"}, {"VK9L", "Lord Howe Island"}, {"VK9M", "Mellish Reef"},
    {"VK9N", "Norfolk Island"}, {"VK9W", "Willis Island"}, {"VK9X", "Christmas Island"},
    {"VP2E", "Anguilla"}, {"VP2M", "Montserrat"}, {"VP2V", "British Virgin Islands"},
    {"VP5", "Turks and Caicos Islands"}, {"VP6", "Pitcairn Islands"}, {"VP8", "UK South Atlantic territories"},
    {"VP9", "Bermuda"}, {"VQ9", "Chagos Islands"},
    {"ZC4", "UK Sovereign Base Areas on Cyprus"}, {"ZD7", "Saint Helena"}, {"ZD8", "Ascension Island"},
    {"ZD9", "Tristan da Cunha and Gough Island"}, {"ZK3", "Tokelau"}, {"ZL7", "Chatham Islands"},
    {"ZL8", "Kermadec Islands"}, {"ZL9", "New Zealand Subantarctic Islands"}, {"ZS8", "Prince Edward Islands"},
};

bool named_portable_prefix(Text part) {
    return operating_prefix(part) &&
           std::ranges::any_of(territories, [part](const Prefix& entry) { return is(part, entry.key); });
}

Text prefix_country(Text call, bool portable) {
    for (const auto& entry : territories)
        if (starts(call, entry.key)) return entry.country;

    const char a = upper(call.front());
    const char b = call.size() > 1 ? upper(call[1]) : '\0';
    const char c = call.size() > 2 ? upper(call[2]) : '\0';
    const char pair[]{a, b};
    const Text key(pair, 2);

    if (a == 'K' || a == 'N' || a == 'W' || (a == 'A' && b >= 'A' && b <= 'L')) {
        // FCC Amateur Call Sign Systems: geographic numerals and reserved series.
        // https://www.fcc.gov/wireless/bureau-divisions/mobility-division/amateur-radio-service/amateur-call-sign-systems
        if (b == 'L' && (digit(c) || (portable && !c))) return "Alaska";
        if (b == 'H' && digit(c)) {
            constexpr Text pacific[] = {"Northern Mariana Islands", "Baker and Howland Islands", "Guam",
                "Johnston Island", "Midway Island", "Palmyra and Jarvis Islands", "Hawaii", "Hawaii",
                "American Samoa", "Wake Island"};
            if (call.size() > 3 && upper(call[3]) == 'K') {
                if (c == '5') return "Kingman Reef";
                if (c == '7') return "Kure Island";
            }
            return pacific[c - '0'];
        }
        if (a != 'A' && b == 'P' && c >= '1' && c <= '5') {
            constexpr Text caribbean[] = {"Navassa Island", "US Virgin Islands", "Puerto Rico", "Puerto Rico", "Desecheo Island"};
            return caribbean[c - '1'];
        }
        if (starts(call, "KG4") && ((call.size() == 5 && alpha(call[3]) && alpha(call[4])) ||
                                    (portable && call.size() == 3)))
            return "Guantanamo Bay";
        if (key == "KC" && c == '4' && call.size() == 6 &&
            ((starts(call, "KC4AA") && upper(call[5]) <= 'F') || starts(call, "KC4US")))
            return "Antarctica";
        return "United States";
    }

    if (a == 'G' || a == 'M' || a == '2') {
        // UK clubs can use alternate regional secondary locators.
        if (a != '2') {
            switch (b) {
            case 'C': return "Wales";
            case 'H': return "Jersey";
            case 'N': return "Northern Ireland";
            case 'P': return "Guernsey";
            case 'S': return "Scotland";
            case 'T': return "Isle of Man";
            }
        }
        switch (b) {
        case 'D': return "Isle of Man";
        case 'E': return "England";
        case 'I': return "Northern Ireland";
        case 'J': return "Jersey";
        case 'M': return "Scotland";
        case 'U': return "Guernsey";
        case 'W': return "Wales";
        default: if (a != '2') return "England";
        }
    }
    if (a == 'E' && b >= 'A' && b <= 'H') {
        if (c == '6') return "Balearic Islands";
        if (c == '8') return "Canary Islands";
        if (c == '9') return "Ceuta and Melilla";
    }
    if (a == 'B') return (b >= 'M' && b <= 'Q') || (b >= 'U' && b <= 'X') ? "Taiwan" : "China";
    if (a == 'F') return "France";
    if (a == 'I') return "Italy";
    if (a == 'R' || (a == 'U' && (digit(b) || !b))) return "Russia";
    if (key == "TO" || key == "TX" || key == "PJ") return {}; // shared overseas prefixes
    const auto rule = std::ranges::upper_bound(series, key, {}, &Series::first);
    if (rule != std::begin(series) && key <= (rule - 1)->last) return (rule - 1)->country;
    return {};
}

std::string name(const Call& call) {
    if (call.mobile_without_country) return {};
    return std::string(call.prefix.empty() ? prefix_country(call.base, false) : prefix_country(call.prefix, true));
}

std::string normalized(Text text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), upper);
    return result;
}

Station reported(Text call, Text grid = {}) {
    call = unbracket(call);
    if (const auto parts = split_call(call)) return {normalized(call), normalized(grid), name(*parts)};
    return {};
}

bool cq_selector(Text word) {
    return !word.empty() && ((word.size() <= 4 && std::ranges::all_of(word, alpha)) ||
           (word.size() == 3 && std::ranges::all_of(word, digit)));
}

bool placeholder(Text text) { return text == "<...>" || text == "<....>"; }

bool signal_report(Text text) {
    if (!text.empty() && upper(text.front()) == 'R') text.remove_prefix(1);
    if (text.size() != 3 || !digit(text[1]) || !digit(text[2])) return false;
    const auto magnitude = text.substr(1);
    return (text.front() == '+' && magnitude <= "49") || (text.front() == '-' && magnitude <= "50");
}

bool rtty_exchange(Text report, Text exchange) {
    if (report.size() != 3 || report[0] != '5' || report[1] < '2' || report[1] > '9' || report[2] != '9')
        return false;
    return (exchange.size() == 2 && std::ranges::all_of(exchange, alpha)) ||
           (exchange.size() == 4 && std::ranges::all_of(exchange, digit)) ||
           (exchange.size() == 3 && upper(exchange[0]) == 'X' && digit(exchange[1]) && digit(exchange[2]));
}

Station ft_station(Text text) {
    // WSJT-X protocol guide: CQ [modifier] TX, or RX TX [R] field. The
    // pinned FT decoder renders these positions, with <...> for unresolved hashes.
    // https://github.com/WSJTX/wsjtx/blob/master/doc/user_guide/en/protocols.adoc
    Text to = word(text);
    const bool thanks = is(to, "TU;");
    if (thanks) to = word(text);
    Text from = word(text);
    if (is(to, "CQ")) {
        if (cq_selector(from)) from = word(text);
    } else if (!is(to, "DE") && !is(to, "QRZ") && !placeholder(to) && !split_call(unbracket(to))) {
        return {};
    }
    // Standard FT locators are four characters. A plain grid-like token in
    // the sender position is ambiguous with an extended special-event call.
    if (placeholder(from) || maidenhead(from)) return {};
    Text field = word(text);
    const bool roger = is(field, "R");
    if (roger) field = word(text);
    const Text exchange = word(text);
    if (thanks || !exchange.empty()) {
        if (!word(text).empty() || !rtty_exchange(field, exchange)) return {};
        return reported(from);
    }
    if (field.size() == 4 && !is(field, "RR73") && maidenhead(field)) return reported(from, field);
    if ((field.empty() && !roger) || is(field, "RR73") || is(field, "RRR") || is(field, "73") || signal_report(field))
        return reported(from);
    return {};
}

bool wspr_power(Text text) {
    if (text.empty() || text.size() > 2 || !std::ranges::all_of(text, digit)) return false;
    const char last = text.back();
    return (text.size() == 1 || text.front() < '6' || text == "60") &&
           (last == '0' || last == '3' || last == '7');
}

Station wspr_station(Text text) {
    const Text call = word(text);
    const Text second = word(text);
    const Text third = word(text);
    if (!word(text).empty()) return {};
    const bool bracketed = unbracket(call).size() != call.size();
    const bool compound = call.find('/') != Text::npos;
    if (third.empty() && compound && !bracketed && wspr_power(second)) return reported(call);
    // Type 3 includes an angle-bracketed resolved hash; an unresolved hash
    // has no transmitter identity and must not create a map point by itself.
    if (((second.size() == 4 && !compound) || (bracketed && (second.size() == 4 || second.size() == 6))) &&
        wspr_power(third) && maidenhead(second)) return reported(call, second);
    return {};
}

Station js8_station(Text text) {
    // DecodedText from gfsk8-modem-clean renders a known sender as CALL:.
    // Only the fixed @HB and @ALLCALL broadcast headers carry a locator; any
    // grid-like tokens in directed commands or the free-text body are ignored.
    const auto colon = text.find(':');
    if (colon == Text::npos) return {};
    const Text call = text.substr(0, colon);
    text.remove_prefix(colon + 1);
    if (!text.empty() && space.find(text.front()) == Text::npos) return {};
    const Text group = word(text);
    Text kind = word(text);
    if (is(group, "@HB") && is(kind, "HEARTBEAT")) {
        const Text grid = word(text);
        if (grid.size() == 4 && word(text).empty() && maidenhead(grid)) return reported(call, grid);
    } else if (is(group, "@ALLCALL") && is(kind, "CQ")) {
        kind = word(text);
        if (is(kind, "CQ")) {
            kind = word(text);
            if (is(kind, "CQ")) kind = word(text);
        } else if (is(kind, "DX") || is(kind, "QRP") || is(kind, "CONTEST") ||
                   is(kind, "FIELD") || is(kind, "FD")) {
            kind = word(text);
        }
        if (kind.size() == 4 && word(text).empty() && maidenhead(kind)) return reported(call, kind);
    }
    return reported(call);
}

} // namespace

Station station(Mode mode, Text text) {
    switch (mode) {
    case Mode::FT8: case Mode::FT4: return ft_station(text);
    case Mode::WSPR: return wspr_station(text);
    case Mode::JS8: case Mode::JS8Slow: case Mode::JS8Fast: case Mode::JS8Turbo: return js8_station(trim(text));
    default: return {};
    }
}

bool mentions_callsign(Text text) {
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && !std::isalnum(static_cast<unsigned char>(text[i]))) ++i;
        size_t j = i;
        bool letter = false, digit = false;
        while (j < text.size() && (std::isalnum(static_cast<unsigned char>(text[j])) || text[j] == '/')) {
            letter |= std::isalpha(static_cast<unsigned char>(text[j])) != 0;
            digit |= std::isdigit(static_cast<unsigned char>(text[j])) != 0;
            ++j;
        }
        const auto token = text.substr(i, j - i);
        if (token.size() >= 4 && token.size() <= 10 && letter && digit && !country_of(token).empty()) return true;
        i = j;
    }
    return false;
}

std::string country_of(Text call) {
    if (const auto parts = split_call(unbracket(trim(call)))) return name(*parts);
    return {};
}

std::optional<Point> maidenhead(Text grid) {
    if (grid.size() != 4 && grid.size() != 6 && grid.size() != 8) return {};
    // IARU R1 VHF Handbook, The Locator System: longitude is the first
    // character of each pair, with subdivisions of 18, 10, 24 and 10.
    // https://www.iaru-r1.org/wp-content/uploads/2026/02/VHF_Handbook_V10_03_final.pdf
    constexpr int radix[]{18, 10, 24, 10};
    double lon = -180, lat = -90, width = 360, height = 180;
    for (std::size_t i = 0; i < grid.size() / 2; ++i) {
        const char base = i % 2 == 0 ? 'A' : '0';
        const int x = upper(grid[i * 2]) - base;
        const int y = upper(grid[i * 2 + 1]) - base;
        if (x < 0 || x >= radix[i] || y < 0 || y >= radix[i]) return {};
        width /= radix[i];
        height /= radix[i];
        lon += width * x;
        lat += height * y;
    }
    return Point{lat + height / 2, lon + width / 2};
}

double distance_km(Point from, Point to) {
    constexpr double earth_km = 6371.0088; // IUGG mean Earth radius
    constexpr double radians = std::numbers::pi / 180;
    const double dlat = std::sin((to.lat - from.lat) * (radians / 2));
    const double dlon = std::sin(std::remainder(to.lon - from.lon, 360) * (radians / 2));
    const double a = dlat * dlat + std::cos(from.lat * radians) * std::cos(to.lat * radians) * dlon * dlon;
    return 2 * earth_km * std::asin(std::sqrt(std::clamp(a, 0.0, 1.0)));
}

int band_meters(int hz, int region) {
    if (region < 0 || region > 3) return 0;
    // Inclusive receive-band labels, not mode subbands or national permissions.
    // ITU 2026 Amateur Services Handbook table 2.1, and the IARU R1 160 m plan
    // (1810–2000 kHz reception envelope includes national extensions).
    // https://www.itu.int/dms_pub/itu-r/opb/hdb/R-HDB-52-2026-PDF-E.pdf
    // https://www.iaru-r1.org/wp-content/uploads/2021/06/hf_r1_bandplan.pdf
    struct Band { int meters, low, high; unsigned regions = 0b111; };
    constexpr Band bands[] = {
        {2200, 135'700, 137'800}, {630, 472'000, 479'000},
        {160, 1'810'000, 2'000'000, 0b001}, {160, 1'800'000, 2'000'000, 0b110},
        {80, 3'500'000, 3'800'000, 0b001}, {80, 3'500'000, 4'000'000, 0b010},
        {80, 3'500'000, 3'900'000, 0b100}, {60, 5'351'500, 5'366'500},
        {40, 7'000'000, 7'200'000, 0b101}, {40, 7'000'000, 7'300'000, 0b010},
        {30, 10'100'000, 10'150'000}, {20, 14'000'000, 14'350'000},
        {17, 18'068'000, 18'168'000}, {15, 21'000'000, 21'450'000},
        {12, 24'890'000, 24'990'000}, {10, 28'000'000, 29'700'000},
        {6, 50'000'000, 52'000'000, 0b001}, {6, 50'000'000, 54'000'000, 0b110},
        {2, 144'000'000, 146'000'000, 0b001}, {2, 144'000'000, 148'000'000, 0b110},
    };
    const unsigned regions = region ? 1u << (region - 1) : 0b111;
    for (const auto& band : bands)
        if ((band.regions & regions) && hz >= band.low && hz <= band.high) return band.meters;
    return 0;
}

} // namespace zdx
