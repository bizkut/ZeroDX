#pragma once

#include <chrono>

namespace zdx::detail {

enum class EscapeAction { none, back, close };

// Time is expressed in the event source's clock. SDL uses wrapping unsigned
// milliseconds; unsigned subtraction measures elapsed time across the wrap.
template<class Time>
class EscapeHold {
public:
    bool held() const { return state_ != State::idle; }

    void press(Time now) {
        if (held()) return;
        started_ = now;
        state_ = State::held;
    }

    EscapeAction release(Time now) {
        auto action = EscapeAction::none;
        if (state_ == State::held)
            action = now - started_ >= threshold ? EscapeAction::close : EscapeAction::back;
        cancel();
        return action;
    }

    EscapeAction expire(Time now) {
        if (state_ != State::held || now - started_ < threshold) return EscapeAction::none;
        state_ = State::fired;
        return EscapeAction::close;
    }

    int progress(Time now) const {
        if (!held()) return 0;
        const auto elapsed = now - started_;
        if (elapsed >= threshold) return 100;
        return static_cast<int>(elapsed.count() * 100 / threshold.count());
    }

    void cancel() { state_ = State::idle; }

private:
    static constexpr auto threshold = std::chrono::duration_cast<Time>(std::chrono::seconds(3));
    enum class State { idle, held, fired };
    State state_ = State::idle;
    Time started_{};
};

} // namespace zdx::detail
