#pragma once
#include "core/airband.hpp"
#include "core/ndb.hpp"
#include "core/scan.hpp"
#include <ctime>
#include <memory>
#include "core/listen.hpp"
#include <array>

namespace zdx {
struct ListenView {
    enum class Panel { Main, Dial, Bands, Memory, Scan, Airport, Beacon } panel=Panel::Main;
    struct Beacon {
        std::shared_ptr<const BeaconList> list;
        BeaconId id;
        std::vector<BeaconMatch> matches; // point into `list`
        int dial=0, seconds=0;
        bool pending=false;
    } beacon;
    struct Air {
        std::shared_ptr<const Airband> db;
        std::vector<int> results;       // airport indices from the last search
        int airport=-1, row=0, freq=0;  // airport -1: results list
        bool typing=false;
        std::string status;
        const Airport* current() const { return db && airport>=0 ? &db->airports()[airport] : nullptr; }
    } air;
    std::string label;  // "WMKK TWR" while tuned from an airport card
    std::string pinned; // receiver chosen for that frequency; overrides `selected`
    // station: schedule hint (HF AM) or RDS name (broadcast). count/last:
    // detections and the UTC of the latest one (activity). misses: NFM holds
    // in a row whose squelch opened for less than 1 s (interference, data
    // bursts); at 2 the channel is still logged but no longer held.
    struct Hit {
        int hz; float db; std::string station; int count=0; std::time_t last=0; int misses=0;
        bool locked_out() const { return misses>=2; }
    };
    struct Scan {
        std::vector<Hit> hits;           // ascending RF, at or above the scan threshold
        std::vector<ScanLevel> sweep;    // broadcast: every level of the sweep, for peak picking
        std::string receiver, status;
        int band=-1, done=0, total=0, row=0, seconds=0;
        bool pending=false, running=false;
        // Broadcast: after the sweep each station is tuned until its RDS name
        // arrives or the wait ends, strongest first (weak ones rarely carry
        // decodable RDS): naming steps through order, indices into hits.
        int naming=-1;
        std::vector<int> order;
        // Activity: sweeps repeat; holding is the hit being listened to until
        // the squelch stays closed (NFM) or the hold ends (AM).
        bool activity=false;
        int sweeps=0, holding=-1;
        int failures=0;        // consecutive failed sweeps; a public server may drop a session
        double open_seconds=0; // squelch open during the current hold
        std::optional<Receiver> rx;      // the receiver every sweep and listen uses
        bool active() const { return pending || running || naming>=0 || holding>=0; }
    } scan;
    enum class State { Setup, Pending, Connecting, Live, Replay, Finished } state=State::Setup;
    struct Preset { Tuning tuning; int band=0, step=0; } preset;
    std::array<std::optional<Preset>,5> memories;
    std::string selected, status, hint;
    std::optional<Candidate> source;
    int row=0, cursor=1000;
    int64_t schedule_time=0;
    // Zero follows the bank. Memories store the index: append only.
    static constexpr std::array steps{0,10,100,1000,5000,12500,25000,100000};
    bool squelch=true;  // NFM noise squelch gates audio
    bool carrier=false; // NFM squelch currently open; SAM locked to the carrier
    std::string rds;    // "PI:ABCD PS:NAME" from broadcast FM
    bool playing_file() const { return state==State::Replay || state==State::Finished; }
    bool receiving() const { return state!=State::Setup && !playing_file(); }
};
}
