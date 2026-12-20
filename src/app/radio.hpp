#pragma once
#include "core/search.hpp"
#include "core/listen.hpp"
#include "core/scan.hpp"
#include "core/hf/hf.hpp"
#include "src/model/lab.hpp"
#include <variant>
#include <array>
#include <memory>

namespace zdx {
using Pixels = std::array<uint32_t, 320 * 170>;
using Reception = std::variant<Mode,Tuning,ScanPlan>;
// The Radio Lab decoder behind a data mode.
inline hf::Kind lab_kind(Mode mode) {
    using enum hf::Kind;
    switch (mode) {
    case Mode::RTTY: return Rtty;
    case Mode::PSK31: return Psk31;
    case Mode::PSK63: return Psk63;
    case Mode::PSK125: return Psk125;
    case Mode::NAVTEX: return Navtex;
    case Mode::SitorB: return SitorB;
    case Mode::DSC: return Dsc;
    case Mode::NCDXF: return Beacon;
    case Mode::SSTV: return Sstv;
    case Mode::Fax: return Fax;
    case Mode::APRS: return Aprs;
    case Mode::ACARS: return Acars;
    case Mode::HFDL: return Hfdl;
    default: throw std::logic_error("not a data mode");
    }
}
struct RadioEvent {
    enum Kind { Audio, Gap, Signal, Decode, End, Error, Scan, Status, Image, Frame, Window } kind;
    uint64_t generation;
    int64_t tick = 0;
    Messages messages;
    std::string error;
    std::vector<ScanLevel> levels; // Scan: one completed window
    std::string status; // Status: listening text, see ListenDemod
    std::optional<hf::Report> report; // Decode from a data mode: the checked report behind the row
    std::shared_ptr<const LabPreview> preview; // Image: rows received so far
    std::shared_ptr<const hf::Image> frame;    // Frame: a finished (or interrupted) picture
    int64_t low = 0, high = 0; // Window: a restricted SpyServer's allowed IQ center range, Hz
};

struct SignalWindow {
    uint64_t segment;
    int64_t tick;
    std::vector<int16_t> samples;
};
class Radio {
public:
    Radio();
    ~Radio();
    void change(uint64_t generation, const Candidate* pair, Reception mode);
    std::vector<RadioEvent> events();
    void render(Pixels& pixels, int cursor);
    SignalWindow window();
    bool current_segment(uint64_t segment);
    void audio(bool mute, int volume, int low, int high);
    // NFM squelch for the running and later listening sessions.
    void squelch(bool on);
    void cw_pitch(int hz); // CW decoder pitch, followed live by the running session
    void seek(int seconds); // zero returns to the live edge
    std::string save(const std::filesystem::path& directory, const Candidate&, Reception);
    std::string saved();
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
