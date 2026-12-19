#pragma once

#include <memory>
#include <string>

namespace zdx {

// Owns LVGL and its default display. Use on the thread that runs lv_timer_handler().
class Display {
public:
    Display();
    ~Display();

    // 0: none; otherwise lowercase ASCII, 1001–1004 (up/down/left/right), or 1005 (close).
    // Escape emits 27 on a short release or 1005 after a three-second hold.
    int key();
    // Current Escape hold as an integer percentage, or 0 when idle.
    int escape_progress() const;
    // Write the last rendered 320x170 framebuffer; failures are reported by exception.
    void screenshot(const std::string& png);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace zdx
