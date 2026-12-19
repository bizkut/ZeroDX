#include "ftx.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <common/monitor.h>
#include <ft8/message.h>

namespace zdx {
namespace {

// Type 3 (ARRL RTTY Roundup): TU, two 28-bit calls, R, report, exchange.
// Field order and multiplier assignments: WSJT-X lib/77bit/packjt77.f90.
std::string contest_message(const ftx_message_t& message) {
    static constexpr const char* regions[] = {
        "AL","AK","AZ","AR","CA","CO","CT","DE","FL","GA",
        "HI","ID","IL","IN","IA","KS","KY","LA","ME","MD",
        "MA","MI","MN","MS","MO","MT","NE","NV","NH","NJ",
        "NM","NY","NC","ND","OH","OK","OR","PA","RI","SC",
        "SD","TN","TX","UT","VT","VA","WA","WV","WI","WY",
        "NB","NS","QC","ON","MB","SK","AB","BC","NWT","NF",
        "LB","NU","YT","PEI","DC","DR","FR","GD","GR","OV","ZH","ZL"
    };
    auto bit = [&](int i) { return (message.payload[i / 8] >> (7 - i % 8)) & 1; };
    auto field = [&](int start, int count) {
        int value = 0;
        for (int i = start; i < start + count; ++i) value = value * 2 + bit(i);
        return value;
    };

    // Reuse ft8_lib's callsign decoder: type 1 has a suffix bit after each
    // callsign instead of the leading TU bit. Leave both suffixes clear.
    ftx_message_t standard{};
    for (int i = 0; i < 56; ++i) {
        int dest = i + (i >= 28);
        standard.payload[dest / 8] |= bit(1 + i) << (7 - dest % 8);
    }
    standard.payload[9] = 1 << 3;
    char to[16]{}, from[16]{}, grid[8]{};
    ftx_field_t fields[FTX_MAX_MESSAGE_FIELDS]{};
    if (ftx_message_decode_std(&standard, nullptr, to, from, grid, fields) != FTX_MESSAGE_RC_OK)
        return {};

    int code = field(61, 13);
    std::string exchange;
    if (code > 0 && code < 8000) {
        exchange = std::to_string(10000 + code).substr(1);
    } else {
        const int index = code - 8001;
        const int count = std::size(regions);
        if (index < 0 || index >= count + 99) return {};
        exchange = index < count ? regions[index] : "X" + std::to_string(101 + index - count).substr(1);
    }
    std::string text = bit(0) ? "TU; " : "";
    text += to;
    text += ' ';
    text += from;
    text += bit(57) ? " R " : " ";
    return text + std::to_string(529 + 10 * field(58, 3)) + " " + exchange;
}

std::string unpack(const ftx_message_t& message) {
    if (ftx_message_get_type(&message) == FTX_MESSAGE_TYPE_ARRL_RTTY)
        return contest_message(message);
    char text[FTX_MAX_MESSAGE_LENGTH]{};
    ftx_message_offsets_t offsets{};
    if (ftx_message_decode(&message, nullptr, text, &offsets) != FTX_MESSAGE_RC_OK) return {};
    return text;
}

} // namespace

Messages decode_ftx(Mode mode, std::span<const int16_t> pcm) {
    if ((mode != Mode::FT8 && mode != Mode::FT4) || pcm.size() != static_cast<size_t>(slot_samples(mode)))
        throw std::invalid_argument("expected a full FT8 or FT4 slot");
    // The scan limit applies to the lowest tone. The waterfall also needs
    // the remaining tones (62.5 Hz for FT4 and 43.75 Hz for FT8).
    constexpr float highest = 3200;
    const float width = mode == Mode::FT4 ? 3 / FT4_SYMBOL_PERIOD : 7 / FT8_SYMBOL_PERIOD;
    const monitor_config_t config{50, highest + width, sample_rate, 2, 2,
        mode == Mode::FT4 ? FTX_PROTOCOL_FT4 : FTX_PROTOCOL_FT8};
    monitor_t monitor{};
    monitor_init(&monitor, &config);
    std::unique_ptr<monitor_t, decltype(&monitor_free)> cleanup(&monitor, monitor_free);
    std::vector<float> frame(monitor.block_size);
    while (pcm.size() >= frame.size()) {
        std::transform(pcm.begin(), pcm.begin() + frame.size(), frame.begin(),
                       [](int16_t x) { return x / 32768.0f; });
        monitor_process(&monitor, frame.data());
        pcm = pcm.subspan(frame.size());
    }

    const auto& wf = monitor.wf;
    std::array<ftx_candidate_t, 140> candidates;
    Messages result;
    auto attempt = [&](const ftx_candidate_t& c) {
        ftx_message_t message{};
        ftx_decode_status_t status{};
        if (!ftx_decode_candidate(&wf, &c, 25, &message, &status)) return;
        auto text = unpack(message);
        if (text.empty()) return;
        float hz = (monitor.min_bin + c.freq_offset + float(c.freq_sub) / wf.freq_osr) / monitor.symbol_period;
        if (hz > highest) return;
        float dt = (c.time_offset + float(c.time_sub) / wf.time_osr) * monitor.symbol_period;
        // Adjacent oversampled sync peaks may yield the same transmission.
        if (std::none_of(result.begin(), result.end(), [&](const Message& other) {
                return other.text == text && std::abs(other.hz - hz) < 1.0f / monitor.symbol_period;
            })) result.push_back({std::move(text), hz, dt});
    };

    // ft8_lib searches starts in [-10, 20) symbols. FT4's shorter symbols
    // leave room for substantially later starts inside a full 7.5 s slot.
    const int last_start = wf.num_blocks - (mode == Mode::FT4 ? FT4_NN : FT8_NN);
    for (int base = 0; base <= last_start; base += 20) {
        auto view = wf;
        view.mag += base * wf.block_stride;
        view.num_blocks -= base;
        const int count = ftx_find_candidates(&view, candidates.size(), candidates.data(), 10);
        for (int i = 0; i < count; ++i) {
            auto c = candidates[i];
            if (base && c.time_offset < 0) continue; // covered by previous search
            c.time_offset += base;
            attempt(c);
        }
        if (mode == Mode::FT8) {
            // A burst over the beginning of the slot can dominate soft decisions
            // despite strong later sync. Erase the first quarter of the waterfall
            // after the normal pass and retain the same LDPC and CRC requirements.
            std::fill_n(wf.mag, (wf.num_blocks / 4) * wf.block_stride, 0);
            for (int i = 0; i < count && candidates[i].score >= 15; ++i)
                attempt(candidates[i]);
        }
    }
    return result;
}

} // namespace zdx
