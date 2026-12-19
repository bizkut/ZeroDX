#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {

constexpr double ms(double duration) { return duration * (sample_rate / 1000.0); }
constexpr double radians_per_hz = 2 * std::numbers::pi / sample_rate;

enum class Family { Martin, Scottie, Robot36, Robot72, PD };
struct Mode {
    int vis;
    const char* name;
    Family family;
    int width, height;
    double scan; // RGB, PD component or Robot luminance, in ms
};

// JL Barber N7CXI, Proposal for SSTV Mode Specifications (Dayton, 2000).
// Heights include any transmitted calibration/header lines.
constexpr Mode modes[] = {
    {44, "Martin M1", Family::Martin, 320, 256, 146.432},
    {40, "Martin M2", Family::Martin, 320, 256, 73.216},
    {60, "Scottie S1", Family::Scottie, 320, 256, 138.240},
    {56, "Scottie S2", Family::Scottie, 320, 256, 88.064},
    {8, "Robot 36", Family::Robot36, 320, 240, 88.0},
    {12, "Robot 72", Family::Robot72, 320, 240, 138.0},
    {93, "PD50", Family::PD, 320, 256, 91.520},
    {99, "PD90", Family::PD, 320, 256, 170.240},
    {95, "PD120", Family::PD, 640, 496, 121.600},
    {98, "PD160", Family::PD, 512, 400, 195.584},
    {96, "PD180", Family::PD, 640, 496, 183.040},
    {97, "PD240", Family::PD, 640, 496, 244.480},
    {94, "PD290", Family::PD, 800, 616, 228.800},
};

struct Scan { double start, length; }; // relative to the end of horizontal sync
struct Layout {
    double sync, to_sync_end, period;
    std::array<Scan, 4> scans; // RGB in wire order, or Y/Cr/Cb[/Y2]
    int count;
};

Layout layout(const Mode& mode, double scan_ms) {
    const double c = ms(scan_ms);
    switch (mode.family) {
    case Family::Martin: {
        const double s = ms(4.862), p = ms(0.572);
        return {s, s, s + 4*p + 3*c, {{{p, c}, {2*p+c, c}, {3*p+2*c, c}}}, 3};
    }
    case Family::Scottie: {
        const double s = ms(9), p = ms(1.5), before = s + 2*(p+c);
        return {s, before, before+p+c, {{{p-before, c}, {2*p+c-before, c}, {p, c}}}, 3};
    }
    case Family::Robot36:
    case Family::Robot72: {
        const double s = ms(9), p = ms(3), separator = ms(6);
        const double cr = p+c+separator, cb = cr+c/2+separator;
        const bool both = mode.family == Family::Robot72;
        return {s, s, s + (both ? cb : cr) + c/2,
                {{{p, c}, {cr, c/2}, {cb, c/2}}}, both ? 3 : 2};
    }
    case Family::PD:
        break;
    }
    const double s = ms(20), p = ms(2.080);
    return {s, s, s+p+4*c, {{{p, c}, {p+c, c}, {p+2*c, c}, {p+3*c, c}}}, 4};
}

uint8_t byte(double x) { return static_cast<uint8_t>(std::clamp(x + 0.5, 0.0, 255.0)); }

// A real sinusoid obeys x[n-1] + x[n+1] = 2 cos(w) x[n]. Fit the
// coefficient to a short window; unlike zero crossings this works with
// fractional pixel periods and does not depend on the phase at pixel center.
struct Fit {
    double coefficient, residual, energy;
    double hz() const { return std::acos(std::clamp(coefficient * 0.5, -1.0, 1.0)) / radians_per_hz; }
};

class Receiver final : public Decoder {
public:
    explicit Receiver(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!used_) origin_ = tick;
        for (auto x : pcm) {
            // Remove any receiver DC offset without touching the audio band.
            dc_ += (x - dc_) / 128;
            audio_[used_++ & mask] = x - dc_;
            if (used_ == next_header_) {
                next_header_ += ms(1);
                header();
            }
            if (mode_ && used_ >= next_image_) advance();
        }
    }

    void finish() override {
        // The recovered sync edge is quantized to the PCM grid. At EOF
        // allow one sample of rounding in the predicted end of a scan.
        if (mode_ && stage_ == Stage::Video && used_ + 1 >= next_image_) advance();
        if (mode_) publish(false);
    }

private:
    // The longest PD group is under one second at 12 kHz. Keep one group
    // plus timing margin; VIS data is checked before it can leave this ring.
    static constexpr int mask = 16384 - 1;
    std::array<float, mask + 1> audio_;
    int64_t origin_ = 0, used_ = 0;
    float dc_ = 0;
    Sink sink_;

    int64_t next_header_ = 48;
    int64_t leader_start_ = -1, first_end_ = -1, last_break_ = -1;
    bool second_leader_ = false;
    int64_t vis_candidate_ = -1, vis_start_ = -1;
    double leader_hz_ = 1900, vis_shift_ = 0;

    enum class Stage { ScottieStart, Sync, Video };
    Stage stage_ = Stage::Sync;
    const Mode* mode_ = nullptr;
    Layout line_{};
    Image image_;
    double expected_sync_ = 0, anchor_ = 0, scale_ = 1, shift_ = 0;
    int64_t next_image_ = 0;
    bool first_sync_ = true;
    bool scottie_tail_pending_ = false;
    int scottie_tail_edges_ = 0;
    int groups_ = 0;
    std::array<std::vector<float>, 4> planes_;

    double sample(int64_t i) const { return audio_[i & mask]; }

    Fit fit(int64_t begin, int64_t end) const {
        double power = 0, cross = 0, sides = 0;
        double l = sample(begin - 1), c = sample(begin);
        for (auto i = begin; i < end; ++i) {
            const double r = sample(i + 1), s = l+r;
            power += c*c;
            cross += c*s;
            sides += s*s;
            l = c;
            c = r;
        }
        if (!power) return {0, 4, 0};
        const double a = cross / power;
        return {a, std::max(0.0, sides / power - a*a), power / (end - begin)};
    }

    static bool matches(const Fit& f, double hz, double tolerance) {
        return f.energy >= 36 && f.residual <= 0.24 && std::abs(f.hz()-hz) <= tolerance;
    }

    bool tone(double begin, double end, double hz, double tolerance) const {
        return matches(fit(std::lround(begin), std::lround(end)), hz, tolerance);
    }

    // Find the split minimizing the two sinusoidal prediction errors. A short
    // window around the expected edge excludes other tones in the scanline.
    int64_t edge(int64_t lo, int64_t hi, double before, double after) const {
        const double a = 2 * std::cos(before * radians_per_hz);
        const double b = 2 * std::cos(after * radians_per_hz);
        int64_t best = lo;
        double cost = 0, minimum = 0;
        for (auto i = lo; i < hi; ++i) {
            const double c = sample(i), s = sample(i-1) + sample(i+1);
            const double e1 = s - a*c, e2 = s - b*c;
            cost += e1*e1 - e2*e2;
            if (cost < minimum) {
                best = i+1;
                minimum = cost;
            }
        }
        return best;
    }

    void header() {
        // Windows centered on a 1 ms grid. Look for the two 1900 Hz runs
        // and require a real 1200 Hz break before testing the VIS symbols.
        const auto t = used_ - 24;
        const auto f = fit(t-22, t+22);
        if (matches(f, 1900, 85)) {
            if (leader_start_ < 0) {
                leader_start_ = t;
                second_leader_ = first_end_ >= 0 && t-first_end_ >= ms(5) &&
                    t-first_end_ <= ms(17) && last_break_ >= first_end_ && last_break_ < t;
                leader_hz_ = f.hz();
            } else {
                leader_hz_ += (f.hz()-leader_hz_) / 32;
            }
        } else {
            if (leader_start_ >= 0) {
                const auto duration = t-leader_start_;
                if (duration >= ms(265) && duration <= ms(335)) {
                    if (second_leader_) {
                        vis_candidate_ = t;
                        vis_shift_ = leader_hz_ - 1900;
                    }
                    first_end_ = t;
                } else {
                    first_end_ = -1;
                }
                leader_start_ = -1;
            }
            if (matches(f, 1200, 90)) last_break_ = t;
        }
        if (vis_candidate_ >= 0 && used_ > vis_candidate_ + ms(4+7)) {
            const auto lo = vis_candidate_ - static_cast<int64_t>(ms(4));
            const auto hi = vis_candidate_ + static_cast<int64_t>(ms(4));
            const auto start = edge(lo, hi, 1900+vis_shift_, 1200+vis_shift_);
            if (start != lo && start != hi && tone(start+ms(3), start+ms(7), 1200+vis_shift_, 55))
                vis_start_ = start;
            vis_candidate_ = -1;
        }
        // Capture the whole stop bit before handing the following audio to the
        // mode receiver. Two interior checks reject partial start/stop tones.
        if (vis_start_ >= 0 && used_ >= vis_start_ + ms(300)) {
            decode_vis(vis_start_);
            vis_start_ = -1;
        }
    }

    void decode_vis(int64_t start) {
        auto valid_sync_bit = [&](int bit) {
            const double s = start + ms(30*bit);
            return tone(s+ms(3), s+ms(13), 1200+vis_shift_, 53) &&
                   tone(s+ms(17), s+ms(27), 1200+vis_shift_, 53);
        };
        if (!valid_sync_bit(0) || !valid_sync_bit(9)) return;
        unsigned data = 0;
        for (int bit = 0; bit < 8; ++bit) {
            const double s = start + ms(30*(bit+1));
            const auto a = fit(std::lround(s+ms(4)), std::lround(s+ms(14)));
            const auto b = fit(std::lround(s+ms(16)), std::lround(s+ms(26)));
            if (matches(a, 1100+vis_shift_, 45) && matches(b, 1100+vis_shift_, 45))
                data |= 1U << bit;
            else if (!matches(a, 1300+vis_shift_, 45) || !matches(b, 1300+vis_shift_, 45))
                return;
        }
        if (std::popcount(data) % 2 != 0) return;
        for (const auto& mode : modes) {
            if (mode.vis != static_cast<int>(data & 127)) continue;
            if (mode_) publish(false);
            mode_ = &mode;
            line_ = layout(mode, mode.scan);
            image_.mode = mode.name;
            image_.width = mode.width;
            image_.height = mode.height;
            image_.rows = 0;
            image_.complete = false;
            image_.start = origin_ + start - static_cast<int64_t>(ms(610));
            if (image_.start < origin_) image_.start = origin_;
            image_.rgb.clear();
            image_.rgb.reserve(3 * mode.width * mode.height);
            for (auto& p : planes_) p.resize(mode.width);
            first_sync_ = true;
            groups_ = 0;
            scale_ = 1;
            shift_ = vis_shift_;
            expected_sync_ = start + ms(300);
            scottie_tail_pending_ = mode.family == Family::Scottie;
            scottie_tail_edges_ = 0;
            if (mode.family == Family::Scottie) {
                stage_ = Stage::ScottieStart;
                next_image_ = std::lround(expected_sync_ + ms(8));
            } else {
                expected_sync_ += line_.to_sync_end;
                schedule_sync();
            }
            return;
        }
    }

    int sync_radius() const {
        if (first_sync_) return ms(mode_->family == Family::Scottie ? 4.5 : 1.25);
        return std::max(ms(1.25), line_.period * 0.006);
    }

    void schedule_sync() {
        stage_ = Stage::Sync;
        next_image_ = std::lround(expected_sync_) + sync_radius() + 2;
    }

    void advance() {
        if (stage_ == Stage::ScottieStart) {
            // The original format has an extra sync before the first G scan.
            // Some encoders omit it, and some count the porch in scan time.
            if (tone(expected_sync_ + ms(2), expected_sync_ + ms(7), 1200+shift_, 55))
                expected_sync_ += ms(9);
            expected_sync_ += line_.to_sync_end;
            schedule_sync();
            return;
        }
        if (stage_ == Stage::Sync) {
            const auto expected = std::lround(expected_sync_);
            const int radius = sync_radius();
            const auto e = edge(expected-radius, expected+radius, 1200+shift_, 1500+shift_);
            const double len = scale_ * line_.sync;
            const auto near = fit(std::lround(e-len*0.52), std::lround(e-len*0.09));
            if (e == expected-radius || e == expected+radius ||
                !matches(near, 1200+shift_, 65) ||
                !tone(e-len*0.90, e-len*0.46, 1200+shift_, 65)) {
                publish(false);
                return;
            }
            if (first_sync_ && mode_->family == Family::Scottie && e < expected - ms(1.5)) {
                line_ = layout(*mode_, mode_->scan-1.5);
                expected_sync_ -= ms(3);
                scottie_tail_pending_ = false;
            }
            const double error = e - expected_sync_;
            if (!first_sync_) scale_ = std::clamp(scale_ + error / (8*line_.period), 0.99, 1.01);
            anchor_ = expected_sync_ + error * 0.65;
            shift_ += (near.hz()-1200-shift_) * 0.18;
            first_sync_ = false;
            stage_ = Stage::Video;
            next_image_ = std::lround(anchor_ + (line_.period-line_.to_sync_end)*scale_);
            return;
        }
        if (!decode_group()) {
            publish(false);
        } else if (image_.rows == image_.height) {
            publish(true);
        } else {
            if (image_.rows && image_.rows % 8 == 0 &&
                !(mode_->family == Family::Robot36 && groups_ % 2) && sink_.image)
                sink_.image(image_);
            expected_sync_ = anchor_ + line_.period * scale_;
            schedule_sync();
        }
    }

    bool component(const Scan& scan, std::vector<float>& plane) const {
        const double start = anchor_ + scale_*scan.start;
        const double stop = start + scale_*scan.length;
        const double step = (stop-start) / mode_->width;
        const int64_t left = std::lround(start), right = std::min<int64_t>(std::lround(stop), used_);
        int bad = 0;
        for (int x = 0; x < mode_->width; ++x) {
            const int64_t center = std::lround(start + (x+0.5)*step);
            const auto a = std::max(left+1, center-3);
            const auto b = std::min(right-1, center+4);
            const auto f = fit(a, b);
            const double hz = f.hz() - shift_;
            plane[x] = std::clamp((hz - 1500) * (255.0 / 800), 0.0, 255.0);
            // A little bad video is normal on air, but not a sustained loss
            // of carrier (especially after the last sync before EOF).
            if (f.energy >= 36 && f.residual <= 0.75 && hz > 1325 && hz < 2500)
                bad = 0;
            else if (++bad * step >= ms(8))
                return false;
        }
        return true;
    }

    bool robot_separator(double chroma_start, double hz) const {
        return tone(anchor_+(chroma_start-ms(5.5))*scale_,
                    anchor_+(chroma_start-ms(2))*scale_, hz+shift_, 85);
    }

    void detect_scottie_tail() {
        // A short scan followed by a 1.5 ms black tail has the same sync and
        // channel-start times as a full-length scan. Infer the pixel clock
        // from observed trailing porches, not from the presence of intro sync.
        const double black = 1500 + shift_;
        int edges = 0;
        for (int p = 0; p < line_.count; ++p) {
            const auto& scan = line_.scans[p];
            const double split = anchor_ + (scan.start+scan.length-ms(1.5))*scale_;
            const auto tail = fit(std::lround(split+ms(0.32)), std::lround(split+ms(1.18)));
            const auto tail_hz = tail.hz();
            if (tail.energy >= 36 && tail.residual <= 0.24 &&
                tail_hz > black+85 && tail_hz < 2370+shift_) {
                scottie_tail_pending_ = false;
                return;
            }
            if (!matches(tail, black, 48)) continue;
            const auto video = fit(std::lround(split-ms(1.32)), std::lround(split-ms(0.36)));
            const auto video_hz = video.hz();
            if (video.energy < 36 || video.residual > 0.24 ||
                video_hz <= black+110 || video_hz >= 2370+shift_) continue;
            const auto lo = std::lround(split-ms(0.38)), hi = std::lround(split+ms(0.38));
            const auto found = edge(lo, hi, video_hz, black);
            if (found > lo && found < hi) ++edges;
        }
        scottie_tail_edges_ += edges;
        if (scottie_tail_edges_ < 2) return;
        for (int p = 0; p < line_.count; ++p) line_.scans[p].length -= ms(1.5);
        scottie_tail_pending_ = false;
    }

    bool decode_group() {
        const auto family = mode_->family;
        if (scottie_tail_pending_) detect_scottie_tail();
        if (family == Family::Robot36 || family == Family::Robot72) {
            const bool odd = family == Family::Robot36 && groups_ % 2;
            if (!robot_separator(line_.scans[1].start, odd ? 2300 : 1500) ||
                (family == Family::Robot72 && !robot_separator(line_.scans[2].start, 2300)))
                return false;
            if (family == Family::Robot36) {
                if (!component(line_.scans[0], planes_[odd ? 3 : 0]) ||
                    !component(line_.scans[1], planes_[odd ? 2 : 1])) return false;
                ++groups_;
                if (odd) {
                    append_ycc(0);
                    append_ycc(3);
                }
                return true;
            }
        }
        for (int p = 0; p < line_.count; ++p)
            if (!component(line_.scans[p], planes_[p])) return false;
        ++groups_;
        if (family == Family::Martin || family == Family::Scottie) {
            auto out = append_row();
            for (int x = 0; x < mode_->width; ++x) {
                *out++ = byte(planes_[2][x]);
                *out++ = byte(planes_[0][x]);
                *out++ = byte(planes_[1][x]);
            }
        } else {
            append_ycc(0);
            if (family == Family::PD) append_ycc(3);
        }
        return true;
    }

    uint8_t* append_row() {
        const auto size = image_.rgb.size();
        image_.rgb.resize(size + 3*mode_->width);
        ++image_.rows;
        return image_.rgb.data() + size;
    }

    void append_ycc(int yplane) {
        auto out = append_row();
        // BT.601 studio-range Y, Cr, Cb as specified for Robot and PD.
        for (int x = 0; x < mode_->width; ++x) {
            const double y = (planes_[yplane][x]-16) * 1.16438356;
            const double cr = planes_[1][x]-128, cb = planes_[2][x]-128;
            *out++ = byte(y + 1.596027*cr);
            *out++ = byte(y - 0.812968*cr - 0.391762*cb);
            *out++ = byte(y + 2.017232*cb);
        }
    }

    void publish(bool complete) {
        image_.complete = complete;
        if (sink_.image) sink_.image(image_);
        if (sink_.frame && image_.rows) sink_.frame(std::move(image_));
        mode_ = nullptr;
    }
};

} // namespace

std::unique_ptr<Decoder> sstv(Config, Sink sink) {
    return std::make_unique<Receiver>(std::move(sink));
}

} // namespace zdx::hf
