#include "core/country.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>

namespace zdx {
namespace {
constexpr std::string_view magic = "# ZeroDX countries v1 ";
constexpr int cells_lat = 180, cells_lon = 360;
constexpr size_t cell_count = size_t(cells_lat) * cells_lon;
constexpr double km_per_deg = 111.195;
constexpr double nearest_km = 30.0;
// Quantized coordinates in thousandths of a degree, from the asset format.
constexpr int32_t lat_limit = 90 * 1000;
constexpr int32_t lon_limit = 180 * 1000;
constexpr size_t max_file_bytes = 8 * 1024 * 1024;
constexpr uint32_t max_countries = 1000;
constexpr uint32_t max_points = 2'000'000;
constexpr uint64_t max_cell_entries = 4'000'000;

struct Reader {
    const char* data = nullptr;
    size_t size = 0, pos = 0;

    size_t remaining() const { return size - pos; }
    bool u8(uint8_t& v) {
        if (remaining() < 1) return false;
        v = static_cast<uint8_t>(data[pos++]);
        return true;
    }
    bool u16(uint16_t& v) {
        if (remaining() < 2) return false;
        v = uint16_t(static_cast<uint8_t>(data[pos]) | (uint16_t(static_cast<uint8_t>(data[pos + 1])) << 8));
        pos += 2;
        return true;
    }
    bool u32(uint32_t& v) {
        if (remaining() < 4) return false;
        v = uint32_t(static_cast<uint8_t>(data[pos])) |
            (uint32_t(static_cast<uint8_t>(data[pos + 1])) << 8) |
            (uint32_t(static_cast<uint8_t>(data[pos + 2])) << 16) |
            (uint32_t(static_cast<uint8_t>(data[pos + 3])) << 24);
        pos += 4;
        return true;
    }
    bool i32(int32_t& v) {
        uint32_t u = 0;
        if (!u32(u)) return false;
        v = static_cast<int32_t>(u);
        return true;
    }
    bool varint(uint32_t& v) {
        uint32_t out = 0;
        for (int i = 0; i < 5; ++i) {
            uint8_t b = 0;
            if (!u8(b)) return false;
            if (i == 4 && (b & 0xF0)) return false; // more than 32 bits
            out |= uint32_t(b & 0x7F) << (7 * i);
            if (!(b & 0x80)) {
                v = out;
                return true;
            }
        }
        return false;
    }
};

int cell_row(double lat) {
    const int r = static_cast<int>(std::floor(lat + 90.0));
    return std::clamp(r, 0, cells_lat - 1);
}
int cell_col(double lon) {
    const int c = static_cast<int>(std::floor(lon + 180.0));
    return std::clamp(c, 0, cells_lon - 1);
}
int32_t unzigzag(uint32_t v) {
    return static_cast<int32_t>((v >> 1) ^ (0u - (v & 1u)));
}
}

std::optional<CountryMap> CountryMap::load(const std::filesystem::path& path) {
    std::error_code ec;
    const auto file_size = std::filesystem::file_size(path, ec);
    if (ec || file_size < 32 || file_size > max_file_bytes) return std::nullopt;
    std::string data(size_t(file_size), '\0');
    std::ifstream in(path, std::ios::binary);
    if (!in || !in.read(data.data(), std::streamsize(file_size))) return std::nullopt;

    const size_t newline = data.find('\n');
    if (newline == std::string::npos || newline > 300 ||
        std::string_view(data).substr(0, newline).starts_with(magic) == false)
        return std::nullopt;

    Reader rd{data.data(), data.size(), newline + 1};
    uint32_t country_count = 0;
    if (!rd.u32(country_count) || country_count == 0 || country_count > max_countries)
        return std::nullopt;

    struct Parsed {
        Country country;
        std::vector<Poly> polys;
    };
    std::vector<Parsed> parsed;
    parsed.reserve(country_count);
    std::unordered_set<std::string> codes;
    codes.reserve(country_count * 2);
    CountryMap out;
    uint64_t total_points = 0;

    for (uint32_t ci = 0; ci < country_count; ++ci) {
        uint8_t code_len = 0, name_len = 0;
        if (!rd.u8(code_len) || code_len != 2 || rd.remaining() < 2) return std::nullopt;
        std::string code(2, '\0');
        for (char& ch : code) {
            uint8_t b = 0;
            if (!rd.u8(b) || b < 'A' || b > 'Z') return std::nullopt;
            ch = static_cast<char>(b);
        }
        if (!codes.insert(code).second) return std::nullopt;
        if (!rd.u8(name_len) || name_len < 1 || name_len > 96 || rd.remaining() < name_len)
            return std::nullopt;
        std::string name(size_t(name_len), '\0');
        for (char& ch : name) {
            uint8_t b = 0;
            if (!rd.u8(b) || b < 0x20 || b == 0x7F) return std::nullopt;
            ch = static_cast<char>(b);
        }

        Parsed item;
        item.country.code = std::move(code);
        item.country.name = std::move(name);
        uint16_t poly_count = 0;
        if (!rd.u16(poly_count) || poly_count == 0 || poly_count > 4096) return std::nullopt;
        item.polys.reserve(poly_count);

        for (uint16_t pi = 0; pi < poly_count; ++pi) {
            uint16_t ring_count = 0;
            if (!rd.u16(ring_count) || ring_count == 0 || ring_count > 4096) return std::nullopt;
            Poly poly{};
            poly.first_ring = uint32_t(out.rings_.size());
            poly.ring_count = ring_count;
            poly.country = uint16_t(ci); // remapped after sorting by name
            poly.min_lat = poly.min_lon = std::numeric_limits<double>::infinity();
            poly.max_lat = poly.max_lon = -std::numeric_limits<double>::infinity();

            for (uint16_t ri = 0; ri < ring_count; ++ri) {
                uint32_t point_count = 0;
                if (!rd.u32(point_count) || point_count < 4 || point_count > max_points) return std::nullopt;
                if (total_points + point_count > max_points) return std::nullopt;
                // First point is 8 bytes, every delta at least one byte per axis.
                if (rd.remaining() < 8 + 2ull * (point_count - 1)) return std::nullopt;
                int32_t first_lat = 0, first_lon = 0;
                if (!rd.i32(first_lat) || !rd.i32(first_lon) ||
                    first_lat < -lat_limit || first_lat > lat_limit ||
                    first_lon < -lon_limit || first_lon > lon_limit)
                    return std::nullopt;
                const uint32_t first = uint32_t(out.points_.size());
                int32_t prev_lat = first_lat, prev_lon = first_lon;
                auto add_point = [&](int32_t lat_m, int32_t lon_m) {
                    const Pt p{float(lat_m) / 1000.0f, float(lon_m) / 1000.0f};
                    out.points_.push_back(p);
                    poly.min_lat = std::min(poly.min_lat, double(p.lat));
                    poly.max_lat = std::max(poly.max_lat, double(p.lat));
                    poly.min_lon = std::min(poly.min_lon, double(p.lon));
                    poly.max_lon = std::max(poly.max_lon, double(p.lon));
                };
                add_point(first_lat, first_lon);
                for (uint32_t j = 1; j < point_count; ++j) {
                    uint32_t vlat = 0, vlon = 0;
                    if (!rd.varint(vlat) || !rd.varint(vlon)) return std::nullopt;
                    const int64_t lat = int64_t(prev_lat) + unzigzag(vlat);
                    const int64_t lon = int64_t(prev_lon) + unzigzag(vlon);
                    if (lat < -lat_limit || lat > lat_limit || lon < -lon_limit || lon > lon_limit)
                        return std::nullopt;
                    prev_lat = int32_t(lat);
                    prev_lon = int32_t(lon);
                    add_point(prev_lat, prev_lon);
                }
                if (prev_lat != first_lat || prev_lon != first_lon) return std::nullopt;
                out.rings_.push_back(Ring{first, point_count});
                total_points += point_count;
            }
            item.polys.push_back(poly);
        }
        parsed.push_back(std::move(item));
    }
    if (rd.pos != rd.size) return std::nullopt; // trailing bytes

    std::sort(parsed.begin(), parsed.end(), [](const Parsed& a, const Parsed& b) {
        if (a.country.name != b.country.name) return a.country.name < b.country.name;
        return a.country.code < b.country.code;
    });

    out.countries_.reserve(parsed.size());
    out.by_code_.reserve(parsed.size() * 2);
    out.polys_.reserve([&] {
        size_t n = 0;
        for (const auto& item : parsed) n += item.polys.size();
        return n;
    }());
    for (size_t i = 0; i < parsed.size(); ++i) {
        for (Poly p : parsed[i].polys) {
            p.country = uint16_t(i);
            out.polys_.push_back(p);
        }
        out.countries_.push_back(std::move(parsed[i].country));
        out.by_code_.emplace(out.countries_.back().code, uint32_t(i));
    }
    parsed.clear();
    parsed.shrink_to_fit();

    // Build segment endpoints (one per ring edge) and a 1 degree cell index.
    out.segments_.reserve(out.points_.size() - out.rings_.size());
    for (const Poly& poly : out.polys_)
        for (uint32_t k = 0; k < poly.ring_count; ++k) {
            const Ring& ring = out.rings_[poly.first_ring + k];
            for (uint32_t a = ring.first; a + 1 < ring.first + ring.count; ++a)
                out.segments_.push_back(Segment{a, poly.country});
        }

    std::vector<uint32_t> counts(cell_count, 0);
    uint64_t entries = 0;
    auto segment_cells = [&](const Segment& s, auto&& visit) {
        const Pt& p = out.points_[s.a];
        const Pt& q = out.points_[s.a + 1];
        const int r0 = cell_row(std::min(p.lat, q.lat));
        const int r1 = cell_row(std::max(p.lat, q.lat));
        const int c0 = cell_col(std::min(p.lon, q.lon));
        const int c1 = cell_col(std::max(p.lon, q.lon));
        for (int r = r0; r <= r1; ++r)
            for (int c = c0; c <= c1; ++c) visit(size_t(r) * cells_lon + c);
    };
    for (const Segment& s : out.segments_) {
        uint64_t n = 0;
        segment_cells(s, [&](size_t) { ++n; });
        entries += n;
        if (entries > max_cell_entries) return std::nullopt;
        segment_cells(s, [&](size_t cell) { ++counts[cell]; });
    }
    out.cell_offsets_.assign(cell_count + 1, 0);
    for (size_t i = 0; i < cell_count; ++i)
        out.cell_offsets_[i + 1] = out.cell_offsets_[i] + counts[i];
    out.cell_segments_.assign(out.cell_offsets_.back(), 0);
    std::vector<uint32_t> cursor(out.cell_offsets_.begin(), out.cell_offsets_.end() - 1);
    for (size_t i = 0; i < out.segments_.size(); ++i)
        segment_cells(out.segments_[i], [&](size_t cell) {
            out.cell_segments_[cursor[cell]++] = uint32_t(i);
        });
    return out;
}

const Country* CountryMap::find(std::string_view code) const {
    const auto it = by_code_.find(std::string(code));
    return it == by_code_.end() ? nullptr : &countries_[it->second];
}

const Country* CountryMap::at(double lat, double lon) const {
    if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90.0 || lat > 90.0 ||
        lon < -180.0 || lon > 180.0)
        return nullptr;
    const Pt* pts = points_.data();

    // Land first: bounding-box prefilter per polygon, then even-odd over all
    // rings of the polygon so holes subtract.
    for (const Poly& poly : polys_) {
        if (lat < poly.min_lat || lat > poly.max_lat || lon < poly.min_lon || lon > poly.max_lon)
            continue;
        bool inside = false;
        for (uint32_t k = 0; k < poly.ring_count; ++k) {
            const Ring& ring = rings_[poly.first_ring + k];
            const Pt* ring_pts = pts + ring.first;
            bool hit = false;
            for (uint32_t i = 0, j = ring.count - 1; i < ring.count; j = i++) {
                const double yi = ring_pts[i].lat, xi = ring_pts[i].lon;
                const double yj = ring_pts[j].lat, xj = ring_pts[j].lon;
                if ((yi > lat) != (yj > lat)) {
                    const double x = xi + (lat - yi) * (xj - xi) / (yj - yi);
                    if (lon < x) hit = !hit;
                }
            }
            if (hit) inside = !inside;
        }
        if (inside) return &countries_[poly.country];
    }

    // Offshore: nearest border within 30 km, using the segment cell index.
    const double cos_lat = std::cos(lat * 3.14159265358979323846 / 180.0);
    const double dlat = nearest_km / km_per_deg;
    double dlon = cos_lat > 1e-6 ? nearest_km / (km_per_deg * cos_lat) : 180.0;
    if (dlon > 180.0) dlon = 180.0;
    const int r0 = cell_row(std::max(-90.0, lat - dlat));
    const int r1 = cell_row(std::min(90.0, lat + dlat));
    const double lo = lon - dlon, hi = lon + dlon;
    std::pair<int, int> ranges[2];
    int range_count = 0;
    if (hi - lo >= 360.0) {
        ranges[range_count++] = {0, cells_lon - 1};
    } else if (lo < -180.0) {
        ranges[range_count++] = {cell_col(lo + 360.0), cells_lon - 1};
        ranges[range_count++] = {0, cell_col(hi)};
    } else if (hi > 180.0) {
        ranges[range_count++] = {cell_col(lo), cells_lon - 1};
        ranges[range_count++] = {0, cell_col(hi - 360.0)};
    } else {
        ranges[range_count++] = {cell_col(lo), cell_col(hi)};
    }

    const double kx = km_per_deg * cos_lat;
    double best2 = nearest_km * nearest_km;
    int best_country = -1;
    for (int r = r0; r <= r1; ++r) {
        for (int ri = 0; ri < range_count; ++ri) {
            for (int c = ranges[ri].first; c <= ranges[ri].second; ++c) {
                const size_t cell = size_t(r) * cells_lon + size_t(c);
                for (uint32_t k = cell_offsets_[cell]; k < cell_offsets_[cell + 1]; ++k) {
                    const Segment& seg = segments_[cell_segments_[k]];
                    const Pt& pa = pts[seg.a];
                    const Pt& pb = pts[seg.a + 1];
                    const double ax = (pa.lon - lon) * kx, ay = (pa.lat - lat) * km_per_deg;
                    const double bx = (pb.lon - lon) * kx, by = (pb.lat - lat) * km_per_deg;
                    const double dx = bx - ax, dy = by - ay;
                    const double den = dx * dx + dy * dy;
                    const double t = den > 0 ? std::clamp(-(ax * dx + ay * dy) / den, 0.0, 1.0) : 0.0;
                    const double ex = ax + t * dx, ey = ay + t * dy;
                    const double d2 = ex * ex + ey * ey;
                    if (d2 < best2) {
                        best2 = d2;
                        best_country = seg.country;
                    }
                }
            }
        }
    }
    return best_country >= 0 ? &countries_[size_t(best_country)] : nullptr;
}
}
