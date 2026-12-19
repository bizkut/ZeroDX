#pragma once
#include "core/search.hpp"
#include "core/station.hpp"
#include <set>

namespace zdx {
// Unlike discovery, rotation never changes antennas. Each dwell gets a fresh
// generation and the original receiver's session cap spans the whole rotation.
class Hunter {
public:
    using Time = Search::Time;
    static int periods(Mode mode);
    bool begin(Request request, const std::vector<Receiver>& receivers,
               const std::vector<HistoryEntry>& history, int64_t utc, Time now);
    bool active() const { return !route.empty(); }
    bool expired(Time now) const { return active() && now >= deadline; }
    Action tune(Search& search, Time now, bool next);
    void stop() { route.clear(); }
    void reset_dwell() { first_audio.reset(); }
    void audio(Time now) { if (!first_audio) first_audio = now; }
    bool due(const Search& search, Time now) const;
    void watch(std::string_view calls);
    std::string watched() const;
    std::string observe(const Station& tx, Source source);
    unsigned bands = 7; // bit positions in frequencies(mode)
    bool new_countries = true;
    std::set<std::string> countries;
    std::vector<std::string> alerts;
private:
    std::vector<Candidate> route;
    Request request;
    size_t index = 0;
    Time deadline{};
    std::optional<Time> first_audio;
    std::set<std::string> watches, alerted;
};
}
