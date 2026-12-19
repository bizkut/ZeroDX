#pragma once

#include "core/recording.hpp"

namespace zdx {
struct MonitorOptions {
    bool window = false, play = false;
    int seconds = 60, iq_seconds = 0, volume = 60;
    int low = 100, high = 3100, cursor = 1500;
    std::filesystem::path png, wav, sigmf, directory;
    bool enabled() const { return window || play || !png.empty() || !wav.empty() || !sigmf.empty(); }
};

// SDL and disk exports stay outside zerodx-core. run() owns the platform
// event loop; only the source worker calls audio() and iq().
class Monitor {
public:
    Monitor(const MonitorOptions& options, RecordingInfo info, bool realtime_source);
    ~Monitor();
    void run(const std::function<void()>& receive);
    void audio(int64_t tick, std::span<const int16_t> pcm, bool first);
    void iq(uint32_t seq, double rate, int64_t tick, std::span<const IQ> samples);
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace zdx
