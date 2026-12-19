#include "controller.hpp"
#include "src/platform/voice_player.hpp"
#include <atomic>
#include <cstdio>
#include <algorithm>
#include <charconv>
#include <mutex>
#include <thread>

namespace zdx {
using namespace std::chrono_literals;
std::shared_ptr<LabPreview> thumbnail(const hf::Image& image) {
    auto out = std::make_shared<LabPreview>();
    out->mode = image.mode;
    out->width = image.width;
    out->height = image.height;
    out->rows = image.rows;
    out->pixels.fill(0xff07080e);
    // A chart still growing row by row (WeatherFax: height == rows) that
    // would be taller than the box at full width scrolls: its latest rows,
    // each pixel the average of its source block so noise does not alias.
    if (image.height == image.rows && !image.complete && image.rows * 320.0 / image.width > 104) {
        const double step = image.width / 320.0;
        const int total = int(image.rows / step);
        for (int y = 0; y < 104; ++y) {
            const int top = int((total - 104 + y) * step), bottom = std::min(image.rows, std::max(top + 1, int((total - 103 + y) * step)));
            auto* dest = out->pixels.data() + y * 320;
            for (int x = 0; x < 320; ++x) {
                const int left = int(x * step), right = std::max(left + 1, int((x + 1) * step));
                unsigned sum[3]{}, n = 0;
                for (int row = top; row < bottom; ++row) {
                    const auto* p = image.rgb.data() + 3 * (size_t(row) * image.width + left);
                    for (int col = left; col < right; ++col, p += 3, ++n) { sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; }
                }
                dest[x] = 0xff000000u | (sum[0] / n << 16) | (sum[1] / n << 8) | sum[2] / n;
            }
        }
        return out;
    }
    const double scale = std::min(320.0/image.width,104.0/image.height);
    const int w = std::max(1,int(image.width*scale));
    const int h = std::max(1,int(image.height*scale));
    const int shown = std::max(1,h*image.rows/image.height);
    for (int y=0; y<shown; ++y) {
        auto offset = size_t(y*image.height/h)*image.width;
        auto* dest = out->pixels.data() + ((104-h)/2+y)*320+(320-w)/2;
        for (int x=0; x<w; ++x) {
            auto* p = image.rgb.data()+3*(offset+x*image.width/w);
            dest[x] = 0xff000000u | (p[0]<<16) | (p[1]<<8) | p[2];
        }
    }
    return out;
}

namespace {
void append_text(std::string& text, std::string_view fragment) {
    for (unsigned char c : fragment) {
        if (c=='\n' || c=='\r') {
            if (!text.empty() && text.back()!='\n') text+='\n';
        } else if (c=='\t') text+=' ';
        else if (c>=32 && c<127) text+=char(c);
    }
    if (text.size()>8192) text.erase(0,text.size()-7168);
}
}

// Only the latest preview crosses threads. No LVGL objects or reception
// statistics belong to a lab job. Dereferencing the source raster is confined
// to the worker until the decoder hands ownership over at the end of a frame.
struct LabJob {
    std::mutex mutex;
    std::optional<LabOutput> latest;
    std::atomic<int> volume;
    std::jthread worker;
    LabJob(hf::Input input,int initial) : volume(initial), worker([this, input=std::move(input)](std::stop_token stop) {
        LabOutput out;
        auto publish = [&] {
            std::lock_guard lock(mutex);
            latest = out;
        };
        try {
            hf::Sink sink;
            sink.text = [&](int64_t, std::string_view text) {
                append_text(out.text,text);
                if (input.config.kind==hf::Kind::Beacon) append_text(out.text,"\n");
            };
            sink.status = [&](std::string_view status) { out.status=status; };
            sink.report = [&](hf::Report report) {
                ++out.reports;
                append_text(out.text,report.protocol+"  "+report.text);
                if (report.position) {
                    auto& fix=*report.position;
                    char coordinates[52];
                    std::snprintf(coordinates,sizeof coordinates,"\n%.5f, %.5f",fix.lat,fix.lon);
                    append_text(out.text,coordinates);
                    if (out.fixes.size()==32) out.fixes.erase(out.fixes.begin());
                    out.fixes.push_back(std::move(fix));
                }
                append_text(out.text,"\n");
                publish();
            };
            std::optional<VoicePlayer> player;
            if (hf::audible(input.config.kind)) {
                player.emplace(stop);
                sink.audio = [&](std::span<const int16_t> pcm) {
                    out.audio_samples+=pcm.size();
                    player->push(pcm,volume.load());
                };
            }
            sink.image = [&](const hf::Image& im) {
                if (!im.rows || stop.stop_requested()) return;
                out.frame.reset();
                out.preview = thumbnail(im);
                publish();
                // Leave time for an LVGL pass between groups in fast replay.
                if (!im.complete) std::this_thread::sleep_for(32ms);
            };
            sink.frame = [&](hf::Image&& frame) {
                out.frame = std::make_shared<hf::Image>(std::move(frame));
                publish();
            };
            hf::replay(input,out.metadata,std::move(sink),stop,[&](int percent) {
                out.progress = percent;
                publish();
            });
            if (player) player->drain();
            if (!out.frame && out.text.empty() && out.status.empty() && !out.audio_samples) {
                const auto kind=input.config.kind;
                if (kind==hf::Kind::Sstv || kind==hf::Kind::Fax) out.status="No synchronized image";
                else if (kind==hf::Kind::Dsc || kind==hf::Kind::Selcal || kind==hf::Kind::Navtex || kind==hf::Kind::SitorB)
                    out.status="No complete message";
                else out.status=kind>=hf::Kind::Am ? "No complete report" : "No readable text";
            }
        } catch (const std::exception& e) {
            out = {};
            out.status = e.what();
        }
        out.finished=true;
        publish();
    }) {}
};

void Controller::lab_tick() {
    if (lab_job) {
        auto& output = model.lab.output;
        {
            std::lock_guard lock(lab_job->mutex);
            if (lab_job->latest) {
                output = std::move(*lab_job->latest);
                lab_job->latest.reset();
                dirty = true;
            }
        }
        if (output.fixes.empty()) model.lab.map=false;
        if (output.finished) lab_job.reset();
    }
    if (lab_save.valid() && lab_save.wait_for(0s)==std::future_status::ready) notify(lab_save.get());
}

void Controller::lab_key(int c) {
    auto& m = model;
    auto& lab = m.lab;
    auto& cfg = lab.input.config;
    if (lab.edit!=Lab::Edit::None) {
        if (c==27) lab.edit = Lab::Edit::None;
        else if (c==8) { if (!m.entry.empty()) m.entry.pop_back(); }
        else if (c>='0' && c<='9' && m.entry.size()<15) m.entry+=char(c);
        else if (c==13) {
            int64_t value = 0;
            if (!m.entry.empty()) std::from_chars(m.entry.data(),m.entry.data()+m.entry.size(),value);
            if (lab.edit==Lab::Edit::Tone) {
                int minimum = cfg.kind==hf::Kind::MarineRtty ? 226 : cfg.kind==hf::Kind::Rtty ? 171 : cfg.kind==hf::Kind::Beacon ? 161 : 100;
                int maximum = cfg.kind==hf::Kind::MarineRtty ? 5774 : cfg.kind==hf::Kind::Beacon ? 5839 : 5900;
                if (value && (value<minimum || value>maximum)) { notify("Tone outside audio range"); return; }
                cfg.tone=int(value);
            } else if (lab.edit==Lab::Edit::Rate) {
                if (value<12000 || value>3072000) { notify("IQ rate: 12000 to 3072000"); return; }
                lab.input.iq_rate=int(value);
            } else if (lab.edit==Lab::Edit::Dial) {
                if (value>2000000000) { notify("RF frequency out of range"); return; }
                if (cfg.kind==hf::Kind::Hfdl && (value<2000000 || value>30000000 || value%1000)) {
                    notify("2-30 MHz, whole kHz only"); return;
                }
                cfg.dial=int(value);
            } else {
                if (value>253402300799999LL) { notify("UTC timestamp out of range"); return; }
                if (m.entry.empty()) lab.input.start_ms.reset();
                else lab.input.start_ms=value;
            }
            lab.edit=Lab::Edit::None;
        }
        return;
    }
    if (lab.choosing_channels) {
        if (c>='a' && c<='d') lab.input.channels^=1u<<(c-'a');
        if (c==27 || c==13) {
            if (!lab.input.channels) { notify("Select at least one channel"); return; }
            lab.choosing_channels=false;
        }
        m.hint.clear();
        return;
    }
    if (lab.map) {
        if (c==27 || c=='g') lab.map=false;
        const int count=int(lab.output.fixes.size());
        if (c=='f' || c==1001) lab.fix=(lab.fix+count-1)%count;
        if (c=='x' || c==1002) lab.fix=(lab.fix+1)%count;
        return;
    }
    if (c==27) {
        if (lab.viewing) {
            lab_job.reset();
            lab.viewing=false;
            lab.output={};
        } else m.page=Page::Files;
        m.hint.clear();
        return;
    }
    if (lab.viewing) {
        if (lab.output.metadata.split && c=='g' && lab.output.reports) lab.show_messages=!lab.show_messages;
        if (c=='g' && !lab.output.fixes.empty()) {
            lab.fix=int(lab.output.fixes.size())-1;
            lab.map=true;
        }
        if (hf::audible(cfg.kind) && (c=='m' || c=='-' || c=='+' || c=='=')) {
            if (c=='m') lab.muted=!lab.muted;
            else if (system_volume.level()) lab.volume=step_volume(c);
            else lab.volume=std::clamp(lab.volume+(c=='-'?-5:5),0,100);
            const int gain=system_volume.level()?100:lab.volume;
            if (lab_job) lab_job->volume.store(lab.muted?0:gain);
            else if (c=='m' && !lab.muted) {
                lab.output={};
                lab_job=std::make_shared<LabJob>(lab.input,gain);
            }
            return;
        }
        if (c=='f' || c==1001) lab.scroll=std::min(lab.scroll+1,int(lab.output.text.size()));
        if (c=='x' || c==1002) lab.scroll=std::max(0,lab.scroll-1);
        if (c=='r' && lab.output.frame) {
            if (lab_save.valid()) { notify("Saving image"); return; }
            const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto name = std::to_string(stamp)+"_"+lab.profile().key+(lab.output.frame->complete?".png":"_partial.png");
            lab_save=std::async(std::launch::async,[dir=options.root/"images",name,frame=lab.output.frame,meta=lab.output.metadata] {
                std::filesystem::create_directories(dir);
                hf::save_png(dir/name,*frame,meta);
                return "Saved " + name;
            });
        }
        return;
    }
    auto edit = [&](Lab::Edit field) { lab.edit=field; m.entry.clear(); m.hint.clear(); };
    if (c=='c' || c=='z' || c==1003 || c==1004) {
        const int n=int(hf::profiles.size());
        const int delta=c=='z'||c==1003 ? -1 : 1;
        int index=int(cfg.kind);
        do { index=(index+delta+n)%n; } while (!lab.supports(hf::profiles[index].feed));
        cfg = {.kind=hf::profiles[index].kind,.dial=cfg.dial};
        m.hint.clear();
    } else if (hf::uses_iq(cfg.kind) && c!=13) {
        if (lab.input.path.extension()==".cu8") {
            if (c=='i') edit(Lab::Edit::Rate);
            if (c=='d') edit(Lab::Edit::Dial);
            if (c=='b' && cfg.kind==hf::Kind::Wfm) cfg.deemphasis=cfg.deemphasis==50?75:50;
            if (cfg.kind==hf::Kind::Multi) {
                if (c=='u') edit(Lab::Edit::Utc);
                if (c=='b') { lab.choosing_channels=true; m.hint.clear(); }
            }
        }
    } else if (c=='f' && lab.profile().tone) edit(Lab::Edit::Tone);
    else if (c=='d') edit(Lab::Edit::Dial);
    else if (c=='u') edit(Lab::Edit::Utc);
    else if (c=='b' && cfg.kind==hf::Kind::Rtty) cfg.short_stop=!cfg.short_stop;
    else if (c=='b' && cfg.kind==hf::Kind::Dmr) cfg.slot=(cfg.slot+1)%3;
    else if (c=='a' && cfg.kind==hf::Kind::Rtty) cfg.us_tty=!cfg.us_tty;
    else if (c=='v' && hf::reversible(cfg.kind)) cfg.reverse=!cfg.reverse;
    else if (c==13) {
        if (lab.input.path.extension()==".cu8" && (!lab.input.iq_rate || !cfg.dial)) {
            notify("Set IQ rate and center frequency"); return;
        }
        if (cfg.kind==hf::Kind::Multi && !lab.input.start_ms) {
            notify("U: set first-sample UTC in milliseconds"); return;
        }
        lab_job=std::make_shared<LabJob>(lab.input,lab.muted?0:system_volume.level()?100:lab.volume);
        lab.output={};
        lab.scroll=0;
        lab.show_messages=false;
        lab.viewing=true;
        m.hint.clear();
    }
}
}
