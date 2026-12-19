#include "voice_player.hpp"
#include <chrono>

namespace zdx {
using namespace std::chrono_literals;
VoicePlayer::VoicePlayer(std::stop_token token) : stop(token) { queue.filter(200,3000); }

void VoicePlayer::push(std::span<const int16_t> block, int volume) {
    if (!sound && volume) {
        sound = std::make_unique<Sound>([this](std::span<int16_t> out) {
            {
                std::lock_guard lock(mutex);
                queue.play(out);
            }
            consumed.notify_one();
        });
    }
    std::unique_lock lock(mutex);
    if (!sound) {
        consumed.wait_for(lock,stop,std::chrono::duration<double>(double(block.size())/sample_rate),[]{ return false; });
        return;
    }
    queue.volume=volume;
    while (!block.empty() && !stop.stop_requested()) {
        auto portion=block.first(std::min<size_t>(block.size(),sample_rate/8));
        if (!consumed.wait_for(lock,stop,2s,[&]{return queue.behind()+portion.size()<=sample_rate/4;})) {
            if (!stop.stop_requested()) throw std::runtime_error("Audio output stalled");
            return;
        }
        queue.push(queue.history.end(),portion,false);
        block=block.subspan(portion.size());
    }
}
void VoicePlayer::drain() {
    std::unique_lock lock(mutex);
    if (!consumed.wait_for(lock,stop,2s,[&]{return !queue.behind();}) && !stop.stop_requested())
        throw std::runtime_error("Audio output stalled");
}
}
