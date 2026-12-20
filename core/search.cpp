#include "search.hpp"
#include "core/session.hpp"
#include <algorithm>

namespace zdx {
using namespace std::chrono;
namespace {
// Whole-search budget: WSPR's 2-minute slots get 15 minutes; continuous
// modes get three dwells.
seconds budget(Mode mode) { return seconds(mode == Mode::WSPR ? 900 : std::max(180, 3 * dwell_seconds(mode))); }
}

bool Search::active() const {
    return status == Status::Connecting || status == Status::Streaming || status == Status::Signal ||
           status == Status::Confirmed || status == Status::Quiet || status == Status::Replay;
}

Action Search::begin(Request controls, std::vector<Candidate> list, Time now) {
    request = std::move(controls);
    trials = std::move(list);
    index = 0;
    attempts = windows = 0;
    retried = had_stream = false;
    retry_at = {};
    deadline = now + budget(request.mode);
    if (!current()) {
        ++generation;
        status = Status::Failed;
        note = "No compatible receiver";
        return Action::Stop;
    }
    return start(now);
}

Action Search::start(Time now) {
    ++generation;
    if (!retried) {
        ++attempts;
        held = now;
        streamed_here = false;
        reconnects = 0;
    }
    started = now;
    windows = 0;
    status = current()->receiver.source == Source::Replay ? Status::Replay : Status::Connecting;
    note = retried ? "Reconnecting" : current()->reason;
    return Action::Start;
}

void Search::lock(bool enabled) {
    request.locked = enabled && current() ? current()->receiver.id : "";
}

void Search::alternatives(std::vector<Candidate> ranked) {
    if (!active() || status == Status::Replay) return;
    trials.resize(index + 1);
    for (auto& candidate : ranked) {
        if (std::none_of(trials.begin(), trials.begin() + index + 1, [&](const Candidate& tried) {
            return tried.receiver.id == candidate.receiver.id && tried.dial == candidate.dial;
        })) trials.push_back(std::move(candidate));
    }
}

Action Search::recheck(const std::vector<Receiver>& available, Time now) {
    // Revalidate a directory-derived trial after a long dwell on another
    // receiver. A changed shared tuning window can disqualify the same host.
    while (status == Status::Connecting && current()->receiver.public_directory) {
        auto check = request;
        check.dial = current()->dial;
        check.locked = current()->receiver.id;
        auto candidates = rank(check, available, {}, 0);
        if (!candidates.empty() && candidates.front().receiver.public_directory) {
            trials[index].receiver = std::move(candidates.front().receiver);
            return Action::Start;
        }
        note = "No longer available on this band";
        status = Status::Failed;
        if (advance(now, false) == Action::Stop) return Action::Stop;
    }
    return status == Status::Connecting ? Action::Start : Action::None;
}

Action Search::advance(Time now, bool manual) {
    if (manual && fixed()) { note = "Unlock to change receiver"; return Action::None; }
    const bool connected = status == Status::Streaming || status == Status::Signal || status == Status::Quiet;
    const auto remaining = milliseconds(1000LL * slot_samples(request.mode) / sample_rate);
    size_t next = index + 1;
    while (next < trials.size() && !request.locked.empty() && trials[next].receiver.id != request.locked) ++next;
    if (next >= trials.size() || (!manual && (attempts >= 3 || now + remaining > deadline))) {
        if (manual) { note = "No other eligible pair"; return Action::None; }
        if (connected) {
            status = Status::Quiet;
            note = "No activity confirmed";
            return Action::None;
        }
        ++generation;
        status = Status::Failed;
        if (note.empty()) note = had_stream ? "Reception lost" : "No working stream";
        return Action::Stop;
    }
    if (manual) {
        attempts = 0;
        deadline = now + budget(request.mode);
    }
    index = next;
    retried = false;
    retry_at = {};
    return start(now);
}

Action Search::next(Time now) { return advance(now, true); }
Action Search::cancel() {
    ++generation;
    retry_at = {};
    status = Status::Cancelled;
    note = "Stopped";
    return Action::Stop;
}

void Search::stream(uint64_t id, bool gap, bool signal) {
    if (generation != id || !active() || status == Status::Replay) return;
    if (gap) {
        status = Status::Streaming;
        note = "Gap: resynchronizing";
        windows = 0;
    }
    if (status == Status::Connecting) {
        status = Status::Streaming;
        had_stream = streamed_here = true;
        reconnects = 0;
    }
    if (signal && status == Status::Streaming) status = Status::Signal;
}

Action Search::decoded(uint64_t id, bool valid, Time now) {
    if (generation != id || !active() || status == Status::Replay) return Action::None;
    ++windows;
    if (valid) {
        status = Status::Confirmed;
        note = "Local decode confirmed";
        return Action::None;
    }
    if (status == Status::Confirmed || status == Status::Quiet || fixed()) return Action::None;
    // Continuous modes report fragments as they arrive; only the dwell in
    // update() decides that a receiver has nothing.
    if (!slot_samples(request.mode)) return Action::None;
    // A single assembled JS8 transmission can span nine Normal slots: allow
    // about 150 s at every speed (Normal 10, Slow 5, Fast 15, Turbo 25 slots).
    const int limit = is_js8(request.mode) ? 150 * sample_rate / slot_samples(request.mode) : 2;
    return windows >= limit ? advance(now, false) : Action::None;
}

Action Search::failed(uint64_t id, std::string reason, Time now) {
    if (id != generation || !active()) return Action::None;
    if (status == Status::Confirmed || status == Status::Quiet) {
        deadline = now + budget(request.mode);
        attempts = 1;
    }
    // The owner refuses apps: reconnecting would only be refused again.
    const bool refused = reason.starts_with(owner_refused);
    if (status != Status::Replay && !retried && !refused &&
        (status == Status::Confirmed || status == Status::Quiet || !request.locked.empty())) {
        retried = true;
        return start(now);
    }
    // Unlocked: like Listen, go on with another receiver rather than end on
    // one whose owner refuses apps: an untried one while the search's budget
    // (attempts, time) lasts, else one tried earlier in this search (it may
    // only have been quiet), as a spent search stays on a receiver. Each
    // refusal removes a receiver, so this ends.
    if (refused && request.locked.empty() && status != Status::Replay) {
        const auto bad = current()->receiver.id;
        const auto remaining = milliseconds(1000LL * slot_samples(request.mode) / sample_rate);
        const bool budget = attempts < 3 && now + remaining <= deadline;
        std::vector<Candidate> rest;
        if (budget) rest.assign(trials.begin() + index + 1, trials.end());
        rest.insert(rest.end(), trials.begin(), trials.begin() + index);
        std::erase_if(rest, [&](const Candidate& pair) { return pair.receiver.id == bad; });
        if (!rest.empty()) {
            trials = std::move(rest);
            index = 0;
            retried = false;
            retry_at = {};
            return start(now);
        }
    }
    // Locked on a receiver that has streamed: keep reconnecting, waiting 5,
    // 10, 20, 40 then 60 s, until the server's published session limit
    // (counted from the first connection) or K. A receiver that never
    // streamed still gets one retry only.
    if (status != Status::Replay && !request.locked.empty() && streamed_here && !refused) {
        const int limit = current()->receiver.session_seconds;
        if (limit <= 0 || now - held < seconds(limit)) {
            const int wait = std::min(60, 5 << std::min(reconnects, 4));
            ++reconnects;
            retry_at = now + seconds(wait);
            status = Status::Connecting;
            note = reason + ". Reconnecting in " + std::to_string(wait) + " s";
            return Action::None;
        }
    }
    note = std::move(reason);
    status = Status::Failed;
    const auto& bad = current()->receiver.id;
    trials.erase(std::remove_if(trials.begin() + index + 1, trials.end(),
        [&](const Candidate& pair) { return pair.receiver.id == bad; }), trials.end());
    return advance(now, false);
}

Action Search::update(Time now) {
    if (!active() || status == Status::Replay) return Action::None;
    const auto duration = now - started;
    if (int limit = current()->receiver.session_seconds; limit > 0 && now - held >= seconds(limit)) {
        retry_at = {};
        note = "Receiver session expired";
        status = Status::Failed;
        // Respect a server time limit, even if other bands on it were ranked.
        auto id = current()->receiver.id;
        trials.erase(std::remove_if(trials.begin() + index + 1, trials.end(),
            [&](const Candidate& pair) { return pair.receiver.id == id; }), trials.end());
        return advance(now, false);
    }
    if (retry_at != Time{}) {
        if (now < retry_at) return Action::None;
        retry_at = {};
        deadline = now + budget(request.mode);
        return start(now);
    }
    if (status == Status::Confirmed || status == Status::Quiet) return Action::None;
    if (now >= deadline) {
        if (status == Status::Connecting) note = "Search timed out";
        return advance(now, false);
    }
    if (!fixed() && !slot_samples(request.mode) && duration >= seconds(dwell_seconds(request.mode)))
        return advance(now, false);
    return Action::None;
}

void Search::finish(uint64_t id) {
    if (generation == id && status == Status::Replay) {
        status = Status::Finished;
        note = "Replay complete";
    }
}
} // namespace zdx
