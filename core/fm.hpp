#pragma once
// FM building blocks shared by Radio Lab replay and live listening.
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <numbers>
#include <optional>
#include <string>

namespace zdx::fm {
using Complex = std::complex<double>;
inline constexpr double tau = 2 * std::numbers::pi;

// Butterworth sections in increasing Q order, with a bilinear transform.
// Transposed direct form II also works on complex I/Q with real coefficients.
template<size_t Sections, typename Sample = double>
class Lowpass {
    struct Section {
        double b{}, a1{}, a2{};
        Sample s1{}, s2{};
    };
    std::array<Section, Sections> sections_{};

public:
    Lowpass(int rate, double hz) {
        const double w = tau * hz / rate;
        const double s = std::sin(w), c = std::cos(w), h = std::sin(w / 2);
        for (size_t i = 0; i < Sections; ++i) {
            const double a = s * std::cos(std::numbers::pi * (2 * i + 1) / (4 * Sections));
            sections_[i] = {h * h / (1 + a), -2 * c / (1 + a), (1 - a) / (1 + a)};
        }
    }

    Sample push(Sample x) {
        for (auto& [b, a1, a2, s1, s2] : sections_) {
            const Sample bx = b * x;
            const Sample y = bx + s1;
            s1 = 2.0 * bx - a1 * y + s2;
            s2 = bx - a2 * y;
            x = y;
        }
        return x;
    }

    void reset() {
        for (auto& section : sections_) section.s1 = section.s2 = Sample{};
    }
};

// One RDS group that passed all four block checks.
struct RdsGroup {
    int64_t tick;     // 12 kHz clock at the end of the group
    uint16_t pi;      // programme identification
    unsigned type;    // group type 0-15
    char version;     // 'A' or 'B'
    std::string ps;   // programme service name (8 bytes, escaped) once all 4 segments agree
};

// Decodes RDS (57 kHz, 1187.5 bit/s biphase) from the FM multiplex at
// `rate` samples/s. ITU-R BS.643; NRSC-4-A Annexes A and B.
class Rds {
public:
    using Sink = std::function<void(const RdsGroup&)>;
    Rds(int rate, Sink sink);
    // `sample` counts multiplex samples from `start` (a 12 kHz tick).
    void push(double multiplex, int64_t sample, int64_t start);
    // Text form used by Radio Lab: "PI=ABCD group=0A PS=NAME".
    static std::string text(const RdsGroup&);

private:
    static constexpr int phases = 16;
    static constexpr int baseband_rate = 19000; // 16 * 1187.5 bit/s at nominal carrier
    struct Timing {
        Complex previous{};
        unsigned bits = 0;
        std::array<uint32_t, 4> blocks{}; // newest (D) first
        bool push(Complex symbol);
    };
    void group(int64_t tick, const Timing& timing);

    int rate_;
    Sink sink_;
    Lowpass<4, Complex> baseband_; // reject L-R stereo sideband beyond the RDS band
    const Complex step_;
    Complex lo_{1.0, 0.0}, previous_{};
    int64_t decimation_phase_ = 0;
    unsigned lo_samples_ = 0;
    std::array<Complex, phases> window_{};
    std::array<Timing, phases> timing_{};
    Complex matched_{};
    size_t cursor_ = 0;

    std::optional<int64_t> last_group_;
    uint16_t ps_pi_ = 0;
    unsigned ps_mask_ = 0;
    int64_t ps_first_ = 0;
    std::array<uint16_t, 4> ps_{};
};
} // namespace zdx::fm
