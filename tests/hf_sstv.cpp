#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {

using zdx::hf::Image;
using RGB = std::array<int, 3>;
constexpr int rate = 12000;
constexpr int64_t clock_start = 834291;
constexpr RGB palette[] = {{28, 42, 70}, {207, 64, 58}, {49, 178, 87},
                           {54, 97, 209}, {185, 174, 51}, {167, 63, 145},
                           {45, 163, 172}, {216, 218, 207}};

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

// Stagger the reference bars and vary only luma within neighboring row pairs
// so the reference is also representable by vertically subsampled chroma.
RGB reference(int x, int y, int width) {
    auto rgb = palette[(x*8/width + y/12) % std::size(palette)];
    for (auto& v : rgb) v += y % 2 ? 13 : -13;
    return rgb;
}

enum class Wire { Martin, Scottie, Robot36, Robot72, PD };
struct Mode {
    Wire wire;
    int vis, w, h;
    const char* name;
    double scan;
};

constexpr Mode cases[] = {
    {Wire::Martin, 0x2c, 320, 256, "Martin M1", 146.432},
    {Wire::Martin, 0x28, 320, 256, "Martin M2", 73.216},
    {Wire::Scottie, 0x3c, 320, 256, "Scottie S1", 138.240},
    {Wire::Scottie, 0x38, 320, 256, "Scottie S2", 88.064},
    {Wire::Robot36, 0x08, 320, 240, "Robot 36", 88},
    {Wire::Robot72, 0x0c, 320, 240, "Robot 72", 138},
    {Wire::PD, 0x5d, 320, 256, "PD50", 320*0.286},
    {Wire::PD, 0x63, 320, 256, "PD90", 320*0.532},
    {Wire::PD, 0x5f, 640, 496, "PD120", 640*0.190},
    {Wire::PD, 0x62, 512, 400, "PD160", 512*0.382},
    {Wire::PD, 0x60, 640, 496, "PD180", 640*0.286},
    {Wire::PD, 0x61, 640, 496, "PD240", 640*0.382},
    {Wire::PD, 0x5e, 800, 616, "PD290", 800*0.286},
};

class Feed {
public:
    explicit Feed(int noise = 0, double detune = 0, double time_scale = 1)
        : noise_(noise), detune_(detune), time_scale_(time_scale),
          decoder_(zdx::hf::sstv({zdx::hf::Kind::Sstv}, {
              .image = [this](const Image& img) { received(img); },
          })) {}

    enum class Header { Valid, Parity, Start, Stop, Break, Data };
    int64_t header(int vis, Header corrupt = Header::Valid) {
        const auto tick = clock_start + n_;
        tone(1900, 300);
        tone(corrupt == Header::Break ? 1680 : 1200, 10);
        tone(1900, 300);
        tone(corrupt == Header::Start ? 1600 : 1200, 30);
        for (int b = 0; b < 7; ++b)
            tone(corrupt == Header::Data && b == 3 ? 1200 : (vis >> b & 1) ? 1100 : 1300, 30);
        const bool odd = std::popcount(static_cast<unsigned>(vis)) % 2;
        tone((odd != (corrupt == Header::Parity)) ? 1100 : 1300, 30);
        tone(1200, 14);
        tone(corrupt == Header::Stop ? 1650 : 1200, 16);
        return tick;
    }

    enum class Scottie { Standard, Short, Padded };
    void picture(const Mode& m, int rows, int bad_sync = -1, Scottie scottie = Scottie::Standard) {
        if (m.wire == Wire::Scottie && scottie == Scottie::Standard) tone(1200, 9);
        for (int row = 0; row < rows; ++row) {
            const auto sync = row == bad_sync ? 1770 : 1200;
            switch (m.wire) {
            case Wire::Martin:
                tone(sync, 4.862);
                tone(1500, 0.572);
                scan(m, row, 1, m.scan); tone(1500, 0.572);
                scan(m, row, 2, m.scan); tone(1500, 0.572);
                scan(m, row, 0, m.scan); tone(1500, 0.572);
                break;
            case Wire::Scottie: {
                const auto d = m.scan - (scottie == Scottie::Standard ? 0 : 1.5);
                const auto channel = [&](int p) {
                    tone(1500, 1.5);
                    scan(m, row, p, d);
                    if (scottie == Scottie::Padded) tone(1500, 1.5);
                };
                channel(1);
                channel(2);
                tone(sync, 9);
                channel(0);
                break;
            }
            case Wire::Robot36:
            case Wire::Robot72: {
                tone(sync, 9);
                tone(1500, 3);
                scan(m, row, 0, m.scan);
                if (m.wire == Wire::Robot72 || row % 2 == 0) {
                    tone(1500, 4.5);
                    tone(1900, 1.5);
                    scan(m, row, 1, m.scan/2);
                }
                if (m.wire == Wire::Robot72 || row % 2 == 1) {
                    tone(2300, 4.5);
                    tone(1500, 1.5);
                    scan(m, row, 2, m.scan/2);
                }
                break;
            }
            case Wire::PD:
                tone(sync, 20); tone(1500, 2.08);
                scan(m, row, 0, m.scan); scan(m, row, 1, m.scan);
                scan(m, row, 2, m.scan); scan(m, ++row, 0, m.scan);
                break;
            }
        }
    }

    void tone(double hz, double ms, int amplitude = 12000) {
        until_ += ms * rate * 0.001 * time_scale_;
        const auto end = std::llround(until_);
        const double step = 2 * std::numbers::pi * (hz + detune_) / rate;
        while (n_ < end) {
            rng_ = 1664525U*rng_ + 1013904223U;
            const double noise = noise_ * (static_cast<int>(rng_ >> 16) - 32768) / 32768.0;
            block_.push_back(std::lround(900 + noise + amplitude*std::cos(phase_)));
            phase_ += step;
            if (phase_ > 2*std::numbers::pi) phase_ -= 2*std::numbers::pi;
            ++n_;
            if (block_.size() == chunks_[chunk_ % chunks_.size()]) flush();
        }
    }

    void finish() { flush(); decoder_->finish(); }

    Image last;
    std::vector<int16_t> recorded; // every sample fed, for V ID
    std::vector<std::pair<int, bool>> events;
    std::vector<Image> closed;

private:
    void flush() {
        if (block_.empty()) return;
        recorded.insert(recorded.end(), block_.begin(), block_.end());
        decoder_->push(clock_start+n_-block_.size(), block_);
        block_.clear();
        ++chunk_;
    }

    void scan(const Mode& m, int y, int p, double duration) {
        for (int x = 0; x < m.w; ++x) {
            const auto [r, g, b] = reference(x, y, m.w);
            double value;
            if (m.wire == Wire::Martin || m.wire == Wire::Scottie) {
                value = reference(x, y, m.w)[p];
            } else {
                const auto luma = 0.299*r + 0.587*g + 0.114*b;
                switch (p) {
                case 0: value = 16 + luma * 219/255; break;
                case 1: value = 128 + (r-luma) * 224/(255*2*(1-0.299)); break;
                default: value = 128 + (b-luma) * 224/(255*2*(1-0.114)); break;
                }
            }
            tone(1500 + (800./255)*value, duration/m.w);
        }
    }

    void received(const Image& img) {
        require(img.rgb.size() == static_cast<std::size_t>(img.width*img.rows*3), "unrecovered raster data");
        require(!img.complete || img.rows == img.height, "complete raster with missing rows");
        if (!events.empty() && img.start != last.start) closed.push_back(std::move(last));
        last = img;
        events.emplace_back(img.rows, img.complete);
    }

    int noise_;
    double detune_, time_scale_;
    std::unique_ptr<zdx::hf::Decoder> decoder_;
    uint32_t rng_ = 0xe4c21d03U;
    int64_t n_ = 0;
    double until_ = 0, phase_ = 0.28;
    std::vector<int16_t> block_;
    std::size_t chunk_ = 0;
    static constexpr std::array<std::size_t, 12> chunks_{1, 59, 3007, 13, 359, 921, 42, 2048, 997, 3, 331, 11};
};

void check(const Feed& f, const Mode& m, int rows, bool complete, int64_t start,
           double max_mean = 6, int max_interior = 25) {
    const auto& img = f.last;
    const std::string name = m.name;
    require(img.mode == name && img.width == m.w && img.height == m.h,
            name + ": expected " + std::to_string(m.w) + "x" + std::to_string(m.h) +
            ", got " + img.mode + " " + std::to_string(img.width) + "x" + std::to_string(img.height));
    require(img.rows == rows && img.complete == complete,
            name + ": expected " + std::to_string(rows) + " rows, got " + std::to_string(img.rows));
    require(std::abs(img.start-start) < 24, name + ": frame tick");
    int prior = 0;
    for (const auto& [n, done] : f.events) {
        require(n >= prior && n-prior <= 8, name + ": missed progressive update");
        require(!done || n == m.h, name + ": early completion");
        prior = n;
    }
    for (int i = 0; i+1 < static_cast<int>(f.events.size()); ++i)
        require(!f.events[i].second && f.events[i].first == 8*(i+1), name + ": progress order");
    double error = 0;
    int worst_interior = 0;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < m.w; ++x) {
            const auto rgb = reference(x, y, m.w);
            const auto stripe_x = x % (m.w/8);
            for (int c = 0; c < 3; ++c) {
                const int delta = std::abs(img.rgb[(y*m.w+x)*3+c] - rgb[c]);
                error += delta;
                if (stripe_x >= 5 && stripe_x < m.w/8-5)
                    worst_interior = std::max(worst_interior, delta);
            }
        }
    }
    if (rows) {
        const double mean = error/(3*rows*m.w);
        require(mean <= max_mean && worst_interior <= max_interior,
                name + ": color error mean=" + std::to_string(mean) +
                " interior max=" + std::to_string(worst_interior));
    }
}

void all_modes() {
    for (const auto& m : cases) {
        Feed f;
        f.tone(0, 6.73, 0);
        const auto start = f.header(m.vis);
        f.picture(m, m.h);
        f.finish();
        check(f, m, m.h, true, start);
    }
}

void impaired_modes() {
    const auto& scottie = cases[2];
    Feed direct;
    direct.tone(0, 3.7, 0);
    auto start = direct.header(scottie.vis);
    direct.picture(scottie, 18, -1, Feed::Scottie::Short);
    direct.finish();
    check(direct, scottie, 18, false, start);

    // PySSTV's added 1500 Hz tail preserves the nominal Scottie line rate
    // while consuming 1.5 ms of the channel's available pixel time.
    for (const auto& m : {cases[2], cases[3]}) {
        Feed padded;
        const auto tick = padded.header(m.vis);
        padded.picture(m, 24, -1, Feed::Scottie::Padded);
        padded.finish();
        check(padded, m, 24, false, tick, 2);
    }

    const auto& pd = cases[8];
    Feed noisy(650, 36, 1.0005);
    noisy.tone(0, 6.73, 0);
    start = noisy.header(pd.vis);
    noisy.picture(pd, 32);
    noisy.tone(1200, 20); // EOF halfway through the next two-row group.
    noisy.tone(1500, 36);
    noisy.finish();
    check(noisy, pd, 32, false, start, 8, 48);
}

void interrupted() {
    const auto& m = cases[5];
    Feed late;
    late.tone(0, 5.73, 0);
    const auto start = late.header(m.vis);
    late.picture(m, m.h, m.h-1); // A full frame duration, but last line sync is corrupt.
    late.finish();
    check(late, m, m.h-1, false, start);

    const auto& pd = cases[6];
    Feed truncated;
    const auto pd_start = truncated.header(pd.vis);
    truncated.picture(pd, pd.h-2);
    truncated.tone(1200, 20);
    truncated.tone(1500, 2.08+pd.scan*3.5);
    truncated.finish();
    check(truncated, pd, pd.h-2, false, pd_start);

    Feed missing;
    const auto missing_start = missing.header(pd.vis);
    missing.picture(pd, 2, 0); // The stop bit alone must not stand in for the first scan sync.
    missing.finish();
    check(missing, pd, 0, false, missing_start);

    Feed lost_video(650);
    const auto lost_start = lost_video.header(pd.vis);
    lost_video.picture(pd, pd.h-2);
    lost_video.tone(1200, 20);
    lost_video.tone(1500, 2.08);
    lost_video.tone(0, pd.scan*4+1, 0);
    lost_video.finish();
    check(lost_video, pd, pd.h-2, false, lost_start, 9, 55);
}

void framing_and_recovery() {
    const auto& m = cases[4];
    Feed receiver(450);
    receiver.tone(0, 350, 0);
    for (const auto error : {Feed::Header::Parity, Feed::Header::Start, Feed::Header::Stop,
                             Feed::Header::Break, Feed::Header::Data}) {
        receiver.header(m.vis, error);
        receiver.picture(m, 10);
    }
    receiver.header(42); // Valid VIS for an unsupported mode.
    receiver.picture(m, 10);
    receiver.finish();
    require(receiver.events.empty(), "noise or bad VIS reported an image");

    Feed recovery;
    recovery.header(m.vis);
    recovery.picture(m, 13); // Last unpaired Y row is not renderable.
    const auto& next = cases[1];
    const auto start = recovery.header(next.vis);
    recovery.picture(next, 16);
    recovery.finish();
    require(recovery.closed.size() == 1 && recovery.closed.front().mode == m.name &&
            recovery.closed.front().rows == 12 && !recovery.closed.front().complete,
            "lost partial Robot 36 raster during resync");
    require(recovery.last.mode == next.name && recovery.last.rows == 16 &&
            std::abs(recovery.last.start-start) < 24 && !recovery.last.complete,
            "not reacquired after interrupted frame");
}

} // namespace

// V ID names SSTV only once a picture locks; the tail of a picture (no VIS
// header in the window) is not claimed as SSTV.
void identification() {
    const auto& m = cases[2]; // Scottie S1, 110 s
    Feed f(300);
    f.tone(0, 2000, 0);
    f.header(m.vis);
    f.picture(m, 60);
    f.finish();
    const auto id = zdx::hf::identify_data(f.recorded, clock_start, 1700, 14230000);
    require(id.mode == zdx::Mode::SSTV && id.reason.find("Scottie S1") != std::string::npos, "V ID missed SSTV: " + id.reason);
    const std::span tail(f.recorded.begin() + std::ptrdiff_t(f.recorded.size() / 2), f.recorded.end());
    require(zdx::hf::identify_data(tail, clock_start, 1700, 14230000).mode != zdx::Mode::SSTV,
            "V ID claimed SSTV without a header");
}

int main() {
    identification();
    try {
        all_modes();
        impaired_modes();
        interrupted();
        framing_and_recovery();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
