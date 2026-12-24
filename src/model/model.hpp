#pragma once
#include "core/hunter.hpp"
#include "core/schedule.hpp"
#include "core/signal_id.hpp"
#include "src/model/logbook.hpp"
#include "src/model/lab.hpp"
#include "src/model/listen.hpp"
#include <deque>

namespace zdx {
enum class Page { Home, Radio, Decode, Receivers, Settings, About, Files, Map, Dial, Host, Help, Detail, Lab, Signal,
                  Multi, Listen, Modes, Country, Journal, Sites, Report, Atlas, Lookup, Catalogs, Hunt, Alerts };
enum class Field { None, Find, Watch, Identify };
inline constexpr std::array settings{"Source policy","Theme","Speaker","New host type","App information"};
inline constexpr int about_row = int(settings.size())-1;
struct Intelligence {
    LogFilter filter;
    LogPage log;
    int row = 0, site = 0, band = 0, alert = 0, catalog = 0, region = 0;
    bool loading = false, history_ready = false;
    Hunter hunter;
    std::optional<Schedule> schedule;
    std::string lookup, result, note;
    int frequency = 0, match = 0;
    std::vector<ScheduleMatch> matches;
    int64_t as_of = 0;
    Field field = Field::None;
    Page origin = Page::Home, atlas_back = Page::Journal;
};
inline const char* label(Source source) {
    constexpr const char* names[]{"Kiwi", "Kiwi IQ", "Spy", "USB", "rtl_tcp", "WAV"};
    return names[static_cast<int>(source)];
}
inline const char* label(Policy policy) {
    constexpr const char* names[]{"Automatic", "Prefer USB", "USB only", "Remote only"};
    return names[static_cast<int>(policy)];
}
inline const char* label(Status status) {
    constexpr const char* names[]{"READY", "TUNING", "STREAM", "SIGNAL", "DECODED", "QUIET", "FAILED", "STOPPED", "REPLAY", "FINISHED"};
    return names[static_cast<int>(status)];
}
struct CursorProbe {
    uint64_t segment = 0;
    bool pending = false;
    SignalId result;
    std::string schedule;
};
struct MultiView {
    struct Activity {
        unsigned slots=0, messages=0;
        std::deque<Message> recent;
    };
    std::array<Activity,7> activity;
    unsigned mask=15;
    int band=0;
    std::string selected, name, status;
    bool picking=false, pending=false, running=false, stopping=false, reading=false;
    int rate=0, channel=0, row=0;
    int64_t tick=0;
};
struct Model {
    Page page = Page::Home, back = Page::Home;
    Request controls;
    Search search;
    Intelligence dx;
    Lab lab;
    MultiView multi;
    ListenView listen;
    CursorProbe probe;
    bool replay_reference = false; // both original dial and capture UTC are known
    bool can_switch_signal() const {
        const auto& id=probe.result;
        if (!id.mode || !search.current() || dx.hunter.active()) return false;
        const auto& pair=*search.current();
        if (*id.mode!=search.request.mode) return true;
        if (*id.mode==Mode::CW) return id.tone_hz!=cursor; // the CW decoder listens at the cursor
        return id.tone_hz && (id.tone_hz!=pair.data_tone || id.reverse!=pair.data_reverse);
    }
    std::vector<Receiver> receivers, files;
    std::deque<Message> rows;
    std::shared_ptr<const LabPreview> preview; // SSTV/WeatherFax rows received so far
    int mode_row = 0; // Modes page selection, index into mode_order
    Page mode_return = Page::Home; // Modes page opened from Home, or from a running search (Radio/Decode)
    // Country filter for public Airspy and KiwiSDR receivers: ISO 3166-1
    // code, empty for all. Saved profiles and USB receivers are never hidden.
    std::string country;
    struct CountryRow { std::string code, name; int receivers = 0; };
    std::vector<CountryRow> countries; // Country page: All first, then by receivers
    int country_row = 0;
    std::string hint, entry, directory_status;
    int detail_row = 0; // first line shown of a message with labeled fields
    int selected = 0, cursor = 1500, volume = 50, seconds = 0;
    int64_t tick = 0;
    bool muted = true, narrow = false, light = false, refreshing = false, waiting = false, confirm_delete = false;
    int exit_percent = 0;
    bool quit = false;
    Source manual = Source::Kiwi;
};
}
