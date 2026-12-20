#include "core/live_multi.hpp"
#include "core/iq.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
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
    case Mode::JS8Slow: return 4;
    case Mode::JS8Fast: return 5;
    case Mode::JS8Turbo: return 6;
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
    decode_stream(multi_bands[0], 0xFu, hooks, {}, receive, [&] { return sim_ms; });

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
    decode_stream(multi_bands[0], 1u << 2, hooks, {}, receive, [&] { return sim_ms; });
    require(decoded, "short FT4 did not decode at EOF flush");
}

void band_40m(const std::vector<uint8_t>& data) {
    const auto& band = multi_bands[1];
    require(std::string_view(band.name) == "40 m" && band.center == 7060000,
            "expected the 40 m band geometry");
    constexpr int rate = 48000;
    // Shifting the 20 m capture by +26 kHz moves its FT8 and JS8 offsets
    // (-12 and -8 kHz) onto the 40 m dials (+14 and +18 kHz around 7.06 MHz).
    constexpr double shift = 26000;
    const size_t total_bytes = std::min(data.size(), size_t(20) * rate * 2);
    const size_t total_samples = total_bytes / 2;
    struct Row { Mode mode; int dial; int64_t tick; Messages messages; };
    std::vector<Row> rows;
    bool in_callback = false;
    int stream_rate = 0;
    LiveHooks hooks;
    hooks.stream = [&](int64_t, int hz) {
        require(!in_callback, "40 m callbacks were not serialized");
        in_callback = true;
        stream_rate = hz;
        in_callback = false;
    };
    hooks.decoded = [&](const Channel& channel, int64_t tick, const Messages& messages) {
        require(!in_callback, "40 m callbacks were not serialized");
        in_callback = true;
        rows.push_back({channel.mode, channel.dial, tick, messages});
        in_callback = false;
    };
    int64_t sim_ms = 10, emitted = 0;
    auto receive = [&](IqSink sink) {
        const double angle_step = 2 * std::numbers::pi * shift / rate;
        const std::complex<double> step(std::cos(angle_step), std::sin(angle_step));
        std::vector<IQ> block;
        uint32_t seq = 0;
        size_t pos = 0;
        auto push = [&](size_t n) {
            block.resize(n);
            const double start = std::fmod(angle_step * double(emitted), 2 * std::numbers::pi);
            std::complex<double> lo(std::cos(start), std::sin(start));
            for (size_t i = 0; i < n; ++i, ++pos) {
                const float re = (float(data[2 * pos]) - 127.5f) / 128;
                const float im = (float(data[2 * pos + 1]) - 127.5f) / 128;
                block[i] = IQ(re, im) * IQ(lo);
                lo *= step;
            }
            emitted += int64_t(n);
            sim_ms = 10 + (emitted - 480) * 1000 / rate;
            require(sink(seq++, double(rate), block), "40 m stream feed rejected");
        };
        // The 480-sample first block anchors the stream clock to UTC tick 0.
        push(480);
        while (pos < total_samples) push(std::min<size_t>(8192, total_samples - pos));
    };
    decode_stream(band, (1u << 0) | (1u << 1), hooks, {}, receive, [&] { return sim_ms; });
    require(stream_rate == split_rate, "40 m stream callback reported wrong rate");
    auto check = [&](Mode mode, int dial, const char* text, float low, float high) {
        bool found = false;
        for (const auto& row : rows) {
            if (row.mode != mode || row.tick != 0 || row.dial != dial) continue;
            for (const auto& message : row.messages)
                if (message.text.find(text) != std::string::npos &&
                    message.hz >= low && message.hz <= high)
                    found = true;
        }
        require(found, "missing 40 m known-answer decode on its band dial");
    };
    check(Mode::FT8, 7074000, "GJ0KYZ RK9AX MO05", 1200, 1300);
    check(Mode::JS8, 7078000, "WO7I: ND7M HEARTBEAT SNR +11", 600, 700);
}

void rejections() {
    const auto& band = multi_bands[0];
    expect_throw([&] {
        decode_stream(band, 0, {}, {}, [](IqSink) {}, [] { return int64_t(10); });
    }, "empty mask");
    expect_throw([&] {
        decode_stream(band, 0x80, {}, {}, [](IqSink) {}, [] { return int64_t(10); });
    }, "mask outside channels");
    bool touched = false;
    expect_throw([&] {
        decode_stream(band, 1u << 2, {}, {}, [&](IqSink sink) {
            touched = true;
            std::vector<IQ> block(480);
            require(sink(0, 48000, block), "first packet");
            sink(2, 48000, block);
        }, [] { return int64_t(10); });
    }, "sequence gap");
    require(touched, "gap test never reached receiver");
    expect_throw([&] {
        decode_stream(band, 1u << 2, {}, {}, [](IqSink sink) {
            std::vector<IQ> block(480);
            sink(0, 48000.5, block);
        }, [] { return int64_t(10); });
    }, "fractional IQ rate");
    expect_throw([&] {
        decode_stream(band, 1u << 2, {}, {}, [](IqSink sink) {
            std::vector<IQ> block(480);
            sink(0, 24000, block);
        }, [] { return int64_t(10); });
    }, "IQ rate below 48 kS/s");
    int64_t now = 10;
    expect_throw([&] {
        decode_stream(band, 1u << 2, {}, {}, [&](IqSink sink) {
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
            decode_stream(band, 1u, {}, {}, [&](IqSink sink) {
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
        decode_stream(band, 1u << 2, {}, {}, [&](IqSink sink) {
            std::vector<IQ> block(480);
            require(sink(0, 48000, block), "first packet");
            sink(1, 96000, block);
        }, [] { return int64_t(10); });
    }, "rate change");
}

void cancellation(const std::vector<uint8_t>& data) {
    const auto& band = multi_bands[0];
    {
        std::stop_source source;
        source.request_stop();
        bool received = false;
        expect_throw([&] {
            decode_stream(band, 1u << 2, {}, source.get_token(), [&](IqSink) { received = true; },
                          [] { return int64_t(10); });
        }, "pre-cancelled stream");
        require(!received, "pre-cancelled stream called receiver");
    }
    {
        std::stop_source source;
        expect_throw([&] {
            decode_stream(band, 1u << 2, {}, source.get_token(), [&](IqSink sink) {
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
            decode_stream(band, 1u << 2, hooks, source.get_token(), receive, [&] { return sim_ms; });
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
    band_40m(data);
    short_ft4(data);
    rejections();
    cancellation(data);
    std::cout << "Live multi split, known decodes, gaps, deadlines, cancellation passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "live_multi test: " << error.what() << '\n';
    return 1;
}
