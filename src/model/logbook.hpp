#pragma once
#include "core/discovery.hpp"
#include "core/station.hpp"
#include <set>

namespace zdx {
struct Report {
    int64_t seq = 0, tick = 0;
    std::string id, receiver, text;
    std::optional<Point> antenna;
    int dial = 0;
    Mode mode{};
    float hz = 0;
    Station tx;
    std::optional<double> km;
};
struct LogFilter {
    std::string query, receiver_id;
    int band = 0;
    std::optional<Mode> mode;
    int offset = 0;
};
struct Site {
    std::string receiver;
    std::optional<Point> antenna;
    int reports = 0, stations = 0;
    std::optional<double> longest;
    std::string farthest;
};
struct LogPage {
    std::vector<Report> rows;
    std::vector<Site> sites;
    int total = 0, stations = 0;
};
inline constexpr int log_page_size = 32;
// Run in the history reader, never on the display thread. No writer state shared.
LogPage read_log(const std::filesystem::path& db, const LogFilter& filter, std::stop_token stop = {});
std::set<std::string> known_countries(const std::filesystem::path& db);
}
