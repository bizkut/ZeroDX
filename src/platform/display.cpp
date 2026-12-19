#include "display.hpp"
#include "escape.hpp"

#include <lvgl.h>
#include <png.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <system_error>
#include <utility>

#if USE_DESKTOP
#define SDL_MAIN_HANDLED
#include "sdl_input.hpp"
#include <string_view>
#else
#include <cstring>
#include <fcntl.h>
#include <cstdlib>
#include <linux/fb.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

namespace zdx {
namespace {

constexpr int width = 320;
constexpr int height = 170;
constexpr int pitch = width * sizeof(uint16_t);
enum Key { up = 1001, down, left, right, close_window };

int escape_key(detail::EscapeAction action) {
    if (action == detail::EscapeAction::back) return 27;
    if (action == detail::EscapeAction::close) return close_window;
    return 0;
}

uint32_t ticks() {
    using namespace std::chrono;
    static const auto epoch = steady_clock::now();
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now() - epoch).count());
}

#if USE_DESKTOP
using EscapeTime = detail::SdlTime;
EscapeTime escape_now() { return EscapeTime(SDL_GetTicks()); }

void require_sdl(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(std::string(operation) + ": " + SDL_GetError());
}

int control_key(SDL_Keycode code) {
    switch (code) {
    case SDLK_UP: return up;
    case SDLK_DOWN: return down;
    case SDLK_LEFT: return left;
    case SDLK_RIGHT: return right;
    case SDLK_RETURN: case SDLK_KP_ENTER: return 13;
    case SDLK_BACKSPACE: return 8;
    default: return 0;
    }
}
#else
using EscapeTime = std::chrono::microseconds;
EscapeTime escape_now() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return std::chrono::seconds(now.tv_sec) + std::chrono::microseconds(now.tv_nsec / 1000);
}

EscapeTime escape_event_time(const input_event& event) {
    return std::chrono::seconds(event.input_event_sec) + std::chrono::microseconds(event.input_event_usec);
}

class Fd {
public:
    Fd() = default;
    Fd(const char* path, int flags) : fd_(open(path, flags | O_CLOEXEC)) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
    void reset(int next = -1) {
        const int previous = std::exchange(fd_, next);
        if (previous >= 0) close(previous);
    }
private:
    int fd_ = -1;
};

constexpr unsigned bits_per_word = sizeof(unsigned long) * 8;
using KeyBits = std::array<unsigned long, KEY_MAX / bits_per_word + 1>;
bool has_key(const KeyBits& bits, unsigned code) {
    return (bits[code / bits_per_word] & (1UL << (code % bits_per_word))) != 0;
}

struct Keyboard {
    Fd fd;
    bool left_shift = false;
    bool right_shift = false;
    bool desynced = false;

    void read_modifiers() {
        KeyBits keys{};
        ioctl(fd.get(), EVIOCGKEY(sizeof(keys)), keys.data());
        left_shift = has_key(keys, KEY_LEFTSHIFT);
        right_shift = has_key(keys, KEY_RIGHTSHIFT);
    }
};

int evdev_key(unsigned code, bool shift) {
    if (code >= KEY_Q && code <= KEY_P) return "qwertyuiop"[code - KEY_Q];
    if (code >= KEY_A && code <= KEY_L) return "asdfghjkl"[code - KEY_A];
    if (code >= KEY_Z && code <= KEY_M) return "zxcvbnm"[code - KEY_Z];
    if (code >= KEY_1 && code <= KEY_0) return (shift ? "!@#$%^&*()" : "1234567890")[code - KEY_1];
    switch (code) {
    case KEY_UP: return up;
    case KEY_DOWN: return down;
    case KEY_LEFT: return left;
    case KEY_RIGHT: return right;
    case KEY_ENTER: case KEY_KPENTER: return 13;
    case KEY_BACKSPACE: case KEY_DELETE: return 8; // Cardputer keyboards report either
    case KEY_SPACE: return ' ';
    case KEY_GRAVE: return shift ? '~' : '`';
    case KEY_MINUS: return shift ? '_' : '-';
    case KEY_EQUAL: return shift ? '+' : '=';
    case KEY_LEFTBRACE: return shift ? '{' : '[';
    case KEY_RIGHTBRACE: return shift ? '}' : ']';
    case KEY_BACKSLASH: return shift ? '|' : '\\';
    case KEY_SEMICOLON: return shift ? ':' : ';';
    case KEY_APOSTROPHE: return shift ? '"' : '\'';
    case KEY_COMMA: return shift ? '<' : ',';
    case KEY_DOT: return shift ? '>' : '.';
    case KEY_SLASH: return shift ? '?' : '/';
    case KEY_KP0: return '0';
    case KEY_KP1: return '1';
    case KEY_KP2: return '2';
    case KEY_KP3: return '3';
    case KEY_KP4: return '4';
    case KEY_KP5: return '5';
    case KEY_KP6: return '6';
    case KEY_KP7: return '7';
    case KEY_KP8: return '8';
    case KEY_KP9: return '9';
    case KEY_KPDOT: return '.';
    case KEY_KPPLUS: return '+';
    case KEY_KPMINUS: return '-';
    case KEY_KPSLASH: return '/';
    case KEY_KPASTERISK: return '*';
    case KEY_KPEQUAL: return '=';
    default: return 0;
    }
}
#endif

} // namespace

struct Display::Impl {
    alignas(LV_DRAW_BUF_ALIGN) std::array<uint16_t, width * height> pixels{};
    bool owns_lvgl = false;
#if USE_DESKTOP
    detail::SdlEscape sdl_escape;
    detail::EscapeHold<EscapeTime>& escape = sdl_escape.hold;
#else
    detail::EscapeHold<EscapeTime> escape;
#endif

    int escape_progress() const { return escape.held() ? escape.progress(escape_now()) : 0; }
    int escape_timeout() { return escape.held() ? escape_key(escape.expire(escape_now())) : 0; }
    int close() {
        escape.cancel();
        return close_window;
    }

#if USE_DESKTOP
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    bool video = false;
    bool started_text_input = false;
    uint32_t window_id = 0;
    SDL_Event event{};
    bool pending_event = false;
    std::string_view pending_text;
#else
    uint8_t* mapping = nullptr;
    size_t mapping_size = 0;
    size_t fb_stride = 0;
    size_t fb_offset = 0;
    Keyboard keyboard;
#endif

    ~Impl() {
        if (owns_lvgl) lv_deinit();
#if USE_DESKTOP
        if (started_text_input) SDL_StopTextInput();
        if (texture) SDL_DestroyTexture(texture);
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        if (video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
#else
        if (mapping) munmap(mapping, mapping_size);
#endif
    }

    void initialize() {
        if (lv_is_initialized()) throw std::runtime_error("LVGL is already initialized");
        open_platform();
        lv_init();
        owns_lvgl = true;
        lv_tick_set_cb(ticks);
        auto* display = lv_display_create(width, height);
        if (!display) throw std::runtime_error("Cannot create LVGL display");
        lv_display_set_driver_data(display, this);
        lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(display, pixels.data(), nullptr, pixels.size() * sizeof(uint16_t),
                               LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_flush_cb(display, flush);
        lv_display_set_default(display);
    }

    static void flush(lv_display_t* display, const lv_area_t* area, uint8_t*) {
        auto* self = static_cast<Impl*>(lv_display_get_driver_data(display));
#if USE_DESKTOP
        (void)area;
        if (lv_display_flush_is_last(display)) self->present(true);
#else
        self->copy_dirty_area(*area);
#endif
        lv_display_flush_ready(display);
    }

#if USE_DESKTOP
    void open_platform() {
        SDL_SetMainReady();
        require_sdl(SDL_InitSubSystem(SDL_INIT_VIDEO) == 0, "Initialize SDL video");
        video = true;
        window = SDL_CreateWindow("ZeroDX", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  width * 3, height * 3, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        require_sdl(window != nullptr, "Create SDL window");
        window_id = SDL_GetWindowID(window);
        renderer = SDL_CreateRenderer(window, -1, 0);
        require_sdl(renderer != nullptr, "Create SDL renderer");
        require_sdl(SDL_RenderSetLogicalSize(renderer, width, height) == 0, "Set SDL logical size");
        require_sdl(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) == 0, "Set SDL background");
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, width, height);
        require_sdl(texture != nullptr, "Create SDL texture");
#if SDL_VERSION_ATLEAST(2, 0, 12)
        SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest);
#endif
        if (!SDL_IsTextInputActive()) {
            SDL_StartTextInput();
            started_text_input = true;
        }
        present(true);
    }

    void present(bool upload) {
        if ((upload && SDL_UpdateTexture(texture, nullptr, pixels.data(), pitch) != 0) ||
            SDL_RenderClear(renderer) != 0 || SDL_RenderCopy(renderer, texture, nullptr, nullptr) != 0) {
            SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Present ZeroDX display: %s", SDL_GetError());
            return;
        }
        SDL_RenderPresent(renderer);
    }

    int typed_key() {
        while (!pending_text.empty()) {
            const unsigned char c = pending_text.front();
            pending_text.remove_prefix(1);
            if (c >= ' ' && c <= '~') return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
        }
        return 0;
    }

    int key() {
        if (const int code = typed_key()) return code;
        while (std::exchange(pending_event, false) || SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                sdl_escape.release();
                return close();
            }
            if (event.type == SDL_WINDOWEVENT) {
                if (event.window.windowID != window_id) continue;
                sdl_escape.consume(event);
                if (event.window.event == SDL_WINDOWEVENT_CLOSE) return close();
                if (event.window.event == SDL_WINDOWEVENT_EXPOSED || event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                    present(false);
                continue;
            }
            const bool text = event.type == SDL_TEXTINPUT;
            if (!text && event.type != SDL_KEYDOWN && event.type != SDL_KEYUP) continue;
            if ((text ? event.text.windowID : event.key.windowID) != window_id) continue;
            if (event.type != SDL_KEYUP) {
                if (const int released = escape_key(sdl_escape.release())) {
                    pending_event = true;
                    return released;
                }
            }
            if (sdl_escape.consume(event)) continue;
            if (text) {
                pending_text = event.text.text;
                if (const int code = typed_key()) return code;
            } else if (const int code = control_key(event.key.keysym.sym)) return code;
        }
        if (const int released = escape_key(sdl_escape.release())) return released;
        return escape_timeout();
    }
#else
    void open_platform() {
        const Fd fb("/dev/fb0", O_RDWR);
        if (fb.get() < 0) throw std::system_error(errno, std::generic_category(), "Open /dev/fb0");
        fb_fix_screeninfo fixed{};
        fb_var_screeninfo var{};
        if (ioctl(fb.get(), FBIOGET_FSCREENINFO, &fixed) < 0 || ioctl(fb.get(), FBIOGET_VSCREENINFO, &var) < 0)
            throw std::system_error(errno, std::generic_category(), "Read /dev/fb0 geometry");
        const auto channel = [](const fb_bitfield& field, unsigned offset, unsigned length) {
            return field.offset == offset && field.length == length && !field.msb_right;
        };
        if (var.xres != width || var.yres != height || var.bits_per_pixel != 16 || var.nonstd || var.grayscale ||
            fixed.type != FB_TYPE_PACKED_PIXELS || fixed.visual != FB_VISUAL_TRUECOLOR || var.transp.length ||
            !channel(var.red, 11, 5) || !channel(var.green, 5, 6) || !channel(var.blue, 0, 5))
            throw std::runtime_error("/dev/fb0 must be in 320x170 RGB565 mode");
        const size_t x_offset = size_t(var.xoffset) * sizeof(uint16_t);
        fb_stride = fixed.line_length;
        fb_offset = size_t(var.yoffset) * fb_stride + x_offset;
        mapping_size = fixed.smem_len;
        if (x_offset + pitch > fb_stride || fb_offset + (height - 1) * fb_stride + pitch > mapping_size)
            throw std::runtime_error("Invalid stride or visible region for /dev/fb0");
        void* address = mmap(nullptr, mapping_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb.get(), 0);
        if (address == MAP_FAILED) throw std::system_error(errno, std::generic_category(), "Map /dev/fb0");
        mapping = static_cast<uint8_t*>(address);
        ioctl(fb.get(), FBIOBLANK, FB_BLANK_UNBLANK); // Some drivers do not implement blanking.

        // Do not consume keystrokes from keyboards belonging to a desktop
        // session on the external display. The launcher owns the built-in
        // keyboard outside this app; an explicitly selected device is grabbed
        // until its file descriptor closes.
        const char* selected = std::getenv("ZERODX_KEYBOARD");
        keyboard.fd.reset(open(selected ? selected : "/dev/input/cardputer-zero-internal",
                               O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (keyboard.fd.get() < 0) throw std::system_error(errno, std::generic_category(), "Open keyboard");
        KeyBits keys{};
        if (ioctl(keyboard.fd.get(), EVIOCGBIT(EV_KEY, sizeof(keys)), keys.data()) < 0 ||
            !has_key(keys, KEY_ESC) || !has_key(keys, KEY_ENTER))
            throw std::runtime_error("Expected an evdev keyboard with Esc and Enter");
        if (selected && ioctl(keyboard.fd.get(), EVIOCGRAB, 1) < 0)
            throw std::system_error(errno, std::generic_category(), "Claim selected keyboard");
        const int clock_id = CLOCK_MONOTONIC;
        if (ioctl(keyboard.fd.get(), EVIOCSCLOCKID, &clock_id) < 0)
            throw std::system_error(errno, std::generic_category(), "Set keyboard event clock");
        keyboard.read_modifiers();
    }

    void copy_dirty_area(const lv_area_t& area) {
        const size_t x = size_t(area.x1) * sizeof(uint16_t);
        const size_t bytes = size_t(area.x2 - area.x1 + 1) * sizeof(uint16_t);
        const auto* source = reinterpret_cast<const uint8_t*>(pixels.data()) + size_t(area.y1) * pitch + x;
        auto* target = mapping + fb_offset + size_t(area.y1) * fb_stride + x;
        if (bytes == pitch && fb_stride == pitch) {
            std::memcpy(target, source, size_t(area.y2 - area.y1 + 1) * pitch);
        } else {
            for (int y = area.y1; y <= area.y2; ++y)
                std::memcpy(target + size_t(y - area.y1) * fb_stride, source + size_t(y - area.y1) * pitch, bytes);
        }
    }

    int key() {
        for (;;) {
            input_event input{};
            const auto count = read(keyboard.fd.get(), &input, sizeof(input));
            if (count < 0 && errno == EINTR) continue;
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return escape_timeout();
            if (count != sizeof(input)) return close();
            if (input.type == EV_SYN && input.code == SYN_DROPPED) {
                escape.cancel();
                keyboard.desynced = true;
            }
            if (keyboard.desynced) {
                if (input.type == EV_SYN && input.code == SYN_REPORT) {
                    keyboard.read_modifiers();
                    keyboard.desynced = false;
                }
                continue;
            }
            if (input.type != EV_KEY) continue;
            if (input.code == KEY_ESC) {
                if (input.value == 1) escape.press(escape_event_time(input));
                else if (input.value == 0) {
                    if (const int code = escape_key(escape.release(escape_event_time(input)))) return code;
                }
                continue;
            }
            if (input.code == KEY_LEFTSHIFT) keyboard.left_shift = input.value != 0;
            if (input.code == KEY_RIGHTSHIFT) keyboard.right_shift = input.value != 0;
            if (input.value && !escape.held()) {
                if (const int code = evdev_key(input.code, keyboard.left_shift || keyboard.right_shift)) return code;
            }
        }
    }
#endif
};

Display::Display() : impl_(std::make_unique<Impl>()) { impl_->initialize(); }
Display::~Display() = default;

int Display::key() { return impl_->key(); }
int Display::escape_progress() const { return impl_->escape_progress(); }

void Display::screenshot(const std::string& png) {
    auto* file = std::fopen(png.c_str(), "wb");
    if (!file) throw std::system_error(errno, std::generic_category(), "Open " + png);
    auto* writer = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    auto* info = writer ? png_create_info_struct(writer) : nullptr;
    bool failed = !info;
    if (info) {
        if (setjmp(png_jmpbuf(writer))) {
            failed = true;
        } else {
            png_init_io(writer, file);
            png_set_IHDR(writer, info, width, height, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                         PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
            png_write_info(writer, info);
            std::array<png_byte, width * 3> row;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const uint16_t color = impl_->pixels[y * width + x];
                    const unsigned r = color >> 11;
                    const unsigned g = (color >> 5) & 63;
                    const unsigned b = color & 31;
                    row[3 * x]     = (r << 3) | (r >> 2);
                    row[3 * x + 1] = (g << 2) | (g >> 4);
                    row[3 * x + 2] = (b << 3) | (b >> 2);
                }
                png_write_row(writer, row.data());
            }
            png_write_end(writer, info);
        }
    }
    if (writer) png_destroy_write_struct(&writer, &info);
    if (std::fclose(file) != 0 || failed) throw std::runtime_error("Cannot write screenshot " + png);
}

} // namespace zdx
