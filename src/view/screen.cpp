#include "screen.hpp"
#include "src/model/softkeys.hpp"
#include "core/hf/hfdl.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <cstdio>
#include <ctime>

namespace zdx {
namespace {
std::string frequency(int hz) {
    if (!hz) return "AUTO";
    char str[32];
    std::snprintf(str, sizeof str, "%d.%03d.%03d", hz / 1000000, hz / 1000 % 1000, hz % 1000);
    return str;
}
std::string clock_text(std::time_t now) {
    std::tm t{};
    gmtime_r(&now, &t);
    char str[16];
    std::strftime(str, sizeof str, "%H:%M:%S", &t);
    return str;
}
const lv_font_t* font(int n) {
    switch (n) {
    case 10: return &lv_font_montserrat_10;
    case 14: return &lv_font_montserrat_14;
    case 16: return &lv_font_montserrat_16;
    case 18: return &lv_font_montserrat_18;
    case 20: return &lv_font_montserrat_20;
    case 24: return &lv_font_montserrat_24;
    default: return &lv_font_montserrat_12;
    }
}
constexpr uint8_t land[] = {
#include "land.inc"
};
}

Screen::Screen(Controller& controller) : vm(controller), m(controller.model) {
    root = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, 320, 170);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    for (auto& b : panels) {
        b = lv_obj_create(root);
        lv_obj_remove_style_all(b);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    }
    image = lv_image_create(root);
    descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
    descriptor.header.w = 320;
    descriptor.header.stride = 320 * 4;
    descriptor.data = reinterpret_cast<const uint8_t*>(pixels.data());
    for (auto& l : lines) {
        l = lv_label_create(root);
        lv_obj_remove_style_all(l);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    }
    lv_subject_add_observer_obj(vm.revision.native(), [](lv_observer_t* o, lv_subject_t*) {
        static_cast<Screen*>(lv_observer_get_user_data(o))->paint();
    }, root, this);
}
Screen::~Screen() { lv_obj_delete(root); }

void Screen::box(int x, int y, int w, int h, uint32_t color, int radius) {
    auto* b = panels.at(panel++);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, radius, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
}
void Screen::text(int x, int y, int w, std::string value, uint32_t color, int size, int h, lv_text_align_t align) {
    auto* l = lines.at(line++);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h ? h : size + 5);
    lv_label_set_long_mode(l, h ? LV_LABEL_LONG_MODE_WRAP : LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(l, font(size), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    if (value != lv_label_get_text(l)) lv_label_set_text(l, value.c_str());
}
void Screen::heading(std::string title, std::string right) {
    box(0, 0, 320, 25, p.panel);
    box(0, 0, 3, 25, p.accent);
    text(9, 4, 186, title, p.accent, 14);
    text(201, 6, 116, right, p.dim, 10);
}
void Screen::footer() {
    if (m.exit_percent >= 8) {
        box(0,150,320,20,p.panel);
        box(0,167,320*m.exit_percent/100,3,p.mark);
        text(10,152,304,"Hold Esc to exit    /    Release to cancel",p.text,10);
        return;
    }
    const auto keys = softkeys(m);
    if (!m.hint.empty() || std::ranges::none_of(keys, &SoftKey::key)) {
        box(0,150,320,20,p.panel);
        text(7,154,309,m.hint.empty() ? "Enter Apply    Backspace Delete    Esc Cancel" : m.hint,
             m.hint.empty() ? p.dim : p.mark,10);
        return;
    }
    // Key centers projected from the Cardputer Zero's front view onto 320 px.
    constexpr int centers[]{46,102,158,214,270};
    for (int i=0; i<5; ++i) {
        if (!keys[i].key) continue;
        const int left = centers[i]-27;
        box(left,150,54,20,p.panel,3);
        text(left+3,153,11,std::to_string(4+i),p.accent);
        text(left+14,154,40,keys[i].caption,p.text,10);
    }
}
void Screen::picture(int y, int height) {
    descriptor.header.h = height;
    descriptor.data_size = height * 320 * 4;
    lv_image_set_src(image, &descriptor);
    lv_obj_set_size(image, 320, height);
    lv_obj_set_pos(image, 0, y);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(image);
}

void Screen::wordmark(int y) {
    constexpr int heights[]{6, 12, 20, 10, 16, 8};
    for (int i = 0; i < 6; ++i) box(9 + 4*i, y + 11 - heights[i]/2, 2, heights[i], i == 2 ? p.mark : p.accent, 1);
    text(38, y, 48, "Zero", p.text, 18);
    text(81, y, 42, "DX", p.accent, 18);
}

void Screen::keycap(int x, int y, int w, const char* key) {
    box(x,y,w,17,p.raised,3);
    text(x,y+2,w,key,p.accent,10,0,LV_TEXT_ALIGN_CENTER);
}

void Screen::home() {
    const auto& req = m.controls;
    wordmark(5);
    keycap(127,6,17,"U");
    text(149,8,60,"Multi",p.good,12);
    text(214, 9, 103, clock_text(std::time(nullptr)) + " UTC", p.dim, 12);
    constexpr int positions[]{7, 56, 105, 154, 203, 255, 313};
    for (int i = 0; i < 6; ++i) {
        int x = positions[i];
        bool active = i == family(req.mode);
        box(x, 31, positions[i+1] - x - 3, 22, active ? p.accent : p.panel, 4);
        // The JS8 tab names the selected speed (JS8, JS8 S/F/T); the last
        // tab names the selected data mode, or DATA.
        constexpr Mode tabs[]{Mode::FT8, Mode::FT4, Mode::JS8, Mode::CW, Mode::WSPR};
        const std::string name = active ? short_label(req.mode) : i < 5 ? label(tabs[i]) : "DATA";
        text(x + 2, 35, positions[i+1] - x - 7, name, active ? p.bg : p.dim, name.size() > 5 ? 10 : 12, 0,
             LV_TEXT_ALIGN_CENTER);
    }
    box(7, 59, 148, 46, p.panel, 5);
    box(161, 59, 151, 46, p.panel, 5);
    // Data modes show the service frequency; amateur modes the USB dial.
    const auto tuning = data_tuning(req.mode, req.dial);
    text(16, 63, 124, weak_signal(req.mode) ? "BAND  /  USB" : tuning ? std::string("RF  /  ") + label(tuning->demod) : "RF  /  USB",
         p.dim, 10);
    text(170, 63, 132, "RECEIVER", p.dim, 10);
    text(16, 79, 134, frequency(req.dial ? req.dial + data_offset(req.mode) : 0), p.text, 18);
    text(170, 79, 133, !req.locked.empty() ? std::string("Locked") :
                       std::string(label(req.policy)) + (m.country.empty() ? "" : "  " + m.country), p.text, 16);
    keycap(8,111,40,m.search.active() ? "Space" : "Enter");
    text(54,110,104,m.search.active() ? "Resume" : "Find activity",p.good,14);
    keycap(8,130,40,"L");
    text(54,129,104,"Listen AM/FM",p.text,14);
    text(167, 111, 145, "J  Log       Y  Hunter", p.accent);
    text(167, 130, 145, "I  Lookup   H  Help", p.dim,10);
}

void Screen::modes() {
    heading("Modes", "4/5  7 Use");
    static const bool hfdl_helper = hf::helper_installed("dumphfdl");
    const int count = int(std::size(mode_order));
    const int first = std::clamp(m.mode_row - 2, 0, count - 6);
    for (int i = first; i < std::min(count, first + 6); ++i) {
        const int y = 30 + (i - first) * 19;
        const Mode mode = mode_order[i];
        const bool selected = i == m.mode_row;
        if (selected) { box(0, y, 320, 18, p.raised); box(0, y, 3, 18, p.accent); }
        // Group name on the first mode of each group and on the top row.
        if (i == first || std::string_view(group(mode_order[i - 1])) != group(mode))
            text(8, y + 3, 90, group(mode), p.dim, 10);
        text(100, y + 1, 120, label(mode), selected ? p.accent : p.text, 14);
        if (mode == Mode::HFDL && !hfdl_helper) text(226, y + 3, 90, "needs dumphfdl", p.mark, 10);
        else if (mode == m.controls.mode) text(250, y + 3, 64, "current", p.good, 10);
    }
}

void Screen::country() {
    heading("Country", "public receivers");
    const int count = int(m.countries.size());
    const int first = std::clamp(m.country_row - 2, 0, std::max(0, count - 5));
    for (int i = first; i < std::min(count, first + 5); ++i) {
        const int y = 30 + (i - first) * 21;
        const auto& row = m.countries[i];
        const bool selected = i == m.country_row;
        if (selected) { box(0, y, 320, 20, p.raised); box(0, y, 3, 20, p.accent); }
        text(10, y + 2, 200, row.name, selected ? p.accent : p.text, 14);
        text(214, y + 4, 30, row.code, p.dim, 10);
        text(246, y + 4, 70, std::to_string(row.receivers), row.code == m.country ? p.good : p.dim, 10);
    }
    if (!count) text(10, 60, 300, "No public receivers yet", p.dim, 14);
}

void Screen::waterfall(int y,int height,int cursor) {
    vm.radio.render(pixels,cursor);
    // Keep the 14-pixel axis at native scale. Compress the spectrum and
    // waterfall separately, always reading ahead of the destination row.
    const int trace=(height-14)*40/88;
    for (int row=0;row<height;++row) {
        const int src=row<trace ? row*54/trace : row<trace+14 ? 54+row-trace :
            68+(row-trace-14)*102/(height-trace-14);
        if (src!=row) std::copy_n(pixels.data()+src*320,320,pixels.data()+row*320);
    }
    picture(y,height);
}

void Screen::receiver() {
    const auto& s = m.search;
    const auto* pair = m.waiting ? nullptr : s.current();
    bool replay = pair && pair->receiver.source == Source::Replay;
    auto mode = pair ? s.request.mode : m.controls.mode;
    box(0, 0, 320, 29, p.panel);
    text(6, 5, 58, short_label(mode), p.accent, short_label(mode).size() > 5 ? 12 : 16);
    // Data modes show the service frequency, like Home.
    const int dial = pair ? pair->dial : m.controls.dial;
    text(68, 3, 151, frequency(dial && !weak_signal(mode) ? dial + data_offset(mode) : dial), p.text, 20);
    auto state = m.waiting ? "LOOKUP" : label(s.status);
    text(232, 7, 87, state, s.status == Status::Confirmed ? p.good : s.status == Status::Failed ? p.mark : p.accent);
    if (!pair || s.status == Status::Failed || s.status == Status::Connecting) {
        text(12, 46, 298, m.waiting ? "Refreshing receivers" : pair ? pair->receiver.name : "Receiver search", p.text, 16);
        text(12, 75, 296, m.waiting ? "Checking available sources..." : s.note, p.dim, 12, 38);
        text(12, 120, 298, pair && s.active() ? "Attempt " + std::to_string(s.attempts) + " / 3" : "S   Choose a source", p.accent);
        return;
    }
    text(6, 32, m.page==Page::Radio ? 104 : 177, std::string(label(pair->receiver.source)) + "  " + pair->receiver.name, p.dim, 10);
    if (m.page==Page::Radio) text(112,32,72,"A Mode  V ID",p.accent,10);
    text(186, 32, 46, m.muted ? "MUTE" : "V" + std::to_string(m.volume), m.muted ? p.mark : p.dim, 10);
    std::string progress = m.dx.hunter.active() ? "HUNT" : replay ? "WAV" : !s.request.locked.empty() ? "LOCK" : std::to_string(s.attempts) + "/3";
    if (slot_samples(mode) && s.active()) progress += "   " + std::to_string(m.seconds) + "s";
    text(237, 32, 81, progress, p.accent, 10);
    if (m.page == Page::Radio) {
        waterfall(46,102,m.cursor);
        // Cursor readout over the spectrum: audio Hz, and the RF it marks on
        // a USB dial (not for FM data modes, whose audio is demodulated FM).
        std::string at = std::to_string(m.cursor) + " Hz";
        if (pair->dial && !vhf_data(mode)) at += "  " + frequency(pair->dial + m.cursor);
        if (m.narrow) at += "  NARROW";
        // The spectrum is dark in both themes: the dark theme's accent reads on it.
        text(4, 47, 200, at, 0x48ceff, 10);
    } else {
        if (images(mode)) {
            // The picture as received so far; complete ones are saved to images/.
            if (!m.preview) text(8, 90, 305, "Waiting for a picture start", p.dim);
            else {
                std::copy(m.preview->pixels.begin(), m.preview->pixels.end(), pixels.begin());
                picture(46, 104);
            }
            return;
        }
        vm.radio.render(pixels,m.cursor);
        std::copy_n(pixels.data() + 68*320, 20*320, pixels.data());
        picture(46, 20);
        if (m.rows.empty()) text(8, 90, 305, "Waiting for a complete message", p.dim);
        else if (is_js8(mode) || text_stream(mode)) {
            text(8, 70, 304, m.rows.at(m.selected).text, p.text, 12, 76);
        } else {
            // Data-mode reports use the full width; FT8/FT4/WSPR show the
            // audio offset first.
            const bool offset = weak_signal(mode);
            int first = std::max(0, m.selected - 3);
            for (int i = first; i < std::min(first + 4, int(m.rows.size())); ++i) {
                const auto& msg = m.rows[i];
                int y = 68 + (i-first)*20;
                if (i == m.selected) { box(0, y, 320, 19, p.raised); box(0, y, 3, 19, p.accent); }
                if (offset) text(7, y + 2, 46, std::to_string(int(msg.hz + .5f)), p.accent);
                text(offset ? 55 : 7, y + 2, offset ? 260 : 308, msg.text, msg.text.starts_with("CQ ") ? p.good : p.text, 12);
            }
        }
    }
}

void Screen::list(bool files) {
    const auto& rows = files ? m.files : m.receivers;
    heading(files ? "Recordings" : "Receivers", files ? label(m.controls.mode) : label(m.controls.policy));
    text(7, 28, 307, files ? "Enter open     6 Delete     7 Radio Lab" : m.controls.policy == Policy::LocalOnly ? "Offline   USB only" :
         m.directory_status + (m.country.empty() ? "" : "   in " + m.country), p.dim, 10);
    if (rows.empty()) text(8, 79, 307, files ? "R saves the last minute of audio" :
        m.controls.policy == Policy::LocalOnly ? "No USB receiver found" :
        m.refreshing ? "Checking available receivers..." : "No receivers. E to add a host.", p.text);
    int first = std::max(0, m.selected - 3);
    for (int i = first; i < std::min(int(rows.size()), first + 4); ++i) {
        int y = 44 + (i-first)*21;
        const auto& r = rows[i];
        if (m.selected == i) { box(4,y,312,21,p.raised,3); box(4,y,3,21,p.accent); }
        const auto format=r.name.ends_with(".cu8") ? "IQ" : r.name.ends_with(".jsonl") ? "JSONL" : r.name.ends_with(".dis") ? "DISC" : "WAV";
        text(10,y+3,57,files ? format : label(r.source),p.accent);
        text(70,y+3,190,r.name,r.available ? p.text : p.dim);
        if (!files) text(267,y+4,50,!r.available ? "OFF" : r.favorite ? "FAV" : !r.hf_verified ? "SET HF" :
            r.id == m.controls.locked ? "LOCK" : "",p.mark,10);
    }
    if (!rows.empty()) {
        const auto& selected = rows.at(m.selected);
        if (files && m.confirm_delete) text(7,131,307,"Delete " + selected.name + "?",p.mark,12);
        else text(7,132,307,files ? selected.name : selected.host + (selected.port ? ":" + std::to_string(selected.port) : ""),p.dim,10);
    }
}

void Screen::map() {
    const bool replay=m.page==Page::Lab;
    const bool imported=replay && m.lab.input.path.extension()==".jsonl";
    heading(replay ? "Reported positions" : "Reception map",
            imported ? "Unverified import" : replay ? "Replay only" : "Grid estimates");
    for (int i = 0; i < 320*112; ++i) {
        bool solid = land[i/8] & (1u << (i%8));
        pixels[i] = 0xff000000 | (solid ? (m.light ? 0x8db5c8 : 0x275775) : p.bg);
    }
    auto dot = [&](int x, int y, uint32_t color) {
        for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i)
            if (x+i >= 0 && x+i < 320 && y+j >= 0 && y+j < 112 && i*i+j*j <= 4)
                pixels[(y+j)*320+x+i] = 0xff000000 | color;
    };
    // Sample the shortest great-circle arc using 3D unit vectors. Project each
    // sample independently so a date-line crossing never draws across the map.
    constexpr double rad = std::numbers::pi / 180;
    auto unit = [](Point a) {
        const double coslat = std::cos(a.lat*rad);
        return std::array{coslat*std::cos(a.lon*rad), coslat*std::sin(a.lon*rad), std::sin(a.lat*rad)};
    };
    auto x = [](double lon) { return int(std::lround((lon+180)*319/360)); };
    auto y = [](double lat) { return int(std::lround((90-lat)*111/180)); };
    if (replay) {
        const auto& fixes=m.lab.output.fixes;
        for (auto& fix:fixes) dot(x(fix.lon),y(fix.lat),p.accent);
        const auto& fix=fixes.at(m.lab.fix);
        dot(x(fix.lon),y(fix.lat),p.mark);
        picture(25,112);
        char coords[64];
        std::snprintf(coords,sizeof coords,"%d/%zu   %s   %.4f, %.4f",m.lab.fix+1,fixes.size(),fix.id.c_str(),fix.lat,fix.lon);
        text(8,137,305,coords,p.text,10);
        return;
    }
    int grids = 0, paths = 0;
    std::optional<double> longest;
    auto plot = [&](std::optional<Point> rx, const Station& tx) {
        const auto target = maidenhead(tx.grid);
        if (target) ++grids;
        if (rx && target) {
            auto a = unit(*rx), b = unit(*target);
            auto distance = distance_km(*rx, *target);
            longest = std::max(distance, longest.value_or(0));
            ++paths;
            const double arc = std::acos(std::clamp(a[0]*b[0]+a[1]*b[1]+a[2]*b[2], -1., 1.));
            if (std::sin(arc) > 1e-8) {
                const int steps = 1 + int(arc*112);
                for (int i = 1; i < steps; ++i) {
                    double t = arc*i/steps, u = std::sin(arc-t), v = std::sin(t);
                    double xx = u*a[0]+v*b[0], yy = u*a[1]+v*b[1], zz = u*a[2]+v*b[2];
                    const int col = x(std::atan2(yy,xx)/rad), row = y(std::atan2(zz,std::hypot(xx,yy))/rad);
                    pixels[row*320+col] = 0xff000000 | p.accent;
                }
            }
        }
        if (target) dot(x(target->lon), y(target->lat), p.good);
        if (rx) dot(x(rx->lon), y(rx->lat), p.mark);
    };
    if (m.page == Page::Atlas) {
        if (m.dx.atlas_back == Page::Report) {
            const auto& row = m.dx.log.rows.at(m.dx.row);
            plot(row.antenna, row.tx);
        } else for (const auto& row : m.dx.log.rows) plot(row.antenna, row.tx);
    } else {
        std::optional<Point> rx;
        if (const auto* pair = m.search.current(); pair && pair->receiver.lat && pair->receiver.lon)
            rx = Point{*pair->receiver.lat, *pair->receiver.lon};
        if (m.rows.empty()) plot(rx, {});
        for (const auto& msg : m.rows) plot(rx, station(m.search.request.mode, msg.text));
    }
    picture(25,112);
    auto status = std::to_string(grids) + (grids == 1 ? " grid" : " grids");
    if (longest) status += "   " + std::to_string(paths) + (paths == 1 ? " path" : " paths") + "   Max ~" + std::to_string(int(*longest+.5)) + " km";
    else status += grids ? "   RX location unknown" : "   No paths";
    text(7,137,308,status,p.dim,10);
}

// Labeled fields, wrapped to the value column and scrolled by line.
void Screen::message(const Message& msg) {
    constexpr int top = 29, pitch = 15, shown = 8, column = 92, value_width = 214, full_width = 298;
    const auto* face = font(12);
    auto width = [&](std::string_view s) {
        int w = 0;
        for (size_t i = 0; i < s.size(); ++i)
            w += lv_font_get_glyph_width(face, uint8_t(s[i]), i + 1 < s.size() ? uint8_t(s[i + 1]) : 0);
        return w;
    };
    struct Line { std::string label, value; bool wide; };
    std::vector<Line> rows;
    for (const auto& field : msg.fields) {
        if (field.value.empty()) { rows.push_back({field.label, "", true}); continue; }
        const bool wide = field.label.empty() || width(field.label) > column - 14;
        if (wide && !field.label.empty()) rows.push_back({field.label, "", true});
        const int limit = wide ? full_width : value_width;
        auto label = wide ? std::string{} : field.label;
        for (std::string_view rest = field.value; !rest.empty();) {
            auto line = rest.substr(0, rest.find('\n'));
            const bool newline = line.size() < rest.size();
            size_t n = line.size();
            while (n > 1 && width(line.substr(0, n)) > limit) --n;
            // Break at a space when there is one, otherwise anywhere.
            if (n < line.size())
                if (const auto space = line.substr(0, n + 1).rfind(' '); space != line.npos && space) n = space;
            rows.push_back({std::move(label), std::string(line.substr(0, n)), wide});
            label.clear();
            rest.remove_prefix(n);
            if (n == line.size() ? newline : rest.starts_with(' ')) rest.remove_prefix(1);
        }
    }
    const int last = std::max(0, int(rows.size()) - shown);
    vm.model.detail_row = std::min(m.detail_row, last);
    for (int i = 0; i < shown && m.detail_row + i < int(rows.size()); ++i) {
        const auto& row = rows[size_t(m.detail_row + i)];
        const int y = top + i * pitch;
        if (!row.label.empty()) text(8, y, row.wide ? full_width : column - 10, row.label, row.wide ? p.accent : p.dim);
        if (!row.value.empty()) text(row.wide ? 8 : column, y, row.wide ? full_width : value_width, row.value, p.text);
    }
    if (last) {
        constexpr int track = shown * pitch - 4;
        const int thumb = std::max(10, track * shown / int(rows.size()));
        box(314, top, 3, track, p.panel);
        box(314, top + (track - thumb) * m.detail_row / last, 3, thumb, p.accent);
    }
}

void Screen::controls() {
    if (m.page == Page::Settings) {
        heading("Settings", "ZeroDX");
        const std::array values{label(m.controls.policy), m.light ? "Light" : "Dark",
                                m.muted ? "Muted" : "On", label(m.manual), "v" ZDX_VERSION};
        static_assert(values.size()==settings.size());
        for (int i=0; i<int(settings.size()); ++i) {
            int y=28+i*24;
            if (i==m.selected) box(4,y,312,23,p.raised,4);
            text(11,y+3,153,settings[i],p.text,14);
            text(169,y+3,144,values[i],p.accent,14);
        }
    } else if (m.page==Page::About) {
        heading("App information","Receive only");
        wordmark(32);
        text(123,36,102,"v" ZDX_VERSION,p.good,14);
        text(232,38,84,"by bizkut",p.dim);
        text(9,61,302,"HF radio and digital mode decoder",p.text,14);
        box(6,87,308,56,p.panel,4);
        text(13,93,90,"Platform",p.dim);
        text(105,93,204,USE_DESKTOP ? "Desktop simulator" : "Cardputer Zero",p.accent);
        text(13,113,90,"Receivers",p.dim);
        text(105,112,204,"KiwiSDR, Airspy SpyServer\nRTL-SDR USB, rtl_tcp",p.text,12,33);
    } else if (m.page == Page::Detail) {
        heading("Decoded message", label(m.search.request.mode));
        if (m.selected < int(m.rows.size())) {
            const auto& msg = m.rows[m.selected];
            if (!msg.fields.empty()) { message(msg); return; }
            text(8,32,305, std::to_string(int(msg.hz)) + " Hz  /  DT " + std::to_string(msg.dt).substr(0,5) + " s",p.accent);
            text(8,54,305,msg.text,p.text,12,92);
        }
    } else if (m.page==Page::Signal) {
        const auto& probe=m.probe;
        const auto& result=probe.result;
        heading("Signal ID",std::to_string(m.cursor)+" Hz cursor");
        box(6,31,308,32,p.raised,4);
        text(13,36,139,probe.pending ? "Checking..." : result.mode ? label(*result.mode) : "Unknown",
             result.mode ? p.good : p.accent,16);
        text(157,41,151,std::string("Decoder: ")+label(m.search.request.mode),p.dim,10);
        if (probe.pending) {
            text(9,78,302,"Analyzing captured audio",p.text);
            return;
        }
        text(9,68,302,result.reason,p.text,12,32);
        std::string metrics;
        auto add=[&](float value,const char* unit) {
            if (value<=0) return;
            char field[36];
            std::snprintf(field,sizeof field,"%.3g %s    ",value,unit);
            metrics+=field;
        };
        add(result.bandwidth,"Hz BW"); add(result.spacing,"Hz step");
        add(result.baud,"Bd"); add(result.period,"s");
        if (result.mode && !weak_signal(*result.mode) && result.tone_hz)
            metrics+="decoder at "+std::to_string(result.tone_hz)+" Hz"+(result.reverse?" reversed":"");
        text(9,102,304,metrics,p.dim,10);
        if (!probe.schedule.empty()) text(9,117,304,"Schedule hint: "+probe.schedule,p.accent,10);
        const char* action=!result.mode ? "Try another cursor or collect more audio" :
            m.dx.hunter.active() ? "DX Hunter is pinned. K to stop." :
            !m.can_switch_signal() ? "Already using this decoder" :
            *result.mode==Mode::CW && m.search.request.mode==Mode::CW ? "Switch moves the cursor and CW decoder to this pitch" :
            m.search.current()->receiver.source==Source::Replay ? "Switch restarts this WAV from the beginning" :
            "Switch reconnects this receiver at the same dial";
        text(9,132,304,action,p.dim,10);
    } else if (m.page == Page::Help) {
        heading("Keyboard", "Hold Esc 3s to exit");
        const char* hints[]{"Enter Start   L Listen   U Multi   H Help", "A Modes   B Band   D Dial    O Settings", "S Sources    N Next    L Lock    G Map", "F/X Cursor   V ID   Z/C Tune   W Filter", "M Mute   +/- Volume   R Save   P Files", "J Log   I Lookup   Y Hunter   T Theme", "[ ] Seek    0 Live     K Stop    Q Quit"};
        for(int i=0;i<7;++i) text(9,29+i*17,304,hints[i],p.text);
    } else {
        bool dial = m.page == Page::Dial;
        heading(dial ? "Tune frequency" : "Manual receiver", dial ? "Hz" : label(m.manual));
        text(9,39,305,dial ? "Enter USB dial in Hz" : "Host or IPv4 address, optional :port",p.dim);
        box(7,63,306,35,p.raised,4);
        text(13,71,294,m.entry.substr(m.entry.size() > 24 ? m.entry.size()-24 : 0) + "_",p.accent,16);
        text(9,111,306,dial ? "Example: 14074000" : "Replaces last manual host. O sets type.",p.dim);
    }
}

void Screen::paint() {
    p = m.light ? Colors{0xf4f9ff,0xe0ecf4,0xc7e4f6,0x13253c,0x375674,0x006399,0x00663a,0xa90051} :
                  Colors{0x07080e,0x111929,0x193953,0xebf6ff,0x9eb2c9,0x48ceff,0x38e684,0xff4c9e};
    lv_obj_set_style_bg_color(root, lv_color_hex(p.bg), 0);
    line = panel = 0;
    lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    switch (m.page) {
    case Page::Home: home(); break;
    case Page::Modes: modes(); break;
    case Page::Country: country(); break;
    case Page::Radio: case Page::Decode: receiver(); break;
    case Page::Files: case Page::Receivers: list(m.page == Page::Files); break;
    case Page::Listen: listen(); break;
    case Page::Multi: multi(); break;
    case Page::Lab: if (m.lab.map) map(); else lab(); break;
    case Page::Map: case Page::Atlas: map(); break;
    case Page::Journal: case Page::Sites: case Page::Report: case Page::Lookup:
    case Page::Catalogs: case Page::Hunt: case Page::Alerts: intelligence(); break;
    default: controls(); break;
    }
    footer();
    for (; line < lines.size(); ++line) lv_obj_add_flag(lines[line], LV_OBJ_FLAG_HIDDEN);
    for (; panel < panels.size(); ++panel) lv_obj_add_flag(panels[panel], LV_OBJ_FLAG_HIDDEN);
}
} // namespace zdx
