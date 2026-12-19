#pragma once
#include "escape.hpp"
#include <SDL.h>
#include <cstdint>
#include <utility>

namespace zdx::detail {
using SdlTime = std::chrono::duration<uint32_t, std::milli>;

// Process events in source-clock order. SDL can synthesize a release just
// before focus loss, so commit it only at the next input or end of the batch.
class SdlEscape {
public:
    EscapeHold<SdlTime> hold;
    bool consume(const SDL_Event& event) {
        switch (event.type) {
        case SDL_WINDOWEVENT:
            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_CLOSE) {
                hold.cancel();
                pending = EscapeAction::none;
            }
            return false;
        case SDL_KEYDOWN:
            if (event.key.keysym.sym != SDLK_ESCAPE) return hold.held();
            if (!event.key.repeat) hold.press(SdlTime(event.key.timestamp));
            return true;
        case SDL_KEYUP:
            if (event.key.keysym.sym == SDLK_ESCAPE && hold.held()) pending = hold.release(SdlTime(event.key.timestamp));
            return true;
        case SDL_TEXTINPUT: return hold.held();
        default: return false;
        }
    }
    EscapeAction release() { return std::exchange(pending, EscapeAction::none); }
private:
    EscapeAction pending = EscapeAction::none;
};
}
