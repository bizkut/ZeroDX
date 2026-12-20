#include "controller.hpp"
#include <algorithm>
#include <charconv>
#include <ctime>
#include <cstdio>

namespace zdx {
using namespace std::chrono_literals;
namespace {
int cycle(int pos, int step, int count) { return count ? (pos + step + count) % count : 0; }
std::string position(Point p) {
    char out[56];
    std::snprintf(out, sizeof out, "%.3f, %.3f", p.lat, p.lon);
    return out;
}
}

void Controller::init_dx() {
    auto& dx = model.dx;
    dx.schedule.emplace(options.root, ZDX_EIBI_PATH);
    dx.hunter.watch(store.get("hunter.watch"));
    dx.hunter.new_countries = store.get("hunter.new", "1") == "1";
    const auto bands = store.get("hunter.bands", "7");
    std::from_chars(bands.data(), bands.data()+bands.size(), dx.hunter.bands);
    baseline = std::async(std::launch::async, known_countries, options.root / "radio.db");
}

void Controller::load_log() {
    auto& dx = model.dx;
    dx.row = dx.site = 0;
    dx.loading = dirty = true;
    dx.log = {};
    // Never join an obsolete query on a key press. The next tick starts only
    // the latest request after the previous read has actually stopped.
    if (reading.valid()) {
        stop_read.request_stop();
        reload = true;
        return;
    }
    reload = false;
    stop_read = {};
    reading = std::async(std::launch::async, read_log, options.root / "radio.db", dx.filter, stop_read.get_token());
}

void Controller::rotate(bool next) {
    auto& m = model;
    change(m.dx.hunter.tune(m.search, Clock::now(), next));
    if (m.page == Page::Decode) m.page = Page::Radio;
}

void Controller::process_dx(Clock::time_point now) {
    auto& m = model;
    auto& dx = m.dx;
    auto& hunt = dx.hunter;
    if (hunt.expired(now)) {
        change(m.search.cancel());
        open(Page::Home);
        notify("DX Hunter: session expired");
    } else if (hunt.due(m.search, now)) rotate(true);
    if (baseline.valid() && baseline.wait_for(0s) == std::future_status::ready) {
        auto seen = baseline.get();
        hunt.countries.merge(seen);
        dx.history_ready = dirty = true;
    }
    if (reading.valid() && reading.wait_for(0s) == std::future_status::ready) {
        dx.loading = false;
        dirty = true;
        auto page = reading.get();
        if (reload) load_log();
        else if (page.rows.empty() && dx.filter.offset > 0) { dx.filter.offset = 0; load_log(); }
        else dx.log = std::move(page);
    }
    if (m.page == Page::Lookup && dx.frequency && std::time(nullptr) != dx.as_of) {
        identify();
        dirty = true;
    }
}

void Controller::identify() {
    auto& dx = model.dx;
    dx.as_of = std::time(nullptr);
    dx.frequency = 0;
    dx.note.clear();
    const auto& value = dx.lookup;
    int hz = 0;
    auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), hz);
    if (ec == std::errc{} && end == value.data() + value.size() && hz > 0) {
        dx.frequency = hz;
        const auto band = band_meters(hz, dx.region);
        dx.result = band ? std::to_string(band) + " m amateur" : "Outside listed bands";
        dx.matches = dx.schedule->likely(hz, dx.as_of);
        if (dx.match >= int(dx.matches.size())) dx.match = 0;
    } else if (const auto grid = maidenhead(value)) {
        dx.result = "Grid center: " + position(*grid);
        const auto* pair = model.search.current();
        if (pair && pair->receiver.lat && pair->receiver.lon && model.search.active()) {
            auto distance = distance_km({*pair->receiver.lat, *pair->receiver.lon}, *grid);
            dx.note = "From antenna: ~" + std::to_string(int(distance+.5)) + " km";
        } else dx.note = "No receiving antenna location";
    } else {
        auto country = country_of(value);
        dx.result = country.empty() ? "No prefix match" : country;
        dx.note = "Prefix estimate, not a transmitter fix";
    }
}

bool Controller::dx_key(int c) {
    auto& m = model;
    auto& dx = m.dx;
    auto& hunt = dx.hunter;
    auto& filter = dx.filter;
    if (dx.field != Field::None) {
        if (c == 27) dx.field = Field::None;
        else if (c == 8) { if (!m.entry.empty()) m.entry.pop_back(); }
        else if (c == 13) {
            if (dx.field == Field::Find) {
                filter.query = m.entry;
                filter.offset = 0;
                load_log();
            } else if (dx.field == Field::Watch) {
                hunt.watch(m.entry);
                store.set("hunter.watch", hunt.watched());
            } else {
                dx.lookup = m.entry;
                dx.match = 0;
                identify();
            }
            dx.field = Field::None;
        } else if (c >= 32 && c < 127 && m.entry.size() < 96) {
            m.entry += char(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        }
        return true;
    }
    const bool in_dx = m.page >= Page::Journal;
    if (c == 'j' || c == 'y' || c == 'i') {
        if (!in_dx) {
            dx.origin = m.page == Page::Decode || m.page == Page::Radio ? m.page : Page::Home;
            if (m.waiting) m.waiting = false;
        }
        m.hint.clear();
        if (c == 'j') { m.page = Page::Journal; filter.offset = 0; load_log(); }
        if (c == 'y') {
            m.page = Page::Hunt;
            dx.band = 0;
        }
        if (c == 'i') {
            const bool from_report = m.page == Page::Report;
            m.page = Page::Lookup;
            const auto* pair = m.search.current();
            int dial = pair && m.search.active() ? pair->dial : m.controls.dial;
            dx.lookup = std::to_string(dial ? dial : frequencies(m.controls.mode).front());
            if (from_report && !dx.log.rows[dx.row].tx.call.empty())
                dx.lookup = dx.log.rows[dx.row].tx.call;
            dx.match = 0;
            identify();
        }
        return true;
    }
    if (!in_dx) return false;
    if (c == 27) {
        if (m.page == Page::Sites || m.page == Page::Report) m.page = Page::Journal;
        else if (m.page == Page::Atlas) m.page = dx.atlas_back;
        else if (m.page == Page::Catalogs) m.page = Page::Lookup;
        else if (m.page == Page::Alerts) m.page = Page::Hunt;
        else {
            m.page = dx.origin;
            if (m.page == Page::Decode) m.selected = std::min(m.selected, std::max(0, int(m.rows.size())-1));
            if (m.page == Page::Home) m.selected = 0;
        }
        return true;
    }
    if (c == 'q' || c == 't' || c == 'k' || c == '-' || c == '+' || c == '=') return false;
    const int step = c == 'f' || c == 1001 || c == 'z' || c == 1003 ? -1 :
                     c == 'x' || c == 1002 || c == 'c' || c == 1004 ? 1 : 0;
    const bool across = c == 'z' || c == 'c' || c == 1003 || c == 1004;
    auto input = [&](Field field, std::string initial = {}) { dx.field = field; m.entry = std::move(initial); };
    if (m.page == Page::Journal || m.page == Page::Report) {
        const auto& rows = dx.log.rows;
        if (c == 'g' && !rows.empty()) { dx.atlas_back = m.page; m.page = Page::Atlas; }
        else if (m.page == Page::Report) {
            if (step) dx.row = cycle(dx.row, step, rows.size());
        } else if (c == 13 && !rows.empty()) m.page = Page::Report;
        else if (c == 's' && !dx.log.sites.empty()) m.page = Page::Sites;
        else if (c == '/') input(Field::Find);
        else if (step && !across) dx.row = cycle(dx.row, step, rows.size());
        else if (across && !dx.loading) {
            const int offset = filter.offset + step * log_page_size;
            if (offset >= 0 && offset < dx.log.total) { filter.offset = offset; load_log(); }
        } else if (c == 'a' || c == 'u' || c == 'b' || c == 'm' || c == 'v') {
            if (c == 'a') filter = {};
            if (c == 'm') {
                // All modes, then every mode in operator order.
                const auto at = filter.mode ? std::ranges::find(mode_order, *filter.mode) + 1 : std::begin(mode_order);
                filter.mode = at == std::end(mode_order) ? std::nullopt : std::optional(*at);
            }
            if (c == 'b') {
                constexpr int bands[]{0,20,40,30,17,15,12,10,80,160,60,6,2};
                filter.band = bands[cycle(std::ranges::find(bands, filter.band)-bands, 1, std::size(bands))];
            }
            if (c == 'v') {
                if (!filter.receiver_id.empty()) filter.receiver_id.clear();
                else if (!rows.empty()) filter.receiver_id = rows[dx.row].id;
                else return true;
            }
            filter.offset = 0;
            load_log();
        }
    } else if (m.page == Page::Sites) {
        if (step) dx.site = cycle(dx.site, step, dx.log.sites.size());
    } else if (m.page == Page::Lookup) {
        if (c == 13 || c == '/') input(Field::Identify);
        if (c == 'v') { m.page = Page::Catalogs; dx.catalog = 0; }
        if (c == 'b') { dx.region = (dx.region+1)%4; identify(); }
        if (step) dx.match = cycle(dx.match, step, dx.matches.size());
    } else if (m.page == Page::Catalogs) {
        if (step) dx.catalog = cycle(dx.catalog, step, dx.schedule->catalogs.size());
    } else if (m.page == Page::Alerts) {
        if (step) dx.alert = cycle(dx.alert, step, hunt.alerts.size());
    } else if (m.page == Page::Hunt) {
        auto mode = hunt.active() ? m.search.request.mode : m.controls.mode;
        if (step) dx.band = cycle(dx.band, step, frequencies(mode).size());
        if (c == 'w') input(Field::Watch, hunt.watched());
        if (c == 'v') { hunt.new_countries = !hunt.new_countries; store.set("hunter.new", hunt.new_countries ? "1" : "0"); }
        if (c == 'a') { dx.alert = 0; m.page = Page::Alerts; }
        if (c == ' ') {
            if (hunt.active()) { notify("Stop Hunter to change bands"); return true; }
            hunt.bands ^= 1u << dx.band;
            store.set("hunter.bands", std::to_string(hunt.bands));
        }
        if (c == 13) {
            if (hunt.active()) { change(m.search.cancel()); open(Page::Home); return true; }
            if (!dx.history_ready) { notify("Waiting for station history"); return true; }
            auto utc = std::time(nullptr);
            if (!hunt.begin(m.controls, m.receivers, store.history(utc), utc, Clock::now())) {
                notify(weak_signal(m.controls.mode)?"Need 2 bands on USB or allow_hunt host":"Hunter covers FT8, FT4, JS8, CW and WSPR");
                return true;
            }
            m.waiting = false;
            open(Page::Radio);
            rotate(false);
        }
    }
    return true;
}
} // namespace zdx
