#pragma once
#include "core/history.hpp"
#include "sound.hpp"
#include <condition_variable>
#include <mutex>
#include <stop_token>

namespace zdx {
// Replay on a worker. A muted player advances on the sample clock without
// opening a device; unmuting starts at the current point, not the beginning.
class VoicePlayer {
public:
    explicit VoicePlayer(std::stop_token stop = {});
    void push(std::span<const int16_t> block, int volume);
    void drain();
private:
    std::stop_token stop;
    std::mutex mutex;
    std::condition_variable_any consumed;
    ListeningBuffer queue{1};
    std::unique_ptr<Sound> sound;
};
}
