#pragma once
#include "core/discovery.hpp"
#include <chrono>

namespace zdx {

enum class Status { Idle, Connecting, Streaming, Signal, Confirmed, Quiet, Failed, Cancelled, Replay, Finished };
enum class Action { None, Start, Stop };

// Only the control thread advances this state. The generation travels with each
// worker callback, so a delayed decode can never confirm a different antenna.
class Search {
public:
    using Time = std::chrono::steady_clock::time_point;
    Action begin(Request request, std::vector<Candidate> list, Time now);
    Action next(Time now);
    Action cancel();
    Action failed(uint64_t generation, std::string reason, Time now);
    Action update(Time now);
    Action decoded(uint64_t generation, bool valid, Time now);
    void stream(uint64_t generation, bool gap, bool signal);
    void finish(uint64_t generation);
    void lock(bool enabled);
    void alternatives(std::vector<Candidate> ranked);
    Action recheck(const std::vector<Receiver>& available, Time now);
    bool fixed() const { return request.dial && !request.locked.empty(); }
    bool active() const;
    const Candidate* current() const { return index < trials.size() ? &trials[index] : nullptr; }
    Request request;
    Status status = Status::Idle;
    std::string note;
    uint64_t generation = 0;
    int attempts = 0, windows = 0;
private:
    std::vector<Candidate> trials;
    size_t index = 0;
    bool retried = false, had_stream = false;
    // Locked receiver: whether it streamed this session, reconnects in a row,
    // when the next one is due, and when the session on it began (kept across
    // reconnects, so a server's time limit counts the whole session).
    bool streamed_here = false;
    int reconnects = 0;
    Time deadline{}, started{}, held{}, retry_at{};
    Action advance(Time now, bool manual);
    Action start(Time now);
};
} // namespace zdx
