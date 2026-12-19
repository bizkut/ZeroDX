#include "hunter.hpp"
#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace zdx {
using namespace std::chrono;
int Hunter::periods(Mode mode) {
    switch (mode) {
    case Mode::FT8: return 4;
    case Mode::FT4: return 8;
    case Mode::JS8: return 10;
    // About 150 s of complete slots per band, like JS8 Normal.
    case Mode::JS8Slow: return 5;
    case Mode::JS8Fast: return 15;
    case Mode::JS8Turbo: return 25;
    case Mode::WSPR: return 1;
    default: return 0; // CW and data modes are not hunted
    }
}

bool Hunter::begin(Request controls, const std::vector<Receiver>& receivers,
                   const std::vector<HistoryEntry>& history, int64_t utc, Time now) {
    stop();
    if (!weak_signal(controls.mode)) return false;
    controls.dial = 0;
    const auto presets = frequencies(controls.mode);
    std::vector<Receiver> permitted;
    for (const auto& r : receivers) {
        if (r.public_directory || r.source == Source::Replay || (r.source != Source::Usb && !r.allow_hunt)) continue;
        permitted.push_back(r);
    }
    auto available = rank(controls, permitted, history, utc);
    auto selected = [&](const auto& pair) {
        auto pos = std::ranges::find(presets, pair.dial) - presets.begin();
        return bands & (1u << pos);
    };
    std::erase_if(available, [&](const auto& pair){ return !selected(pair); });
    for (const auto& first : available) {
        for (const auto& pair : available)
            if (pair.receiver.id == first.receiver.id) route.push_back(pair);
        if (route.size() >= 2) break;
        route.clear();
    }
    if (route.empty()) return false;
    request = std::move(controls);
    request.locked = route.front().receiver.id;
    const int limit = route.front().receiver.session_seconds;
    deadline = limit ? now + seconds(limit) : Time::max();
    index = 0;
    alerted.clear();
    alerts.clear();
    reset_dwell();
    return true;
}

Action Hunter::tune(Search& search, Time now, bool next) {
    if (!active()) return Action::None;
    if (expired(now)) { stop(); return search.cancel(); }
    if (next) index = (index + 1) % route.size();
    request.dial = route[index].dial;
    reset_dwell();
    return search.begin(request, {route[index]}, now);
}

bool Hunter::due(const Search& search, Time now) const {
    if (!active() || !search.active() || !first_audio || search.status == Status::Replay) return false;
    if (request.mode == Mode::CW) return now - *first_audio >= seconds(45);
    return search.windows >= periods(request.mode);
}

void Hunter::watch(std::string_view calls) {
    std::set<std::string> parsed;
    std::string input(calls);
    std::replace(input.begin(), input.end(), ',', ' ');
    std::istringstream stream(input);
    for (std::string call; stream >> call;) {
        for (auto& c : call) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (call.size() < 3 || call.size() > 15 || call.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/") != call.npos ||
            call.find_first_of("0123456789") == call.npos || call.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == call.npos)
            throw std::invalid_argument("Enter calls separated by spaces");
        parsed.insert(call);
    }
    watches = std::move(parsed);
}
std::string Hunter::watched() const {
    std::string result;
    for (const auto& call : watches) {
        if (!result.empty()) result += ' ';
        result += call;
    }
    return result;
}
std::string Hunter::observe(const Station& tx, Source source) {
    if (source == Source::Replay || tx.call.empty()) return {};
    const bool fresh = !tx.country.empty() && countries.insert(tx.country).second;
    if (!active()) return {};
    const bool watch = watches.contains(tx.call) && alerted.insert(tx.call).second;
    if (!watch && !(new_countries && fresh)) return {};
    std::string alert = (watch ? "Watch: " : "DX: ") + tx.call;
    if (new_countries && fresh) alert += "  New: " + tx.country;
    if (alerts.size() == 64) alerts.erase(alerts.begin());
    alerts.push_back(alert);
    return alert;
}
}
