#include "core/ftx/ftx.hpp"
#include "core/js8/js8.hpp"
#include <iostream>
#include <random>

int main() {
    using namespace zdx;
    std::mt19937 rng(20261218);
    for (Mode mode : {Mode::FT8, Mode::FT4, Mode::JS8}) {
        std::vector<int16_t> samples(slot_samples(mode));
        for (bool noisy : {false, true}) {
            if (noisy) {
                for (auto& sample : samples) sample = static_cast<int>(rng() % 2049) - 1024;
            }
            auto messages = mode == Mode::JS8 ? Js8Decoder{}.decode(samples, 1704067200)
                                               : decode_ftx(mode, samples);
            if (!messages.empty()) {
                std::cerr << "False decode on " << (noisy ? "noise" : "silence") << ": "
                          << messages.front().text << '\n';
                return 1;
            }
        }
    }
}
