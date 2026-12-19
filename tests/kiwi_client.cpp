#include "core/ftx/ftx.hpp"
#include "core/kiwi/kiwi.hpp"
#include "core/slots.hpp"
#include "core/spy.hpp"

#include <iostream>
#include <stdexcept>

// Substitute the fixture's sample clock, not the wall clock of the machine
// running CTest. The WebSocket client, PCM unpacker and decoder are production.
int main(int argc, char** argv) {
    using namespace zdx;
    if (argc != 2 && argc != 3) return 2;
    try {
        if (argc == 3) {
            int port = std::stoi(argv[2]);
            bool done = false;
            Slots slots(Mode::FT4, [&](Slot&& slot) {
                for (const auto& msg : decode_ftx(Mode::FT4, slot.samples))
                    std::cout << msg.text << ' ' << 14080000 + int(msg.hz) << '\n';
                done = true;
            });
            UsbDemod demod([&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
                slots.push(seq, sample_rate, tick, pcm);
                return !done;
            });
            auto sink = [&](uint32_t seq, double rate, std::span<const IQ> iq) {
                if (rate != 12000) throw std::runtime_error("wrong IQ rate");
                return demod.push(seq, rate, 0, iq);
            };
            if (std::string_view(argv[1]) == "spy")
                receive_spy("127.0.0.1", port, 14080000, sink);
            else
                receive_kiwi_iq({"127.0.0.1", port, 14080000, ""}, sink);
            return done ? 0 : 1;
        }
        bool complete = false;
        Slots slots(Mode::FT8, [&](Slot&& slot) {
            if (slot.start != 15 * sample_rate) throw std::runtime_error("incorrect slot boundary");
            for (const auto& message : decode_ftx(Mode::FT8, slot.samples))
                std::cout << message.text << '\n';
            complete = true;
        });
        receive_kiwi({"127.0.0.1", std::stoi(argv[1]), 14074000, ""},
            [&](uint32_t seq, double rate, std::span<const int16_t> pcm) {
                if (rate != 12000) throw std::runtime_error("incorrect server sample rate");
                slots.push(seq, rate, seq == 0 ? 0 : 15 * sample_rate, pcm);
                return !complete;
            });
        if (!complete || slots.gaps() != 1) throw std::runtime_error("missing sequence gap");
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
