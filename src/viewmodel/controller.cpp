#include "controller.hpp"
#include "core/hf/hfdl.hpp"
#include "core/hf/identify.hpp"
#include "src/model/softkeys.hpp"
#include "core/session.hpp"
#include <algorithm>
#include <charconv>
#include "core/wave.hpp"
#include <ctime>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

namespace zdx {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
namespace {
int integer(std::string_view text, int limit) {
    int n;
    auto [p, err] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (err != std::errc{} || p != text.data() + text.size() || n < 1 || n > limit)
        throw std::invalid_argument("Invalid number");
    return n;
}
int wrap(int index, int delta, int count) { return count ? (index + delta + count) % count : 0; }
bool listening(Page page) { return page == Page::Radio || page == Page::Decode; }
int64_t utc() { return std::time(nullptr); }
}

Controller::Controller(Launch config) : options(std::move(config)), store(options.root / "radio.db") {
    model.controls.mode = options.mode;
    model.light = store.get("theme") == "light";
    model.country = store.get("country", "");
    if (auto level = system_volume.level()) model.volume = *level;
    auto policy = store.get("policy", "0");
    if (policy.size() == 1 && policy[0] >= '0' && policy[0] <= '3') model.controls.policy = Policy(policy[0] - '0');
    if (options.offline) model.controls.policy = Policy::LocalOnly;
    if (options.no_directory) model.directory_status = "Saved receivers only";
    fs::create_directories(options.root / "recordings");
    init_dx();
    merge();
    refresh(false);
    audio();
    if (!options.replay.empty()) select_file(options.replay);
}
Controller::~Controller() {
    stop_read.request_stop();
    cancel_fetch.request_stop();
}

bool Controller::note_refusal(const std::string& receiver, std::string_view error) {
    if (!error.starts_with(owner_refused)) return false;
    if (std::ranges::find(refused, receiver) == refused.end()) refused.push_back(receiver);
    return true;
}

void Controller::notify(std::string text) {
    model.hint = std::move(text);
    hint_until = Clock::now() + 2500ms;
    dirty = true;
}

void Controller::refresh(bool network) {
    const auto now = Clock::now();
    scanned = now;
    if (!multi_job && !model.listen.source && !enumerating.valid() && !options.no_usb && model.controls.policy != Policy::RemoteOnly &&
        !(model.search.active() && model.search.current()->receiver.source == Source::Usb)) {
        enumerating = std::async(std::launch::async, discover_usb);
    }
    if (!network || options.offline || options.no_directory || model.controls.policy == Policy::LocalOnly || fetching.valid()) return;
    cancel_fetch = std::stop_source{};
    // Both public directories, each with its own cache; rows get the country
    // of their antenna position here, off the display thread.
    std::shared_ptr<const CountryMap> map = countries() ? country_map : nullptr;
    fetching = std::async(std::launch::async, [airspy = options.root / "airspy.json", kiwi = options.root / "kiwi.json",
                                               map, stop = cancel_fetch.get_token()] {
        std::array<Directory, 2> both{refresh_airspy(airspy, stop), refresh_kiwi(kiwi, stop)};
        if (map)
            for (auto& directory : both)
                for (auto& r : directory.entries)
                    if (r.lat && r.lon)
                        if (const auto* country = map->at(*r.lat, *r.lon)) r.region = country->code;
        return both;
    });
    model.refreshing = true;
    model.directory_status = "Updating Airspy and KiwiSDR...";
    dirty = true;
}

const CountryMap* Controller::countries() {
    if (!country_map) {
        for (const auto& path : {options.root / "countries.bin", std::filesystem::path(ZDX_COUNTRIES_PATH)})
            if (auto map = CountryMap::load(path)) { country_map = std::make_shared<const CountryMap>(std::move(*map)); break; }
    }
    return country_map.get();
}

// The Country page: All, then every country with public receivers, most first.
void Controller::country_open() {
    auto& m = model;
    std::unordered_map<std::string, int> counts;
    for (const auto& r : remote.entries) if (!r.region.empty()) ++counts[r.region];
    m.countries.assign(1, {"", "All countries", int(remote.entries.size())});
    const auto* map = countries();
    for (const auto& [code, n] : counts) {
        const auto* country = map ? map->find(code) : nullptr;
        m.countries.push_back({code, country ? country->name : code, n});
    }
    std::sort(m.countries.begin() + 1, m.countries.end(), [](const auto& a, const auto& b) {
        return a.receivers != b.receivers ? a.receivers > b.receivers : a.name < b.name;
    });
    const auto current = std::ranges::find(m.countries, m.country, &Model::CountryRow::code);
    m.country_row = current == m.countries.end() ? 0 : int(current - m.countries.begin());
    if (m.countries.size() == 1 && remote.entries.empty()) notify("No public receivers yet. U to update");
    open(Page::Country);
}

void Controller::merge() {
    auto& m = model;
    std::string selected;
    const bool browsing = m.page == Page::Receivers || m.back == Page::Receivers;
    auto& cursor = m.page == Page::Receivers ? m.selected : previous_selection;
    if (browsing && cursor < int(m.receivers.size())) selected = m.receivers[cursor].id;
    m.receivers.clear();
    std::set<std::string> ids;
    auto add = [&](Receiver r) {
        if (m.controls.policy == Policy::LocalOnly && r.source != Source::Usb) return;
        if (m.controls.policy == Policy::RemoteOnly && r.source == Source::Usb) return;
        if (r.public_directory && !m.country.empty() && r.region != m.country) return;
        if (!ids.insert(r.id).second) return;
        r.favorite = store.get("favorite:" + r.id, r.favorite ? "1" : "0") == "1";
        if (const auto w = spy_windows.find(r.id); w != spy_windows.end()) limit_to_window(r, w->second.first, w->second.second);
        m.receivers.push_back(std::move(r));
    };
    auto attached = local;
    for (auto r : load_profiles(options.root / "receivers.json")) {
        if (r.source == Source::Usb) {
            const auto match = std::ranges::find(attached, r.host, &Receiver::host);
            if (match != attached.end() && r.host.starts_with("serial:")) {
                r.available = match->available;
                attached.erase(match);
            }
        }
        add(std::move(r));
    }
    for (auto& r : attached) add(std::move(r));
    for (auto& r : load_profiles(options.root / "manual.json")) add(std::move(r));
    for (const auto& r : remote.entries) add(r);
    std::stable_sort(m.receivers.begin(), m.receivers.end(), [](auto& a, auto& b){return a.favorite > b.favorite;});
    if (browsing) {
        auto match = std::ranges::find(m.receivers, selected, &Receiver::id);
        cursor = match == m.receivers.end() ? 0 : int(match - m.receivers.begin());
    }
    dirty = true;
}

void Controller::update_alternatives() {
    auto& s = model.search;
    if (!s.active() || s.status == Status::Replay || model.dx.hunter.active()) return;
    const auto now = utc();
    s.alternatives(rank(s.request, model.receivers, store.history(now), now));
}

void Controller::change(Action action) {
    if (action == Action::None) return;
    auto& m = model;
    auto& s = m.search;
    rechecking = false;
    if (action == Action::Stop) m.dx.hunter.stop();
    else m.dx.hunter.reset_dwell();
    if (action == Action::Start && s.current()->receiver.public_directory) {
        if (Clock::now() - refreshed >= 30s) {
            radio.change(s.generation, nullptr, s.request.mode);
            m.rows.clear();
            rechecking = true;
            refresh(true);
            dirty = true;
            return;
        }
        action = s.recheck(remote.entries, Clock::now());
    }
    radio.cw_pitch(m.cursor);
    radio.change(s.generation, action == Action::Start ? s.current() : nullptr, s.request.mode);
    m.rows.clear();
    if (action == Action::Start) {
        m.tick = m.seconds = 0;
        if (m.page == Page::Decode || m.page == Page::Detail) m.selected = 0;
        if (m.page == Page::Detail) open(Page::Decode);
    }
    dirty = true;
}

void Controller::start() {
    auto& m = model;
    if (m.controls.mode == Mode::HFDL && !hf::helper_installed("dumphfdl")) {
        notify("HFDL needs dumphfdl installed");
        return;
    }
    m.dx.hunter.stop();
    const auto now = Clock::now();
    auto pairs = rank(m.controls, m.receivers, store.history(utc()), utc());
    // A dongle chosen with an HF band it cannot tune: use the bands it can.
    const bool below = pairs.empty() && m.controls.dial && m.controls.dial < rtl_native_low &&
        std::ranges::any_of(m.receivers, [&](const Receiver& r) {
            return r.available && rtl_native_only(r) &&
                   (r.id == m.controls.locked || (m.controls.locked.empty() && m.controls.policy == Policy::LocalOnly));
        });
    if (below) {
        m.controls.dial = 0;
        pairs = rank(m.controls, m.receivers, store.history(utc()), utc());
    }
    const bool need_usb = enumerating.valid() && (pairs.empty() || m.controls.policy == Policy::PreferLocal);
    const bool allow_remote = !options.no_directory && !options.offline && m.controls.policy != Policy::LocalOnly &&
        (m.controls.locked.empty() || m.controls.locked.starts_with("spy:")) && now - refreshed >= 30s;
    const bool need_remote = allow_remote && (pairs.empty() || pairs.front().receiver.public_directory);
    if (need_usb || need_remote) {
        m.waiting = true;
        if (m.search.active()) change(m.search.cancel());
        if (need_remote && !need_usb) refresh(true);
        open(Page::Radio);
        return;
    }
    m.waiting = false;
    m.preview.reset();
    open(Page::Radio);
    if (m.controls.locked.empty()) skip_refused(pairs, [](const Candidate& c) { return c.receiver.id; });
    const bool found = !pairs.empty();
    change(m.search.begin(m.controls, std::move(pairs), now));
    if (below) notify(found ? "Dongle tunes from 24 MHz: band set to Auto" : "Dongle tunes from 24 MHz: no channel for this mode");
    if (allow_remote && m.controls.locked.empty() && m.search.active()) refresh(true);
}

// A mode chosen on the waterfall: restart in it at once. A recording replays
// again in the new mode; a live search keeps its receiver first when that
// receiver can tune the new mode, then falls back to the usual ranking.
void Controller::switch_mode(Mode mode) {
    auto& m = model;
    auto& s = m.search;
    const auto* current = s.current();
    if (mode == Mode::HFDL && !hf::helper_installed("dumphfdl")) { notify("HFDL needs dumphfdl installed"); return; }
    if (current && current->receiver.source == Source::Replay) {
        auto pair = *current;
        // A tone or polarity V ID measured belongs to the old mode.
        pair.data_tone = 0;
        pair.data_reverse = false;
        auto request = s.request;
        request.mode = mode;
        m.preview.reset();
        open(Page::Radio);
        change(s.begin(request, {std::move(pair)}, Clock::now()));
        return;
    }
    m.controls.mode = mode;
    m.controls.dial = 0;
    const auto keep = current ? current->receiver.id : std::string{};
    if (!keep.empty() && m.controls.locked.empty()) {
        auto pairs = rank(m.controls, m.receivers, store.history(utc()), utc());
        std::ranges::stable_partition(pairs, [&](const Candidate& p) { return p.receiver.id == keep; });
        if (!pairs.empty() && pairs.front().receiver.id == keep) {
            m.dx.hunter.stop();
            m.waiting = false;
            m.preview.reset();
            open(Page::Radio);
            change(s.begin(m.controls, std::move(pairs), Clock::now()));
            return;
        }
        // E.g. a restricted SpyServer whose window excludes the new mode's dials.
        // After start(): opening the waterfall clears messages.
        const auto refused = current->receiver.name + " can't tune " + label(mode) + ". Finding another receiver";
        start();
        notify(refused);
        return;
    }
    start();
}

void Controller::select_file(const fs::path& path) {
    Receiver r;
    r.source = Source::Replay;
    r.host = path.string();
    r.name = path.filename().string();
    r.id = "replay";
    auto req = model.controls;
    req.locked = r.id;
    // A recording describes the original RF dial, not the current live preset.
    const Wave wav(path);
    model.replay_reference=wav.start.has_value() && wav.capture.frequency>0;
    if (wav.capture.audio_cut) {
        for (auto mode:demods)
            if (wav.capture.mode==label(mode)) {
                listen_replay(r,{mode,wav.capture.frequency,wav.capture.audio_cut});
                return;
            }
        throw std::runtime_error("Unrecognized recording mode");
    }
    if (wav.capture.frequency) req.dial = wav.capture.frequency;
    for (auto mode : mode_order)
        if (wav.capture.mode == label(mode)) req.mode = mode;
    if (!req.dial) req.dial = frequencies(req.mode).front();
    model.dx.hunter.stop();
    model.waiting = false;
    open(Page::Radio);
    change(model.search.begin(req, {{r, req.dial, "Replay"}}, Clock::now()));
}

void Controller::dispatch(RadioEvent event) {
    auto& m = model;
    auto& s = m.search;
    if (s.generation != event.generation || !s.current() || !s.active()) return;
    const auto& pair = *s.current();
    const bool replay = pair.receiver.source == Source::Replay;
    const auto now = Clock::now();
    const int length = slot_samples(s.request.mode);
    HistoryEntry stat{pair.receiver.id, s.request.mode, pair.dial, utc(), 0, 0, 0, false};
    switch (event.kind) {
    case RadioEvent::Audio:
        m.tick = event.tick;
        if (m.dx.hunter.active()) m.dx.hunter.audio(now);
        if (length) m.seconds = (length - m.tick % length + sample_rate - 1) / sample_rate;
        s.stream(event.generation, false, false);
        break;
    case RadioEvent::Signal: s.stream(event.generation, false, true); break;
    case RadioEvent::Gap:
        m.rows.clear();
        m.dx.hunter.reset_dwell();
        if (m.page == Page::Detail) open(Page::Decode);
        if (listening(m.page)) m.selected = 0;
        notify("Gap: resynchronizing");
        s.stream(event.generation, true, false);
        break;
    case RadioEvent::Decode: {
        auto& messages = event.messages;
        const bool first = m.rows.empty();
        std::string alert;
        const auto mode = s.request.mode;
        // Data-mode text and reports stay out of the station log and Hunter.
        if (!replay && weak_signal(mode)) {
            store.log(pair, s.request.mode, event.tick, messages);
            if (length) {
                std::set<std::string> stations;
                for (const auto& msg : messages) {
                    auto tx = station(s.request.mode, msg.text);
                    if (!tx.call.empty()) stations.insert(tx.call);
                    auto hit = m.dx.hunter.observe(tx, pair.receiver.source);
                    if (!hit.empty()) alert = std::move(hit);
                }
                stat.seconds = (length + sample_rate / 2) / sample_rate;
                stat.messages = messages.size();
                stat.stations = stations.size();
                store.observe(stat);
            }
        }
        auto add = [&](Message msg) {
            m.rows.push_front(std::move(msg));
            if (m.page == Page::Detail || (m.page == Page::Decode && m.selected)) ++m.selected;
            if (m.rows.size() > 128) m.rows.pop_back();
            if (m.page == Page::Detail || m.page == Page::Decode) m.selected = std::min(m.selected, int(m.rows.size())-1);
        };
        for (auto& msg : messages) {
            if (!text_stream(mode)) { add(std::move(msg)); continue; }
            // Character streams: join fragments, a newline or 256 characters
            // starts the next row.
            std::string_view rest = msg.text;
            for (bool more = true; more;) {
                const auto line = rest.find('\n');
                const auto piece = rest.substr(0, line);
                if (m.rows.empty() || m.rows.front().text.size() >= 256) add({"", msg.hz, 0});
                m.rows.front().text += piece;
                more = line != std::string_view::npos;
                if (more) { rest.remove_prefix(line + 1); add({"", msg.hz, 0}); }
            }
        }
        if (first && !m.rows.empty() && m.page == Page::Radio) open(Page::Decode);
        if (!alert.empty()) notify(std::move(alert));
        // Data modes confirm a receiver with an integrity-checked report, or
        // with text naming a station; noise characters are not evidence.
        const bool valid = weak_signal(mode) && mode != Mode::CW ? !messages.empty() :
            event.report.has_value() || (!m.rows.empty() && mentions_callsign(m.rows.front().text));
        change(s.decoded(event.generation, valid, now));
        break;
    }
    case RadioEvent::Image:
        m.preview = event.preview;
        if (m.page == Page::Radio) open(Page::Decode);
        // A picture that kept 16 lines of sync is evidence of a transmission.
        change(s.decoded(event.generation, event.preview && event.preview->rows >= 16, now));
        break;
    case RadioEvent::Frame:
        if (event.frame) {
            // Back-to-back frames (an interrupted chart, then the next): finish
            // the previous PNG rather than drop this one.
            if (lab_save.valid()) notify(lab_save.get());
            const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto name = std::to_string(stamp) + "_" + hf::profile(lab_kind(s.request.mode)).key +
                              (event.frame->complete ? ".png" : "_partial.png");
            hf::Metadata meta{pair.receiver.id, pair.dial, true, true, event.frame->start, {}, {}};
            lab_save = std::async(std::launch::async, [dir = options.root / "images", name, frame = event.frame, meta] {
                std::filesystem::create_directories(dir);
                hf::save_png(dir / name, *frame, meta);
                return "Saved image " + name;
            });
        }
        break;
    case RadioEvent::Status: break;
    case RadioEvent::End:
        if (replay) { s.finish(event.generation); m.seconds = 0; }
        else change(s.failed(event.generation, "Stream ended", now));
        break;
    case RadioEvent::Error:
        if (!replay) { stat.failed = true; store.observe(stat); }
        std::cerr << event.error << '\n';
        note_refusal(pair.receiver.id, event.error);
        change(s.failed(event.generation, event.error, now));
        break;
    case RadioEvent::Scan: return; // Scans run only from Listen
    case RadioEvent::Window: {
        // Later searches and mode switches skip dials this server refuses.
        spy_windows[pair.receiver.id] = {event.low, event.high};
        for (auto& r : m.receivers)
            if (r.id == pair.receiver.id) limit_to_window(r, event.low, event.high);
        return;
    }
    }
    dirty = true;
}

void Controller::probe_signal() {
    auto& m=model;
    const auto* pair=m.search.current();
    if (!pair || m.waiting || (!m.search.active() && m.search.status!=Status::Finished)) {
        notify("Start a receiver or open a WAV first"); return;
    }
    if (analysis.valid()) { notify("Analysis in progress"); return; }
    auto window=radio.window();
    if (window.samples.empty()) { notify("Waiting for audio"); return; }
    auto& probe=m.probe;
    probe={};
    probe.segment=window.segment;
    if (pair->receiver.source!=Source::Replay || m.replay_reference) {
        // The cursor marks USB audio above the original dial. Look up the
        // latest captured sample, never today's schedule for an old file.
        const auto utc=(window.tick+int64_t(window.samples.size())-1)/sample_rate;
        const auto matches=m.dx.schedule->likely(pair->dial+m.cursor,utc);
        if (!matches.empty()) probe.schedule=matches.front().service+" / "+matches.front().station;
    }
    analysis=std::async(std::launch::async,[window=std::move(window),cursor=m.cursor] {
        return hf::identify(window.samples,window.tick,cursor);
    });
    probe.pending=true;
    open(Page::Signal);
}

void Controller::probe_tick() {
    auto& m=model;
    if (m.page==Page::Signal && !radio.current_segment(m.probe.segment)) {
        open(Page::Radio);
        notify("Stream changed; check again");
    }
    if (!analysis.valid() || analysis.wait_for(0ms)!=std::future_status::ready) return;
    m.probe.pending=false;
    dirty=true;
    auto result=analysis.get();
    if (m.page==Page::Signal) m.probe.result=std::move(result);
}

void Controller::switch_signal() {
    auto& m=model;
    auto& search=m.search;
    if (!m.can_switch_signal() || !search.current() || !radio.current_segment(m.probe.segment)) return;
    // A confirmed change restarts the same file or receiver at the same dial.
    // Never reinterpret a recording as an instruction to start live AUTO.
    auto pair=*search.current();
    auto request=search.request;
    request.mode=*m.probe.result.mode;
    if (request.mode==Mode::CW) {
        // The CW decoder follows the cursor: move it to the measured pitch.
        m.cursor=std::clamp(m.probe.result.tone_hz,200,3800);
        pair.cw_tone=m.cursor;
        audio();
        if (search.request.mode==Mode::CW) { open(Page::Radio); return; }
    } else {
        // Data modes decode at the measured tone and polarity; the dial stays.
        pair.data_tone=m.probe.result.tone_hz;
        pair.data_reverse=m.probe.result.reverse;
    }
    request.locked=pair.receiver.id;
    request.dial=pair.dial;
    if (pair.receiver.source!=Source::Replay) m.controls=request;
    open(Page::Radio);
    change(search.begin(request,{std::move(pair)},Clock::now()));
}
void Controller::tick() {
    auto& m = model;
    auto now = Clock::now();
    try {
        for (auto& e : radio.events()) {
            if (m.page==Page::Listen) listen_event(e);
            else dispatch(std::move(e));
        }
        process_dx(now);
        lab_tick();
        change(m.search.update(now));
        probe_tick();
        if (auto file = radio.saved(); !file.empty()) notify(file);
        if (enumerating.valid() && enumerating.wait_for(0ms) == std::future_status::ready) {
            local = enumerating.get();
            merge();
        }
        if (fetching.valid() && fetching.wait_for(0ms) == std::future_status::ready) {
            m.refreshing = false;
            auto response = fetching.get();
            if (!cancel_fetch.stop_requested()) {
                auto& [airspy, kiwi] = response;
                auto status = [&](const Directory& d, const char* name) {
                    if (d.error.empty()) return std::to_string(d.entries.size()) + " " + name;
                    std::cerr << d.error << '\n';
                    return d.refreshed ? std::string(name) + " cache " + std::to_string(std::max<int64_t>(0, utc() - d.refreshed) / 60) +
                                         " min" : std::string(name) + " offline";
                };
                m.directory_status = status(airspy, "Airspy") + "   " + status(kiwi, "KiwiSDR");
                remote.entries = std::move(airspy.entries);
                remote.entries.insert(remote.entries.end(), std::make_move_iterator(kiwi.entries.begin()),
                                      std::make_move_iterator(kiwi.entries.end()));
                remote.refreshed = std::min(airspy.refreshed, kiwi.refreshed);
                remote.error = airspy.error.empty() ? kiwi.error : airspy.error;
                refreshed = now;
                merge();
                if (rechecking) change(Action::Start);
                else update_alternatives();
            }
        }
        if (m.waiting && !enumerating.valid() && !fetching.valid()) start();
        if (m.page==Page::Multi) multi_tick();
        if (m.page==Page::Listen) listen_tick(now);
        if (m.page == Page::Receivers && !options.no_directory && m.controls.policy != Policy::LocalOnly &&
            !fetching.valid() && now - refreshed >= 30s) refresh(true);
        else if (now - scanned >= 5s && !options.no_usb && m.controls.policy != Policy::RemoteOnly) refresh(false);
    } catch (const std::exception& e) { notify(e.what()); }
    if (!m.hint.empty() && now >= hint_until) { m.hint.clear(); dirty = true; }
    const bool scope=m.page==Page::Listen && m.listen.panel==ListenView::Panel::Main &&
        (m.listen.state==ListenView::State::Live || m.listen.state==ListenView::State::Replay);
    if (dirty || (now >= redraw && (m.page == Page::Home || scope || (listening(m.page) && m.search.active())))) {
        revision.set(revision.value() + 1);
        redraw = now + (m.page == Page::Home ? 1s : 66ms);
        dirty = false;
    }
}

void Controller::open(Page dest) {
    auto& m = model;
    bool overlay = dest == Page::Detail || dest == Page::Dial || dest == Page::Host || dest == Page::Help || dest == Page::Map;
    if (overlay) {
        if (m.page != Page::Detail && m.page != Page::Map && m.page != Page::Help) {
            m.back = m.page;
            previous_selection = m.selected;
        }
    } else m.back = Page::Home;
    m.page = dest;
    m.confirm_delete = false;
    m.dx.field = Field::None;
    if (dest != Page::Detail) m.selected = 0;
    m.detail_row = 0;
    m.entry.clear();
    m.hint.clear();
    if (dest == Page::Receivers) { merge(); refresh(true); }
    if (dest == Page::Files) {
        m.files.clear();
        for (auto& file : fs::directory_iterator(options.root / "recordings")) {
            const auto ext=file.path().extension();
            if ((ext!=".wav" && ext!=".cu8" && ext!=".jsonl" && ext!=".dis") || !file.is_regular_file()) continue;
            Receiver r;
            r.name = file.path().filename().string();
            r.host = file.path().string();
            m.files.push_back(std::move(r));
        }
        std::ranges::sort(m.files, std::greater{}, &Receiver::name);
    }
    dirty = true;
}

void Controller::delete_file() {
    auto& m = model;
    const auto path = fs::path(m.files.at(m.selected).host);
    const auto* replay = m.search.active() ? m.search.current() : nullptr;
    if (replay && replay->receiver.source == Source::Replay && fs::path(replay->receiver.host) == path) {
        notify("K stops this replay before deleting");
        return;
    }
    std::error_code error;
    const bool removed = fs::remove(path, error);
    const int keep = m.selected;
    open(Page::Files);
    m.selected = std::clamp(keep, 0, std::max(0, int(m.files.size()) - 1));
    notify(error ? "Cannot delete: " + error.message() : removed ? "Deleted " + path.filename().string() : "File was already gone");
}

int Controller::step_volume(int key) {
    auto& m = model;
    m.volume = std::clamp(m.volume + (key == '-' ? -5 : 5), 0, 100);
    system_volume.set(m.volume);
    return m.volume;
}

void Controller::audio() {
    try {
        const auto& m=model;
        const auto& tuning=m.listen.preset.tuning;
        int low=m.narrow ? m.cursor-180 : 100, high=m.narrow ? m.cursor+180 : 3100;
        radio.cw_pitch(m.cursor); // CW decodes at the cursor
        if (m.page==Page::Listen) { low=tuning.low(); high=tuning.high(); }
        // On the device +/- set the system level; ZeroDX's own gain stays full.
        radio.audio(m.muted,system_volume.level() ? 100 : m.volume,low,high);
    }
    catch (const std::exception& ex) { model.muted = true; notify(ex.what()); }
}

void Controller::edit(int code) {
    auto& m = model;
    if (code == 8) { if (!m.entry.empty()) m.entry.pop_back(); return; }
    if (code != 13) {
        if (code >= 33 && code < 127 && m.entry.size() < 128) m.entry += char(code);
        return;
    }
    if (m.page == Page::Dial) {
        m.controls.dial = integer(m.entry, 2000000000);
        start();
    } else {
        if (m.controls.policy == Policy::LocalOnly) { notify("USB only: change policy"); return; }
        auto pos = m.entry.find(':');
        auto host = m.entry.substr(0, pos);
        if (host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != host.npos)
            throw std::invalid_argument("Enter a host or IPv4 address");
        int port = pos != m.entry.npos ? integer(m.entry.substr(pos + 1), 65535) :
            m.manual == Source::Spy ? 5555 : m.manual == Source::RtlTcp ? 1234 : 8073;
        auto type = m.manual == Source::Spy ? "spy" : m.manual == Source::RtlTcp ? "rtl_tcp" :
                    m.manual == Source::KiwiIQ ? "kiwi-iq" : "kiwi";
        std::ofstream out(options.root / "manual.json");
        out << "[{\"source\":\"" << type << "\",\"host\":\"" << host << "\",\"port\":" << port << "}]";
        out.close();
        if (!out) throw std::runtime_error("Cannot save receiver");
        open(Page::Receivers);
        notify("Manual host saved");
    }
}

void Controller::escape_progress(int percent) {
    if (model.exit_percent == percent) return;
    model.exit_percent = percent;
    dirty = true;
}

void Controller::key(int code) {
    dirty = true;
    if (code >= '4' && code <= '8') {
        const auto action = softkeys(model)[code-'4'];
        if (action.key) code = action.key;
    }
    try { handle(code); } catch (const std::exception& e) { notify(e.what()); }
}

void Controller::handle(int c) {
    auto& m = model;
    auto& s = m.search;
    auto& r = m.controls;
    if (c == 1005) { m.quit = true; return; }
    if (m.page==Page::About && c!='t' && c!='q' && c!='k') {
        if (c==27 || c=='o') {
            open(Page::Settings);
            m.selected=about_row;
        }
        return;
    }
    if (m.page==Page::Files && m.confirm_delete && c!='q' && c!='t') {
        m.confirm_delete = false;
        if (c==13) delete_file();
        return;
    }
    if (m.page==Page::Home && c=='l') {
        if (s.active() || m.waiting) { notify("K stops reception before Listen"); return; }
        listen_open();
        return;
    }
    // Airport search is free text: T and Q are letters there, not theme/quit.
    const bool typing=m.page==Page::Listen && m.listen.panel==ListenView::Panel::Airport && m.listen.air.typing;
    if (m.page==Page::Listen && (typing || (c!='t' && c!='q'))) { listen_key(c); return; }
    if (m.page==Page::Multi && c!='t' && c!='q') { multi_key(c); return; }
    if (m.page==Page::Home && c=='u') {
        if (s.active() || m.waiting) { notify("K stops reception before Multi"); return; }
        m.multi.selected=r.locked;
        m.multi.status.clear();
        open(Page::Multi);
        refresh(true);
        return;
    }
    if (m.page == Page::Lab && c != 't' && c != 'q') { lab_key(c); return; }
    if (m.page==Page::Signal && c!='t' && c!='q' && c!='k') {
        if (c==27) open(Page::Radio);
        else if (c=='v') probe_signal();
        else if (c==13) switch_signal();
        return;
    }
    if (m.page==Page::Radio && c=='v') { probe_signal(); return; }
    // A on the waterfall: pick another mode and restart in it.
    // Also after a failed or finished session, while its receiver is shown.
    if ((m.page==Page::Radio || m.page==Page::Decode) && c=='a' && (s.active() || m.waiting || s.current())) {
        if (m.dx.hunter.active()) { notify("DX Hunter is pinned. K to stop."); return; }
        const auto mode = s.current() ? s.request.mode : m.controls.mode;
        m.mode_row = int(std::ranges::find(mode_order, mode) - std::begin(mode_order));
        m.mode_return = m.page;
        open(Page::Modes);
        return;
    }
    if (m.page != Page::Dial && m.page != Page::Host && dx_key(c)) return;
    if (c == 27) {
        if (m.page == Page::Home) notify("Hold Esc for 3 seconds to exit");
        else if (m.page == Page::Detail || m.page == Page::Map || m.page == Page::Help || m.page == Page::Dial || m.page == Page::Host) {
            if (m.page != Page::Detail) m.selected = previous_selection;
            m.page = m.back;
            if (listening(m.page)) m.selected = std::min(m.selected, std::max(0, int(m.rows.size())-1));
            m.back = Page::Home;
        } else if (listening(m.page)) {
            if (m.waiting || (s.active() && !m.dx.hunter.active() && s.status != Status::Confirmed && s.status != Status::Replay)) {
                m.waiting = false;
                change(s.cancel());
            }
            open(Page::Home);
        } else if (m.page == Page::Modes) open(m.mode_return);
        else open((s.active() || m.waiting) ? Page::Radio : Page::Home);
        return;
    }
    if (m.page == Page::Dial || m.page == Page::Host) { edit(c); return; }
    if (c == 't') { m.light = !m.light; store.set("theme", m.light ? "light" : "dark"); return; }
    if (c == 'm' || c == '-' || c == '=' || c == '+') {
        if (c == 'm') m.muted = !m.muted;
        else step_volume(c);
        audio();
        notify(m.muted ? "Muted" : (system_volume.level() ? "Cardputer volume " : "Volume ") + std::to_string(m.volume));
        return;
    }
    if (c == 'q') { m.quit = true; return; }
    if (c == 'h' && m.page != Page::Help) { open(Page::Help); return; }
    if (c == 's') { open(Page::Receivers); return; }
    if (c == 'p') { open(Page::Files); return; }
    if (c == 'o') { open(Page::Settings); return; }
    if (c == 'd') { open(Page::Dial); return; }
    if (c == 'g' && m.page != Page::Map) { open(Page::Map); return; }
    if (c == 'r' && s.current()) { notify(radio.save(options.root / "recordings", *s.current(), s.request.mode)); return; }
    if (c == 'n' && s.active() && s.status != Status::Replay) {
        if (m.dx.hunter.active()) { rotate(true); return; }
        auto action = s.next(Clock::now());
        if (action == Action::None) notify(s.note);
        else change(action);
        return;
    }
    if (c == 'l' && s.current() && s.current()->receiver.source != Source::Replay) {
        if (m.dx.hunter.active()) { notify("DX Hunter is pinned. K to stop."); return; }
        s.lock(r.locked.empty());
        r.locked = s.request.locked;
        update_alternatives();
        notify(r.locked.empty() ? "Receiver unlocked" : "Receiver locked");
        return;
    }
    if (c == 'k') { m.waiting = false; change(s.cancel()); open(Page::Home); return; }
    if (c == 'a' && m.page != Page::Receivers) { m.waiting = false; open(Page::Home); return; }
    int delta = (c == 1001 || c == 'f' || c == 1003 || c == 'z') ? -1 :
                (c == 1002 || c == 'x' || c == 1004 || c == 'c') ? 1 : 0;
    bool sideways = c == 1003 || c == 1004 || c == 'z' || c == 'c';
    if (m.page == Page::Modes) {
        if (delta) m.mode_row = wrap(m.mode_row, delta, std::size(mode_order));
        if (c == 13 && m.mode_return != Page::Home) switch_mode(mode_order[m.mode_row]);
        else if (c == 13) { r.mode = mode_order[m.mode_row]; r.dial = 0; open(Page::Home); }
        return;
    }
    if (m.page == Page::Country) {
        if (delta) m.country_row = wrap(m.country_row, delta, m.countries.size());
        if (c == 13 && !m.countries.empty()) {
            m.country = m.countries.at(m.country_row).code;
            store.set("country", m.country);
            merge();
            update_alternatives();
            notify(m.country.empty() ? "All countries" : "Public receivers in " + m.countries.at(m.country_row).name);
            open(Page::Receivers);
        }
        if (c == 27) open(Page::Receivers);
        return;
    }
    if (m.page == Page::Home) {
        if (c == 'v') {
            m.mode_row = int(std::ranges::find(mode_order, r.mode) - std::begin(mode_order));
            m.mode_return = Page::Home;
            open(Page::Modes);
            return;
        }
        if (delta && !sideways) {
            const int at = int(std::ranges::find(mode_order, r.mode) - std::begin(mode_order));
            r.mode = mode_order[wrap(at, delta, std::size(mode_order))];
            r.dial = 0;
        }
        if ((delta && sideways) || c == 'b') {
            auto list = manual_frequencies(r.mode);
            list.insert(list.begin(), 0);
            auto i = std::ranges::find(list, r.dial) - list.begin();
            r.dial = list[wrap(i, c == 'b' ? 1 : delta, list.size())];
        }
        if (c == 13) start();
        if (c == ' ' && (s.active() || s.status == Status::Finished)) open(Page::Radio);
    } else if (m.page == Page::Radio || m.page == Page::Decode) {
        if (c == ' ' || c == 13) {
            if (!s.active() && s.status != Status::Finished && !m.waiting) { start(); return; }
            if (c == 13 && m.page == Page::Decode && !m.rows.empty()) open(Page::Detail);
            else m.page = m.page == Page::Radio ? Page::Decode : Page::Radio;
        } else if (c == 'b') open(Page::Home);
        else if (c == 'w') {
            m.narrow = !m.narrow;
            audio();
            notify(m.narrow ? "Narrow filter, 10 Hz cursor steps" : "Wide filter, 50 Hz cursor steps");
        }
        else if (c == '[' || c == ']' || c == '0') { radio.seek(c == '[' ? -5 : c == ']' ? 5 : 0); notify(c == '0' ? "Live edge" : "Audio seek 5 s"); }
        else if (delta && sideways && s.current() && s.current()->receiver.source != Source::Replay) {
            r.mode = s.request.mode;
            r.dial = std::clamp(s.current()->dial + delta * 100, 1, 2000000000);
            start();
        } else if (delta && m.page == Page::Decode) m.selected = wrap(m.selected, delta, m.rows.size());
        // Fine steps go with the narrow (+/-180 Hz) listening filter.
        else if (delta) { m.cursor = std::clamp(m.cursor + delta * (m.narrow ? 10 : 50), 200, 3800); audio(); }
    } else if (m.page == Page::Detail) {
        // The view limits the scroll to the end of the message.
        if (delta && sideways) {
            m.selected = std::clamp(m.selected + delta, 0, std::max(0, int(m.rows.size()) - 1));
            m.detail_row = 0;
        } else if (delta) m.detail_row = std::max(0, m.detail_row + delta);
    } else if (m.page == Page::Files) {
        if (delta) m.selected = wrap(m.selected, delta, m.files.size());
        if (c == 8 && !m.files.empty()) { m.confirm_delete = true; return; }
        if (c == 13 && !m.files.empty()) {
            if (m.files.at(m.selected).name.ends_with(".wav")) { select_file(m.files.at(m.selected).host); return; }
            c='v';
        }
        if (c == 'v') {
            if (m.files.empty()) { notify("No files in recordings"); return; }
            if (m.waiting || m.search.active()) { notify("K stops reception before Radio Lab"); return; }
            m.lab = {};
            if (system_volume.level()) m.lab.volume = m.volume;
            m.lab.input.path = m.files.at(m.selected).host;
            const auto ext=m.lab.input.path.extension();
            if (ext==".dis") m.lab.input.config.kind=hf::Kind::Ais;
            else if (ext==".wav") m.lab.flat_wav=Wave(m.lab.input.path).rate()==48000;
            else m.lab.input.config.kind=hf::Kind::Hfdl;
            m.page = Page::Lab;
            m.hint.clear();
        }
    } else if (m.page == Page::Receivers) {
        if (delta) m.selected = wrap(m.selected, delta, m.receivers.size());
        if (c == 'u') { merge(); refresh(true); }
        if (c == 'w') { country_open(); return; }
        if (c == 'a') {
            if (m.dx.hunter.active()) { notify("DX Hunter is pinned. K to stop."); return; }
            r.locked.clear(); s.lock(false); update_alternatives(); notify("Automatic selection");
        }
        if (c == 'e') open(Page::Host);
        if (m.receivers.empty()) return;
        auto& rx = m.receivers.at(m.selected);
        if (c == 'v') { rx.favorite = !rx.favorite; store.set("favorite:" + rx.id, rx.favorite ? "1" : "0"); }
        if (c == 13) {
            if (!rx.available) { notify("Unavailable - refresh"); return; }
            r.locked = rx.id;
            start();
        }
    } else if (m.page == Page::Settings) {
        if (delta && !sideways) m.selected = wrap(m.selected, delta, settings.size());
        if (m.selected==about_row) {
            if (c==13 || c==1004) open(Page::About);
            return;
        }
        if (c != 13 && !sideways) return;
        if (!delta) delta = 1;
        if (m.selected == 0) {
            if (options.offline) { notify("Offline launch"); return; }
            if (!r.locked.empty()) { notify("Unlock receiver first"); return; }
            r.policy = Policy(wrap(int(r.policy), delta, 4));
            if (r.policy == Policy::LocalOnly) cancel_fetch.request_stop();
            m.waiting = false;
            if (s.active() && s.status != Status::Replay) change(s.cancel());
            store.set("policy", std::to_string(int(r.policy)));
            merge();
        } else if (m.selected == 1) handle('t');
        else if (m.selected == 2) handle('m');
        else {
            constexpr Source types[]{Source::Kiwi, Source::KiwiIQ, Source::Spy, Source::RtlTcp};
            auto i = std::ranges::find(types, m.manual) - types;
            m.manual = types[wrap(i, delta, 4)];
        }
    }
}
} // namespace zdx
