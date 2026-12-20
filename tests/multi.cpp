#include "core/multi.hpp"
#include "core/multi_limits.hpp"
#include "core/hf/replay.hpp"
#include <limits>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
using namespace zdx;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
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

struct TempDir {
    fs::path path;
    TempDir() {
        auto pattern = (fs::temp_directory_path() / "zdx-multi-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "could not create temporary directory");
        path = pattern;
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void zero_file(const fs::path& path, uintmax_t bytes) {
    std::ofstream out(path, std::ios::binary);
    require(static_cast<bool>(out), "could not create CU8 fixture");
    out.close();
    std::error_code error;
    fs::resize_file(path, bytes, error);
    require(!error, "could not size CU8 fixture");
}

void helpers() {
    require(multi_bands.size() == 3, "expected three bands");
    require(multi_bands[0].center == 14086000 && multi_bands[1].center == 7060000 &&
            multi_bands[2].center == 10136000, "unexpected band centers");
    for (const auto& band : multi_bands) {
        require(band.channels.size() == 7, "expected seven channels per band");
        for (const auto& channel : band.channels)
            require(multi_detail::covers_channel(48000, band.center, channel.dial),
                    "band channel does not fit its 48 kS/s split");
    }
    // 100..3100 Hz USB plus 300 Hz on each side: dial-200..dial+3400.
    require(multi_detail::covers_channel(48000, 14086000, 14074000), "FT8 covered");
    require(multi_detail::covers_channel(48000, 14086000, 14078000), "JS8 covered");
    require(multi_detail::covers_channel(48000, 14086000, 14080000), "FT4 covered");
    require(multi_detail::covers_channel(48000, 14086000, 14095600), "WSPR covered");
    require(!multi_detail::covers_channel(24000, 14086000, 14074000),
            "accepted capture missing the lower 300 Hz margin");
    require(!multi_detail::covers_channel(24000, 14086000, 14095600),
            "accepted capture missing the upper 300 Hz margin");
    require(multi_detail::covers_channel(12000, 14074000, 14074000),
            "rejected centered 12 kS/s coverage");
    require(!multi_detail::covers_channel(12000, 14074000 - 2700, 14074000),
            "accepted upper passband without a 300 Hz margin");
    require(!multi_detail::covers_channel(12000, 14074000 + 5900, 14074000),
            "accepted lower passband without a 300 Hz margin");
    require(multi_detail::covers_channel(12000, 14074000 + 5800, 14074000),
            "rejected exact lower margin boundary");

    require(multi_detail::slot_aligned(0, Mode::FT4), "slot zero not aligned");
    require(multi_detail::slot_aligned(90000, Mode::FT4), "FT4 half-second grid");
    require(!multi_detail::slot_aligned(90001, Mode::FT4), "misaligned slot accepted");
    require(!multi_detail::slot_aligned(-90000, Mode::FT4), "pre-epoch slot accepted");
    require(multi_detail::slot_contiguous(0, 90000, Mode::FT4), "contiguous FT4 slot");
    require(!multi_detail::slot_contiguous(0, 180000, Mode::FT4),
            "slot gap was not detected");
    require(multi_detail::slot_contiguous(0, 180000, Mode::FT8), "contiguous FT8 slot");
    require(!multi_detail::slot_contiguous(0, 180000, Mode::WSPR), "WSPR slot gap");

    // 120 s at 48 kS/s must produce exactly 1,440,000 PCM samples; a dropped
    // block of 8,192 IQ samples (2,048 PCM) must not hide inside rounding.
    require(multi_detail::sample_count_ok(5760000, 48000, 1440000), "exact sample count");
    require(multi_detail::sample_count_ok(5760002, 48000, 1440001), "fractional sample rounding");
    require(!multi_detail::sample_count_ok(5760000, 48000, 1439999),
            "sample count drop not detected");
    require(!multi_detail::sample_count_ok(5760000, 48000, 1440000 - 2048),
            "dropped IQ block not detected");

    require(near(multi_detail::deadline_load(0.5, 2.0), 0.25), "deadline load ratio");
    require(multi_detail::deadline_load(2.0, 2.0)<=1, "exact budget overloaded");
    require(multi_detail::deadline_load(2.01, 2.0)>1, "overload not detected");
    // Tiny startup/tail windows have a fixed grace floor instead of spurious
    // overload from setup/flush overhead.
    require(near(multi_detail::deadline_load(0.001, 1e-9), 0.001 / 0.05),
            "tiny-window grace floor");
    require(multi_detail::deadline_load(0.001, 1e-9)<=1, "tiny tail overloaded");
    require(multi_detail::deadline_load(0.06, 1e-9)>1,
            "tiny window with real overload not rejected");
}

void valid_recordings() {
    TempDir temp;

    // 15 s at 12 kS/s: FT8 has one slot, FT4 two, both from one CU8 read.
    // Exact boundary means the last FT4 and FT8 slots complete during EOF
    // flush, so two FT4 tasks are pending in the final window.
    {
        const auto path = temp.path / "two.cu8";
        zero_file(path, 15 * 12000 * 2);
        MultiInput input{path, 12000, 14078600, 0, (1u << 0) | (1u << 2)};
        struct Event {
            Mode mode;
            int64_t tick;
        };
        std::vector<Event> events;
        std::vector<int> progress;
        const auto stats = replay_channels(
            input,
            [&](const Channel& channel, int64_t tick, const Messages& messages) {
                require(messages.empty(), "silence decoded a message");
                events.push_back({channel.mode, tick});
            },
            {}, [&](int percent) { progress.push_back(percent); });
        require(near(stats.seconds, 15.0), "capture duration");
        require(stats.worst_load >= 0 && stats.worst_load <= 1.0, "valid replay overloaded");
        require(stats.channel[0].slots == 1 && stats.channel[0].pcm_samples == 180000,
                "FT8 slot or sample count");
        require(stats.channel[1].slots == 0 && stats.channel[2].slots == 2 &&
                stats.channel[2].pcm_samples == 180000,
                "FT4 slot or sample count");
        require(stats.channel[3].slots == 0, "unselected WSPR channel ran");
        require(events.size() == 3 && events[0].mode == Mode::FT8 && events[0].tick == 0 &&
                events[1].mode == Mode::FT4 && events[1].tick == 0 &&
                events[2].mode == Mode::FT4 && events[2].tick == 90000,
                "serialized deterministic callback order");
        require(!progress.empty() && progress.back() == 100 &&
                std::is_sorted(progress.begin(), progress.end()),
                "progress is not monotonic input percent");
    }

    // Exact 7.5 s slot boundary at 48 kS/s: UsbDemod's resampler/FIR tail is
    // withheld until finish(); without that tail FT4 would stay incomplete.
    {
        const auto path = temp.path / "ft4-48k.cu8";
        zero_file(path, 360000 * 2); // 7.5 s at 48 kS/s
        MultiInput input{path, 48000, 14080000, 0, 1u << 2};
        size_t calls = 0;
        const auto stats = replay_channels(input, [&](const Channel& channel, int64_t tick,
                                                      const Messages&) {
            ++calls;
            require(channel.mode == Mode::FT4 && tick == 0, "48 kS/s FT4 slot");
        });
        require(near(stats.seconds, 7.5), "48 kS/s capture duration");
        require(calls == 1 && stats.channel[2].slots == 1, "FT4 slot missing at exact boundary");
        require(stats.channel[2].pcm_samples == 90000,
                "SRC tail sample count not delivered");
    }

    // A tiny trailing partial window must not cause spurious overload even
    // though its EOF flush completes the preceding slot.
    {
        const auto path = temp.path / "ft4-tail.cu8";
        constexpr int64_t iq = 360000 + 2; // 7.5 s at 48 kS/s + 2 IQ samples
        zero_file(path, static_cast<uintmax_t>(iq) * 2);
        MultiInput input{path, 48000, 14080000, 0, 1u << 2};
        size_t calls = 0;
        const auto stats = replay_channels(input, [&](const Channel& channel, int64_t tick,
                                                      const Messages&) {
            ++calls;
            require(channel.mode == Mode::FT4 && tick == 0, "tiny-tail FT4 slot");
        });
        require(calls == 1 && stats.channel[2].slots == 1, "tiny tail lost the prior slot");
        require(multi_detail::sample_count_ok(iq, 48000, stats.channel[2].pcm_samples),
                "tiny tail sample count");
        require(stats.worst_load <= 1.0, "tiny tail caused spurious overload");
    }

    // JS8 Turbo is a six-second slot in Multi. The WO7I tone vector is
    // independent of the modem, with JS8Call's modified Costas arrays and
    // Turbo's 600 samples/symbol (100 ms start delay) at 12 kHz.
    {
        const std::string tones0 =
            "4256130204206772122212213562364460714256130367161372263600304176452364764256130";
        require(tones0.size() == 79, "bad JS8 tone fixture");
        constexpr std::array<std::array<int,7>,3> sync{{
            {0,6,2,3,5,4,1}, {1,5,0,2,3,6,4}, {2,5,0,6,4,1,3}
        }};
        std::array<char,79> tones{};
        for (size_t i = 0; i < tones.size(); ++i) tones[i] = tones0[i];
        for (int block = 0; block < 3; ++block)
            for (int i = 0; i < 7; ++i)
                tones[size_t(block * 36 + i)] = char('0' + sync[size_t(block)][size_t(i)]);
        constexpr int rate = 12000;
        constexpr int symbol = 600;
        const size_t samples = size_t(slot_samples(Mode::JS8Turbo));
        const double spacing = double(rate) / symbol;
        const double hz = 637.5;
        std::vector<uint8_t> bytes(samples * 2, 128);
        size_t cursor = size_t(rate) / 10;
        double phase = 0;
        for (char tone : tones) {
            const double step = 2 * std::numbers::pi * (hz + (tone - '0') * spacing) / rate;
            for (int n = 0; n < symbol; ++n, ++cursor) {
                if (cursor < samples) {
                    const double amp = 0.75;
                    bytes[2 * cursor] = uint8_t(std::lround(127.5 + 127.5 * amp * std::cos(phase)));
                    bytes[2 * cursor + 1] = uint8_t(std::lround(127.5 + 127.5 * amp * std::sin(phase)));
                }
                phase += step;
                if (phase > 2 * std::numbers::pi) phase -= 2 * std::numbers::pi;
            }
        }
        const auto path = temp.path / "js8-turbo.cu8";
        {
            std::ofstream out(path, std::ios::binary);
            require(out.write(reinterpret_cast<const char*>(bytes.data()),
                              std::streamsize(bytes.size())).good(),
                    "could not write JS8 Turbo fixture");
        }
        MultiInput input{path, rate, 14078000, 0, 1u << 6};
        bool decoded = false;
        const auto stats = replay_channels(input,
            [&](const Channel& channel, int64_t tick, const Messages& messages) {
                require(channel.mode == Mode::JS8Turbo && channel.dial == 14078000 && tick == 0,
                        "unexpected JS8 Turbo slot");
                for (const auto& message : messages)
                    if (message.text.find("WO7I: ND7M HEARTBEAT SNR +11") != std::string::npos)
                        decoded = true;
            });
        require(stats.channel[6].slots == 1 && stats.channel[6].pcm_samples == 72000,
                "JS8 Turbo did not use one six-second slot");
        require(decoded, "JS8 Turbo did not decode in Multi");
    }

    // 120 s at 48 kS/s ending exactly on the WSPR slot boundary completes the
    // full 120 s slot only after UsbDemod flushes the resampler/FIR tail.
    {
        const auto path = temp.path / "wspr-48k.cu8";
        zero_file(path, 120LL * 48000 * 2);
        MultiInput input{path, 48000, 14095600, 0, 1u << 3};
        size_t calls = 0;
        const auto stats = replay_channels(input, [&](const Channel& channel, int64_t tick,
                                                      const Messages&) {
            ++calls;
            require(channel.mode == Mode::WSPR && tick == 0, "48 kS/s WSPR slot");
        });
        require(near(stats.seconds, 120.0), "48 kS/s WSPR duration");
        require(calls == 1 && stats.channel[3].slots == 1, "WSPR slot lost at exact boundary");
        require(stats.channel[3].pcm_samples == 1440000,
                "120 s WSPR SRC tail sample count not delivered");
        require(stats.worst_load <= 1.0, "exact WSPR boundary overloaded");
    }
}

void rejections() {
    TempDir temp;
    const auto valid = temp.path / "valid.cu8";
    zero_file(valid, 90000 * 2); // 7.5 s at 12 kS/s, one FT4 slot
    const MultiInput base{valid, 12000, 14080000, 0, 1u << 2};
    // Direct callers need the same timestamp guard as the number editors,
    // before writing potentially overflowing 12 kHz ticks into the metadata.
    for (auto ms : {int64_t(-1),std::numeric_limits<int64_t>::max()}) {
        hf::Input input{valid,{.kind=hf::Kind::Multi,.dial=base.center},ms,base.rate,base.mask};
        hf::Metadata meta;
        expect_throw([&]{hf::replay(input,meta,{});},"invalid replay timestamp");
        require(!meta.timed,"invalid UTC published as valid capture metadata");
    }

    expect_throw([&] { MultiInput in = base; in.mask = 0; replay_channels(in, {}); },
                 "empty mask");
    expect_throw([&] { MultiInput in = base; in.mask = 0x80; replay_channels(in, {}); },
                 "mask bit outside band channels");
    expect_throw([&] { MultiInput in = base; in.band = multi_bands.size(); replay_channels(in, {}); },
                 "band outside table");
    expect_throw([&] { MultiInput in = base; in.mask = 0x80000001u; replay_channels(in, {}); },
                 "high invalid mask bit");
    expect_throw([&] { MultiInput in = base; in.rate = 11999; replay_channels(in, {}); },
                 "rate below CLI minimum");
    expect_throw([&] { MultiInput in = base; in.rate = 3072001; replay_channels(in, {}); },
                 "rate above maximum");
    expect_throw([&] { MultiInput in = base; in.center = 0; replay_channels(in, {}); },
                 "zero center");
    expect_throw([&] { MultiInput in = base; in.center = -14080000; replay_channels(in, {}); },
                 "negative center");
    expect_throw([&] {
        MultiInput in = base;
        in.center = 14080000 - 2700; // covers 100..3100 but not the upper margin
        replay_channels(in, {});
    }, "incomplete upper margin");
    expect_throw([&] {
        MultiInput in = base;
        in.center = 14080000 + 5900; // covers passband but not lower margin
        replay_channels(in, {});
    }, "incomplete lower margin");
    expect_throw([&] {
        MultiInput in = base;
        in.rate = 24000;
        in.center = 14000000;
        in.mask = 0xFu;
        replay_channels(in, {});
    }, "incomplete multi-channel coverage");
    expect_throw([&] { MultiInput in = base; in.start_ms = -1; replay_channels(in, {}); },
                 "negative start timestamp");
    expect_throw([&] {
        MultiInput in = base;
        in.start_ms = 253402300800000LL;
        replay_channels(in, {});
    }, "out-of-range start timestamp");

    expect_throw([&] {
        MultiInput in = base;
        in.path = temp.path / "absent.cu8";
        replay_channels(in, {});
    }, "missing file");

    const auto odd = temp.path / "odd.cu8";
    zero_file(odd, 901);
    expect_throw([&] {
        MultiInput in = base;
        in.path = odd;
        replay_channels(in, {});
    }, "truncated odd CU8 input");

    const auto short_slot = temp.path / "short-slot.cu8";
    zero_file(short_slot, 89999 * 2); // one sample short of a complete FT4 slot
    expect_throw([&] {
        MultiInput in = base;
        in.path = short_slot;
        replay_channels(in, {});
    }, "incomplete FT4 slot");

    // Off-grid start: 7.5 s from 1 ms leaves only a partial head/tail and no
    // complete UTC-aligned slot.
    expect_throw([&] {
        MultiInput in = base;
        in.path = valid;
        in.start_ms = 1;
        replay_channels(in, {});
    }, "off-grid capture accepted without a complete slot");

    // WSPR selected on a 1 s capture: WSPR period is 120 s, so its slot stream
    // is missing.
    const auto short_wspr = temp.path / "short-wspr.cu8";
    zero_file(short_wspr, 12000 * 2);
    expect_throw([&] {
        MultiInput in = base;
        in.path = short_wspr;
        in.center = 14095600;
        in.mask = 1u << 3;
        replay_channels(in, {});
    }, "missing complete WSPR slot");
}

void cancellation() {
    TempDir temp;
    const auto path = temp.path / "slot.cu8";
    zero_file(path, 90000 * 2); // 7.5 s FT4 at 12 kS/s
    MultiInput input{path, 12000, 14080000, 0, 1u << 2};

    {
        std::stop_source source;
        source.request_stop();
        expect_throw([&] { replay_channels(input, {}, source.get_token()); },
                     "pre-cancelled replay");
    }

    {
        std::stop_source source;
        size_t calls = 0;
        expect_throw([&] {
            replay_channels(
                input,
                [&](const Channel&, int64_t, const Messages&) { ++calls; },
                source.get_token(),
                [&](int) { source.request_stop(); });
        }, "progress cancellation");
        require(calls == 0, "callback published after cancellation");
    }

    {
        std::stop_source source;
        size_t calls = 0;
        expect_throw([&] {
            replay_channels(
                input,
                [&](const Channel&, int64_t, const Messages&) {
                    ++calls;
                    source.request_stop();
                },
                source.get_token());
        }, "cancellation from channel sink");
        require(calls == 1, "sink cancellation was not propagated");
    }
}

} // namespace

int main() try {
    helpers();
    valid_recordings();
    rejections();
    cancellation();
    std::cout << "Multi-channel coverage, slots, drops, deadlines, cancellation passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "multi test: " << error.what() << '\n';
    return 1;
}
