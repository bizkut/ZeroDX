#include "core/js8/js8.hpp"
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"

#include <sndfile.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace zdx;
namespace fs = std::filesystem;

namespace {
constexpr int slot_seconds = 15;
constexpr int samples_per_slot = slot_samples(Mode::JS8);
constexpr std::string_view conversation =
    ":FOR GOD SO LOVED THE WORLD IN THIS WAY; HE GAVE HIS ONE AND ONLY SON, "
    "SO THAT EVERYONE WHO BELIEVES IN HIM WILL NOT PERISH BUT HAVE ETERNAL LIFE. {5} D3N";

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

Message decode_conversation(const char* path) {
    SF_INFO info{};
    std::unique_ptr<SNDFILE, decltype(&sf_close)> file(sf_open(path, SFM_READ, &info), sf_close);
    if (!file) throw std::runtime_error(std::string(path) + ": " + sf_strerror(nullptr));
    constexpr int slots = 9;
    require(info.samplerate == sample_rate && info.channels == 1 &&
                (info.format & SF_FORMAT_SUBMASK) == SF_FORMAT_PCM_16 &&
                info.frames == slots * samples_per_slot,
            "expected the SigIDWiki fixture normalized to 12000 Hz mono PCM16, padded to 135 s");
    Js8Decoder decoder;
    std::vector<int16_t> pcm(samples_per_slot);
    Messages messages;
    for (int slot = 0; slot < slots; ++slot) {
        require(sf_readf_short(file.get(), pcm.data(), samples_per_slot) == samples_per_slot,
                "short JS8 WAV read");
        messages = decoder.decode(pcm, slot * slot_seconds);
        if (slot < slots - 1) require(messages.empty(), "decoder emitted an incomplete JS8 conversation");
    }
    require(messages.size() == 1 && messages.front().text == conversation &&
                messages.front().hz > 1380 && messages.front().hz < 1410,
            "decoder did not assemble the complete SigIDWiki conversation on its final slot");
    return std::move(messages.front());
}

// The independent WO7I hard-tone fixture supplies a second real decoder result,
// so resetting the selection to the first row cannot pass the navigation checks.
Message decode_heartbeat(const char* path) {
    std::ifstream input(path);
    require(static_cast<bool>(input), "cannot open WO7I tone fixture");
    double hz = 0;
    std::string expected, tones;
    for (std::string line; std::getline(input, line);) {
        if (line.starts_with("hz=")) hz = std::stod(line.substr(3));
        if (line.starts_with("expected=")) expected = line.substr(9);
        if (line.starts_with("tones=")) tones = line.substr(6);
    }
    require(hz > 0 && !expected.empty() && tones.size() == 79 &&
                tones.find_first_not_of("01234567") == tones.npos,
            "invalid WO7I tone fixture");
    std::vector<int16_t> pcm(samples_per_slot);
    int cursor = sample_rate / 2;
    double phase = 0;
    constexpr double cycle = 2 * std::numbers::pi;
    for (char tone : tones) {
        const double step = cycle * (hz + (tone - '0') * 6.25) / sample_rate;
        for (int n = 0; n < 1920; ++n) {
            pcm[cursor++] = static_cast<int16_t>(std::lround(8000 * std::sin(phase)));
            phase += step;
            if (phase > cycle) phase -= cycle;
        }
    }
    auto messages = Js8Decoder{}.decode(pcm, 1700000100);
    require(messages.size() == 1 && messages.front().text == expected && expected != conversation,
            "decoder did not recover the WO7I heartbeat");
    return std::move(messages.front());
}

lv_obj_t* visible_widget(lv_obj_t* obj, const lv_obj_class_t* type, std::string_view text = {}) {
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(obj, type) && (text.empty() || text == lv_label_get_text(obj))) return obj;
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        if (auto* match = visible_widget(lv_obj_get_child(obj, i), type, text)) return match;
    return nullptr;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 4) {
        std::cerr << "usage: " << argv[0] << " SCREENSHOT_DIR NORMALIZED_JS8.wav WO7I.tones\n";
        return 2;
    }
    auto assembled = decode_conversation(argv[2]);
    auto heartbeat = decode_heartbeat(argv[3]);

    const fs::path root = argv[1];
    const auto state = root / "js8-state";
    fs::create_directories(state);
    Display display;
    Controller vm({.root = state, .mode = Mode::JS8, .offline = true, .no_usb = true});
    auto& m = vm.model;
    constexpr int dial = 14'078'000;
    m.controls.dial = dial;
    // Seed a replay snapshot, without starting the paced Radio worker.
    m.search.begin(m.controls, {{Receiver{.source = Source::Replay, .id = "js8-fixture",
                                          .name = "JS8 fixture", .host = argv[2]}, dial, "Offline replay"}},
                   Search::Time{});
    const auto generation = m.search.generation;
    m.rows.push_back(std::move(heartbeat));
    m.rows.push_back(std::move(assembled));
    Screen screen(vm);
    vm.open(Page::Radio);
    vm.key(' ');

    auto render = [&] {
        vm.tick();
        lv_timer_handler();
        lv_refr_now(nullptr);
        require(m.search.generation == generation && m.search.status == Status::Replay &&
                    m.search.current() && m.search.current()->dial == dial,
                "view navigation changed the replay session");
    };
    auto label_visible = [](std::string_view text) {
        return visible_widget(lv_screen_active(), &lv_label_class, text) != nullptr;
    };
    auto scope_height = [] {
        auto* image = visible_widget(lv_screen_active(), &lv_image_class);
        require(image != nullptr, "scope image is not visible");
        return lv_obj_get_height(image);
    };
    auto selected = [&](Page page, std::string_view failure) {
        require(m.page == page && m.selected == 1 && m.rows.at(m.selected).text == conversation, failure);
    };
    for (bool light : {false, true}) {
        if (m.light != light) vm.key('t');
        auto save = [&](std::string_view view) {
            const auto name = "js8-" + std::string(view) + (light ? "-light.png" : "-dark.png");
            display.screenshot((root / name).string());
        };
        render();
        require(m.page == Page::Decode && m.selected == 0 && label_visible(m.rows.front().text) &&
                    !label_visible(conversation), "wrong initial JS8 message");
        vm.key('x');
        render();
        selected(Page::Decode, "X did not select the assembled conversation");
        require(label_visible(conversation), "assembled text is missing from the decode view");
        const auto collapsed = scope_height();
        save("decode");

        vm.key(' ');
        render();
        selected(Page::Radio, "expanding the scope lost the selected conversation");
        require(scope_height() > collapsed, "Space did not expand the scope");
        save("scope");
        vm.key(' ');
        render();
        selected(Page::Decode, "collapsing the scope lost the selected conversation");
        require(scope_height() == collapsed && label_visible(conversation), "decode view was not restored");

        vm.key('g');
        render();
        require(m.page == Page::Map && label_visible("Reception map"), "G did not open the reception map");
        save("map");
        vm.key(27);
        render();
        selected(Page::Decode, "returning from the map lost the selected conversation");
        require(label_visible(conversation), "returning from the map did not redraw the conversation");

        vm.key(13);
        render();
        selected(Page::Detail, "Enter did not open the selected conversation");
        require(label_visible("Decoded message") && label_visible(conversation), "read view is missing the complete text");
        save("read");
        vm.key(27);
        render();
        selected(Page::Decode, "returning from the read view lost the selected conversation");
        vm.key('f');
    }
    return 0;
} catch (const std::exception& ex) {
    std::cerr << "JS8 simulator: " << ex.what() << '\n';
    return 1;
}
