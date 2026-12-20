#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace zdx {
struct ScheduleMatch { std::string service, station; int hz; };
struct CatalogInfo { std::string name, version; int64_t updated; int entries; };
class Schedule {
public:
    // root: configuration folder (schedules.json, optional newer eibi.tsv);
    // bundled: the packaged eibi.tsv, empty for none.
    explicit Schedule(const std::filesystem::path& root, const std::filesystem::path& bundled = {});
    std::vector<ScheduleMatch> likely(int hz, int64_t utc) const;
    std::vector<CatalogInfo> catalogs;
    std::string warning;
private:
    struct Row { int hz, days, begin, end; int64_t first, last; std::string service, station; };
    std::vector<Row> rows;
};
}
