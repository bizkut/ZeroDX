#pragma once
#include "src/app/radio.hpp"
#include "core/country.hpp"
#include "src/model/model.hpp"
#include "src/model/store.hpp"
#include "src/platform/system_volume.hpp"
#include "src/reactive/subjects.h"
#include <future>
#include <map>

namespace zdx {
struct Launch {
    std::filesystem::path root, replay;
    Mode mode = Mode::FT8;
    bool offline = false, no_usb = false, no_directory = false;
};

class Controller {
public:
    explicit Controller(Launch options);
    ~Controller();
    Model model;
    reactive::IntSubject revision;
    Radio radio;
    void key(int code);
    void escape_progress(int percent);
    void tick();
    void notify(std::string text);
    void open(Page page);
private:
    using Clock = std::chrono::steady_clock;
    Launch options;
    Store store;
    SystemVolume system_volume;
    int step_volume(int key); // '-' or '+'/'=': system level on the device
    std::shared_ptr<struct MultiJob> multi_job;
    void multi_key(int code);
    void multi_tick();
    void multi_start();
    std::vector<std::string> attempted;
    // Receivers whose owner refused apps this session (KiwiSDR app limit).
    // Automatic choices skip them; a receiver the operator chose is still
    // used and reports the refusal. In memory only: owners change settings.
    std::vector<std::string> refused;
    bool note_refusal(const std::string& receiver, std::string_view error);
    void skip_refused(auto& list, auto id) const {
        std::erase_if(list, [&](const auto& item) { return std::ranges::find(refused, id(item)) != refused.end(); });
    }
    void listen_key(int code);
    void listen_tick(Clock::time_point now);
    void listen_event(const RadioEvent& event);
    void listen_tune(bool wait);
    void listen_stop(std::string reason={});
    void listen_open();
    void listen_replay(const Receiver&,Tuning);
    void scan_open(int band);
    void scan_tick(Clock::time_point now);
    void scan_listen(size_t hit, bool wait);
    void scan_sweep();
    void scan_hold(size_t hit);
    void scan_name(size_t hit);
    void scan_follow(Clock::time_point now);
    void air_open();
    void air_key(int code);
    void air_listen(int freq, bool wait);
    void beacon_open();
    void beacon_tick();
    std::future<BeaconId> beacon_job;
    Clock::time_point scan_started{};
    Clock::time_point scan_mark{}; // naming deadline, or since when an activity hold is quiet
    Clock::time_point scan_tick_at{}; // last tick of an activity hold, to total open squelch
    std::optional<ListenView::Preset> before_replay;
    Clock::time_point tune_after{}, listen_deadline{};
    std::shared_ptr<struct LabJob> lab_job;
    std::future<std::string> lab_save;
    void lab_tick();
    void lab_key(int code);
    std::future<SignalId> analysis;
    void probe_signal();
    void probe_tick();
    void switch_signal();
    std::future<LogPage> reading;
    std::future<std::set<std::string>> baseline;
    std::stop_source stop_read;
    bool reload = false;
    void load_log();
    void process_dx(Clock::time_point now);
    void init_dx();
    bool dx_key(int code);
    void identify();
    void rotate(bool next);
    Directory remote; // Airspy and KiwiSDR rows, country codes in region
    std::shared_ptr<const CountryMap> country_map;
    const CountryMap* countries(); // loaded on first use; null if the asset is missing
    void country_open();
    void switch_mode(Mode mode);
    std::vector<Receiver> local;
    // Live IQ windows restricted SpyServers reported this run, by receiver
    // id; applied over the directory's (possibly stale) coverage.
    std::map<std::string, std::pair<int64_t, int64_t>> spy_windows;
    std::future<std::array<Directory, 2>> fetching; // Airspy, KiwiSDR
    std::future<std::vector<Receiver>> enumerating;
    std::stop_source cancel_fetch;
    Clock::time_point refreshed{}, scanned{}, hint_until{}, redraw{};
    bool dirty = true, rechecking = false;
    void update_alternatives();
    int previous_selection = 0;
    void refresh(bool network);
    void merge();
    void start();
    void change(Action action);
    void select_file(const std::filesystem::path& path);
    void delete_file();
    void dispatch(RadioEvent event);
    void handle(int code);
    void audio();
    void edit(int code);
};
}
