#include "src/platform/display.hpp"
#include "src/platform/escape.hpp"

#define SDL_MAIN_HANDLED
#include "src/platform/sdl_input.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace std::chrono_literals;
using zdx::detail::EscapeAction;

namespace {

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void hold_boundaries() {
    zdx::detail::EscapeHold<std::chrono::microseconds> escape;
    escape.press(1s);
    check(escape.progress(2500ms) == 50, "Escape progress should reflect time held");
    check(escape.progress(3999999us) == 99, "Escape progress should not round up early");
    check(escape.expire(3999999us) == EscapeAction::none, "Escape triggered before three seconds");
    check(escape.release(3999999us) == EscapeAction::back, "Release just under three seconds should go back");
    check(escape.release(4s) == EscapeAction::none, "Repeated release should do nothing");

    escape.press(5s);
    escape.press(7s);
    check(escape.release(8s) == EscapeAction::close, "Release at three seconds should close despite repeated press");

    escape.press(9s);
    check(escape.expire(12s) == EscapeAction::close, "Held Escape should close at three seconds");
    check(escape.progress(13s) == 100, "Held Escape progress should stop at 100");
    check(escape.expire(13s) == EscapeAction::none && escape.release(13s) == EscapeAction::none,
          "Held Escape should not fire again on poll or release");

    escape.press(14s);
    escape.cancel();
    check(escape.progress(18s) == 0 && escape.expire(18s) == EscapeAction::none &&
              escape.release(18s) == EscapeAction::none,
          "Canceled Escape should lose progress and emit neither action");
    escape.press(19s);
    check(escape.release(20s) == EscapeAction::back, "A new press should work after cancellation");
}

void enqueue(SDL_Event event) {
    // SDL_PushEvent overwrites timestamps. PeepEvents queues the supplied
    // event verbatim so tests can cross the deadline without sleeping.
    check(SDL_PeepEvents(&event, 1, SDL_ADDEVENT, 0, 0) == 1, "Could not enqueue SDL event");
}

void key_event(Uint32 window, Uint32 type, Uint32 time, SDL_Keycode key, bool repeat = false) {
    SDL_Event event{};
    event.key.type = type;
    event.key.timestamp = time;
    event.key.windowID = window;
    event.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
    event.key.repeat = repeat;
    event.key.keysym.sym = key;
    enqueue(event);
}

// sdl2-compat cannot inject SDL2 text and window events into the SDL3
// queue. Exercise those event types at the same input boundary as the app.
void focus_and_text() {
    zdx::detail::SdlEscape input;
    SDL_Event press{}, release{}, focus{}, text{};
    press.key.type = SDL_KEYDOWN;
    press.key.keysym.sym = SDLK_ESCAPE;
    release.key.type = SDL_KEYUP;
    release.key.timestamp = 1000;
    release.key.keysym.sym = SDLK_ESCAPE;
    focus.window.type = SDL_WINDOWEVENT;
    focus.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    text.text.type = SDL_TEXTINPUT;
    text.text.text[0] = 'X';
    input.consume(press);
    check(input.consume(text), "text escaped a hold");
    input.consume(focus);
    input.consume(release);
    check(input.release() == EscapeAction::none && !input.hold.held(), "focus loss did not cancel");
    input.consume(press);
    input.consume(release);
    input.consume(focus);
    check(input.release() == EscapeAction::none, "synthetic keyup before focus loss navigated back");
    input.consume(press);
    input.consume(release);
    check(input.release() == EscapeAction::back && !input.consume(text), "input did not recover after focus loss");
    input.consume(press);
    focus.window.event = SDL_WINDOWEVENT_CLOSE;
    input.consume(focus);
    check(!input.hold.held(), "window close left pending hold");
}

void sdl_input() {
    zdx::Display display;
    SDL_Event opened{};
    check(SDL_PeepEvents(&opened, 1, SDL_PEEKEVENT, SDL_WINDOWEVENT, SDL_WINDOWEVENT) == 1,
          "SDL did not publish a window event for the display");
    const Uint32 window = opened.window.windowID;
    check(display.key() == 0 && display.escape_progress() == 0, "Display should start idle");

    auto start = SDL_GetTicks() - 4000;
    key_event(window, SDL_KEYDOWN, start, SDLK_ESCAPE);
    key_event(window, SDL_KEYDOWN, start + 1000, SDLK_UP);
    key_event(window, SDL_KEYUP, start + 2999, SDLK_ESCAPE);
    key_event(window, SDL_KEYUP, start + 3000, SDLK_ESCAPE);
    key_event(window, SDL_KEYDOWN, start + 3001, SDLK_RIGHT);
    check(display.key() == 27, "A queued short release should go back and discard commands during the hold");
    check(display.key() == 1004 && display.key() == 0 && display.escape_progress() == 0,
          "Short release should fire once and preserve commands entered afterward");

    start = SDL_GetTicks() - 4000;
    key_event(window, SDL_KEYDOWN, start, SDLK_ESCAPE, true);
    key_event(window, SDL_KEYUP, start + 3000, SDLK_ESCAPE);
    check(display.key() == 0, "SDL autorepeat should not start an Escape hold");
    key_event(window, SDL_KEYDOWN, start, SDLK_ESCAPE);
    key_event(window, SDL_KEYDOWN, start + 1000, SDLK_ESCAPE, true);
    key_event(window, SDL_KEYDOWN, start + 2000, SDLK_ESCAPE);
    key_event(window, SDL_KEYUP, start + 3000, SDLK_ESCAPE);
    check(display.key() == 1005 && display.key() == 0 && display.escape_progress() == 0,
          "SDL release at the deadline should close once; repeats must not restart the timer");

    start = SDL_GetTicks() - 4000;
    key_event(window, SDL_KEYDOWN, start, SDLK_ESCAPE);
    check(display.key() == 1005 && display.escape_progress() == 100, "SDL should close without requiring release");
    key_event(window, SDL_KEYDOWN, start + 4000, SDLK_ESCAPE);
    key_event(window, SDL_KEYDOWN, start + 4000, SDLK_LEFT);
    check(display.key() == 0, "A fired hold should still suppress duplicates and other commands until release");
    key_event(window, SDL_KEYUP, start + 4000, SDLK_ESCAPE);
    check(display.key() == 0 && display.escape_progress() == 0, "Release after a timeout should emit nothing");

    start = SDL_GetTicks() - 4000;
    key_event(window, SDL_KEYDOWN, start, SDLK_ESCAPE);
    SDL_Event quit{};
    quit.type = SDL_QUIT;
    enqueue(quit);
    key_event(window, SDL_KEYUP, start + 4000, SDLK_ESCAPE);
    check(display.key() == 1005 && display.key() == 0 && display.escape_progress() == 0,
          "Window close should still work during an Escape hold and must not leave another close pending");
}

} // namespace

int main() try {
    hold_boundaries();
    focus_and_text();
    sdl_input();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
