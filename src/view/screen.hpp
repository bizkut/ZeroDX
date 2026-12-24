#pragma once
#include "src/viewmodel/controller.hpp"
#include <lvgl.h>

namespace zdx {
class Screen {
public:
    explicit Screen(Controller& vm);
    ~Screen();
    void paint();
private:
    Controller& vm;
    const Model& m;
    struct Colors { uint32_t bg, panel, raised, text, dim, accent, good, mark; } p{};
    lv_obj_t* root;
    lv_obj_t* image;
    lv_image_dsc_t descriptor{};
    Pixels pixels{};
    std::array<lv_obj_t*, 48> lines{};
    std::array<lv_obj_t*, 24> panels{};
    size_t line = 0, panel = 0;
    void box(int x, int y, int w, int h, uint32_t color, int radius = 0);
    void text(int x, int y, int w, std::string value, uint32_t color, int size = 12, int h = 0,
              lv_text_align_t align = LV_TEXT_ALIGN_LEFT);
    void footer();
    void heading(std::string title, std::string right);
    void wordmark(int y);
    void keycap(int x, int y, int w, const char* key);
    void home();
    void modes();
    void country();
    void receiver();
    void waterfall(int y,int height,int cursor);
    void listen();
    void controls();
    void message(const Message& msg);
    void list(bool files);
    void map();
    void intelligence();
    void lab();
    void multi();
    void lab_channels(unsigned mask);
    void journal();
    void hunter();
    void lookup();
    void picture(int y, int height);
};
}
