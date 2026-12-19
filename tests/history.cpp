#include "core/recording.hpp"
#include "core/slots.hpp"
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace {
using namespace zdx;
void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

void continuity() {
    ListeningBuffer audio(60);
    audio.volume = 100;
    int complete = 0;
    constexpr int length = slot_samples(Mode::FT8);
    constexpr int64_t epoch = 1704067200LL * sample_rate;
    constexpr int total = 5 * length + 437;
    std::vector<int16_t> signal(total);
    for (int i = 0; i < total; ++i) signal[i] = (i % 30001) - 15000;
    std::array<int16_t, 257> heard{};
    Slots slots(Mode::FT8, [&](Slot&& slot) {
        require(slot.start == epoch + complete * length, "UTC drift after rewind");
        require(std::equal(slot.samples.begin(), slot.samples.end(), signal.begin() + complete * length),
                "monitor processing changed a decode slot");
        ++complete;
    }, [&](int64_t tick, auto pcm, bool first) { audio.push(tick, pcm, first); });
    uint32_t seq = 0;
    for (size_t i = 0; i < total; i += 1021) {
        slots.push(seq++, sample_rate, epoch + i, std::span(signal).subspan(i, std::min<size_t>(1021, total-i)));
        if (seq == 1) {
            require(audio.play(heard) == heard.size() && std::equal(heard.begin(), heard.end(), signal.begin()), "live playback");
            audio.paused = true;
            require(audio.play(heard) == 0 && heard.front() == 0, "paused audio");
        }
    }
    require(complete == 5 && audio.overruns && audio.behind() == 60 * sample_rate, "wrap while paused");
    const auto tail = audio.history.snapshot();
    require(audio.first_tick() == epoch + total - int64_t(tail.size()), "sub-millisecond wrap timestamp");
    require(std::equal(tail.begin(), tail.end(), signal.end() - tail.size()), "reordered pre-roll");
    audio.live();
    audio.seek(-5);
    require(audio.play(heard) == heard.size() && std::equal(heard.begin(), heard.end(),
            signal.end() - 5 * sample_rate - sample_rate / 10), "rewind landed at wrong sample");
    audio.mute = true;
    auto lag = audio.behind();
    require(audio.play(heard) == heard.size() && audio.behind() == lag - heard.size() &&
            std::all_of(heard.begin(), heard.end(), [](short v) { return !v; }), "mute should advance");
    slots.push(seq + 1, sample_rate, epoch + 6 * length, std::span(signal).first(103));
    require(audio.history.size() == 103 && audio.first_tick() == epoch + 6 * length, "stale samples after gap");
}

double energy(int hz) {
    ListeningBuffer b(1);
    b.filter(500, 900);
    std::array<int16_t, sample_rate> data;
    for (int i = 0; i < sample_rate; ++i)
        data[i] = static_cast<int16_t>(8000 * std::sin(2 * std::numbers::pi * hz * i / sample_rate));
    b.push(0, data, true);
    b.play(data);
    double sum = 0;
    for (auto v : data) sum += double(v) * v;
    return sum;
}

void iq_wrap() {
    IqHistory h(1);
    std::vector<IQ> a(9000, {.5f, -.5f}), b(5000, {-.25f, .25f});
    h.push(0, 12000, 12, a);
    h.push(1, 12000, 999, b);
    auto shot = h.snapshot();
    require(shot.tick == 2012 && shot.data.size() == 12000 && shot.data[6999] == Cu8{192, 64} &&
            shot.data[7000] == Cu8{96, 160}, "IQ wrap time or I/Q order");
    h.push(3, 12000, 50000, b);
    auto fresh = h.snapshot();
    require(fresh.tick == 50000 && fresh.data.size() == b.size(), "IQ crossed gap");
}
} // namespace

int main() {
    continuity();
    const auto pass = energy(700);
    require(pass > 1e9 && pass > 20 * energy(100) && pass > 20 * energy(3000), "filter rejection");
    iq_wrap();
}
