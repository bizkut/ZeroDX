#include "core/live_multi.hpp"
#include "core/iq.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace zdx;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename F>
void expect_throw(F&& action, const char* message) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(std::string("expected rejection: ") + message);
}

size_t channel_index(Mode mode) {
    switch (mode) {
    case Mode::FT8: return 0;
    case Mode::JS8: return 1;
    case Mode::FT4: return 2;
    case Mode::WSPR: return 3;
    default: break;
    }
    throw std::runtime_error("unexpected channel mode");
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    require(static_cast<bool>(file), "cannot open multi.cu8 fixture");
    const auto size = file.tellg();
    require(size > 0 && size % 2 == 0, "invalid multi.cu8 fixture size");
    file.seekg(0);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    require(file.read(reinterpret_cast<char*>(data.data()), size).good(),
            "short multi.cu8 fixture read");
    return data;
}

void full_four_channels(const std::vector<uint8_t>& data) {
    require(data.size() == 120LL * 48000 * 2, "expected 120 s of 48 kS/s CU8");
    struct Result {
        Mode mode;
        int64_t tick;
        Messages messages;
    };
    std::array<size_t, 4> decoded_slots{};
    std::vector<Result> results;
    bool in_callback = false;
    std::vector<int64_t> stream_ticks;
    int stream_rate = 0;
    auto enter = [&] {
        require(!in_callback, "callbacks were not serialized");
        in_callback = true;
    };
    LiveHooks hooks;
    hooks.stream = [&](int64_t tick, int rate) {
        enter();
        require(rate == split_rate, "stream callback reported wrong rate");
        if (!stream_ticks.empty())
            require(tick >= stream_ticks.back(), "stream tick moved backwards");
        stream_ticks.push_back(tick);
        stream_rate = rate;
        in_callback = false;
    };
    hooks.decoded = [&](const Channel& channel, int64_t tick, const Messages& messages) {
        enter();
        ++decoded_slots[channel_index(channel.mode)];
        results.push_back({channel.mode, tick, messages});
        in_callback = false;
    };
    int64_t sim_ms = 0;
    int64_t emitted = 0;
    auto receive = [&](IqSink sink) {
        RtlBytes converter([&](uint32_t seq, double rate, std::span<const IQ> iq) {
            // A 10 ms first block anchors the stream clock to UTC tick zero.
            sim_ms = 10 + (emitted + static_cast<int64_t>(iq.size()) - 480) * 1000 / 48000;
            emitted += static_cast<int64_t>(iq.size());
            return sink(seq, rate, iq);
        });
        size_t offset = 0;
        auto feed = [&](size_t bytes) {
            require(offset + bytes <= data.size(), "test feed overran fixture");
            require(converter.push(std::span(data).subspan(offset, bytes), 48000),
                    "stream receiver rejected input");
            offset += bytes;
        };
        feed(960); // first packet: 480 samples = 10 ms -> first_tick 0
        // Complete-slot positions in IQ samples for the zero tick anchor. A
        // block of margin covers the demodulator FIR/SRC delay.
        constexpr std::array<int64_t, 4> periods{720000, 720000, 360000, 5760000};
        constexpr int64_t ready_margin = 16384;
        auto expected = [&](size_t i) -> size_t {
            const int64_t first = periods[i] + ready_margin;
            if (emitted < first) return 0;
            return 1 + static_cast<size_t>((emitted - first) / periods[i]);
        };
        auto caught_up = [&] {
            for (size_t i = 0; i < periods.size(); ++i)
                if (decoded_slots[i] < expected(i)) return false;
            return true;
        };
        while (offset < data.size()) {
            const size_t chunk = std::min<size_t>(16384, data.size() - offset);
            feed(chunk);
            // Backpressure: never let the next slot of a channel arrive while
            // its previous asynchronous decode is still outstanding. One-sample
            // packets advance little stream time while pumping completed futures.
            while (!caught_up()) {
                require(offset + 2 <= data.size(), "backpressure exhausted fixture");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                feed(2);
            }
        }
    };
    decode_stream(0xFu, hooks, {}, receive, [&] { return sim_ms; });

    require(stream_rate == split_rate && !stream_ticks.empty(), "no stream callback");
    // 120 s at no more than 4 reports/s plus the initial report.
    require(stream_ticks.size() <= 4 * 120 + 1, "stream callback exceeded 4/s");
    require(decoded_slots[0] == 8 && decoded_slots[1] == 8 &&
            decoded_slots[2] == 16 && decoded_slots[3] == 1,
            "unexpected complete slot counts");

    const std::array<const char*, 4> known{
        "GJ0KYZ RK9AX MO05", "WO7I: ND7M HEARTBEAT SNR +11",
        "CQ K1ABC FN42", "WD4LHT EL89 30"
    };
    const std::array<std::pair<float, float>, 4> bands{{
        {1200, 1300}, {600, 700}, {1200, 1300}, {1470, 1510}
    }};
    for (size_t i = 0; i < known.size(); ++i) {
        bool found = false;
        for (const auto& result : results) {
            if (channel_index(result.mode) != i || result.tick != 0) continue;
            for (const auto& message : result.messages) {
                if (message.text.find(known[i]) != std::string::npos &&
                    message.hz >= bands[i].first && message.hz <= bands[i].second) {
                    found = true;
                }
            }
        }
        require(found, "missing known-answer decode");
    }
}

void short_ft4(const std::vector<uint8_t>& data) {
    constexpr size_t bytes = 360000 * 2; // 7.5 s at 48 kS/s
    require(data.size() >= bytes, "fixture shorter than one FT4 slot");
    int64_t sim_ms = 0, emitted = 0;
    bool decoded = false;
    auto receive = [&](IqSink sink) {
        RtlBytes converter([&](uint32_t seq, double rate, std::span<const IQ> iq) {
            sim_ms = 10 + emitted * 1000 / 48000;
            emitted += static_cast<int64_t>(iq.size());
            return sink(seq, rate, iq);
        });
        size_t offset = 0;
        while (offset < bytes) {
            const size_t chunk = std::min<size_t>(960, bytes - offset); // 480 samples: 10 ms
            require(converter.push(std::span(data).subspan(offset, chunk), 48000),
                    "short FT4 feed rejected");
            offset += chunk;
        }
    };
    LiveHooks hooks;
    hooks.decoded = [&](const Channel& channel, int64_t tick, const Messages& messages) {
        require(channel.mode == Mode::FT4 && tick == 0, "short FT4 slot");
        for (const auto& message : messages)
            if (message.text.find("CQ K1ABC FN42") != std::string::npos) decoded = true;
    };
    decode_stream(1u << 2, hooks, {}, receive, [&] { return sim_ms; });
    require(decoded, "short FT4 did not decode at EOF flush");
}

void rejections() {
    expect_throw([&] {
        decode_stream(0, {}, {}, [](IqSink) {}, [] { return int64_t(10); });
    }, "empty mask");
    expect_throw([&] {
        decode_stream(0x10, {}, {}, [](IqSink) {}, [] { return int64_t(10); });
    }, "mask outside channels");
    bool touched = false;
    expect_throw([&] {
        decode_stream(1u << 2, {}, {}, [&](IqSink sink) {
            touched = true;
            std::vector<IQ> block(480);
            require(sink(0, 48000, block), "first packet");
            sink(2, 48000, block);
        }, [] { return int64_t(10); });
    }, "sequence gap");
    require(touched, "gap test never reached receiver");
    expect_throw([&] {
        decode_stream(1u << 2, {}, {}, [](IqSink sink) {
            std::vector<IQ> block(480);
            sink(0, 48000.5, block);
        }, [] { return int64_t(10); });
    }, "fractional IQ rate");
    expect_throw([&] {
        decode_stream(1u << 2, {}, {}, [](IqSink sink) {
            std::vector<IQ> block(480);
            sink(0, 24000, block);
        }, [] { return int64_t(10); });
    }, "IQ rate below 48 kS/s");
    int64_t now = 10;
    expect_throw([&] {
        decode_stream(1u << 2, {}, {}, [&](IqSink sink) {
            std::vector<IQ> block(480);
            require(sink(0, 48000, block), "first packet");
            now = 6010;
            sink(1, 48000, block);
        }, [&] { return now; });
    }, "too slow for Multi");
    // Measured live: a server claiming 48 kS/s that sends 21.6 kS/s. Arrival
    // at 45% of real time stops within seconds with the delivered rate.
    {
        int64_t clock = 0;
        std::string why;
        try {
            decode_stream(1u, {}, {}, [&](IqSink sink) {
                std::vector<IQ> block(4800); // 100 ms of samples every 222 ms
                for (uint32_t seq = 0; seq < 100; ++seq) {
                    clock += 222;
                    if (!sink(seq, 48000, block)) return;
                }
            }, [&] { return clock; });
        } catch (const SlowSource& e) { why = e.what(); }
        const int sends = why.starts_with("Receiver sends ") ? std::atoi(why.c_str() + 15) : 0;
        require(sends >= 20 && sends <= 24 && why.find("of 48 kS/s: too slow for Multi") != std::string::npos,
                "slow source not reported with its rate");
        require(clock < 5000, "slow source not stopped within seconds");
    }
    expect_throw([&] {
        decode_stream(1u << 2, {}, {}, [&](IqSink sink) {
            std::vector<IQ> block(480);
            require(sink(0, 48000, block), "first packet");
            sink(1, 96000, block);
        }, [] { return int64_t(10); });
    }, "rate change");
}

void cancellation(const std::vector<uint8_t>& data) {
    {
        std::stop_source source;
        source.request_stop();
        bool received = false;
        expect_throw([&] {
            decode_stream(1u << 2, {}, source.get_token(), [&](IqSink) { received = true; },
                          [] { return int64_t(10); });
        }, "pre-cancelled stream");
        require(!received, "pre-cancelled stream called receiver");
    }
    {
        std::stop_source source;
        expect_throw([&] {
            decode_stream(1u << 2, {}, source.get_token(), [&](IqSink sink) {
                std::vector<IQ> block(480);
                require(sink(0, 48000, block), "first packet");
                source.request_stop();
                require(!sink(1, 48000, block), "sink accepted a packet after cancellation");
            }, [] { return int64_t(10); });
        }, "receiver cancellation");
    }
    {
        std::stop_source source;
        constexpr size_t bytes = 360000 * 2;
        int64_t sim_ms = 0, emitted = 0;
        bool decoded = false;
        auto receive = [&](IqSink sink) {
            RtlBytes converter([&](uint32_t seq, double rate, std::span<const IQ> iq) {
                sim_ms = 10 + emitted * 1000 / 48000;
                emitted += static_cast<int64_t>(iq.size());
                return sink(seq, rate, iq);
            });
            size_t offset = 0;
            while (offset < bytes) {
                const size_t chunk = std::min<size_t>(960, bytes - offset);
                require(converter.push(std::span(data).subspan(offset, chunk), 48000),
                        "cancel feed rejected");
                offset += chunk;
            }
        };
        LiveHooks hooks;
        hooks.decoded = [&](const Channel&, int64_t, const Messages&) {
            decoded = true;
            source.request_stop();
        };
        expect_throw([&] {
            decode_stream(1u << 2, hooks, source.get_token(), receive, [&] { return sim_ms; });
        }, "decoded callback cancellation");
        require(decoded, "cancellation callback never ran");
    }
}

} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) {
        std::cerr << "usage: " << argv[0] << " multi.cu8\n";
        return 2;
    }
    const auto data = read_file(argv[1]);
    full_four_channels(data);
    short_ft4(data);
    rejections();
    cancellation(data);
    std::cout << "Live multi split, known decodes, gaps, deadlines, cancellation passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "live_multi test: " << error.what() << '\n';
    return 1;
}
