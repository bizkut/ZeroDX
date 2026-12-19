#pragma once

#include "history.hpp"
#include "iq.hpp"
#include <array>
#include <filesystem>
#include <string_view>

namespace zdx {

struct RecordingInfo {
    std::string source;
    int frequency;
    std::string mode;
    bool estimated;
    int audio_cut = 0; // nonzero for demodulated Listen audio
};

void write_audio(const std::filesystem::path& path, const RecordingInfo& info,
                 int64_t tick, std::span<const int16_t> pcm);
int64_t recording_start(std::string_view comment);

using Cu8 = std::array<uint8_t, 2>;
struct IqSnapshot {
    int64_t tick;
    double rate;
    std::vector<Cu8> data;
    void save(const std::filesystem::path& prefix, const RecordingInfo& info) const;
};

class IqHistory {
public:
    explicit IqHistory(int seconds) : seconds_(seconds) {}
    void push(uint32_t seq, double rate, int64_t tick, std::span<const IQ> samples);
    IqSnapshot snapshot() const;
private:
    int seconds_;
    double rate_ = 0;
    int64_t tick_ = 0;
    std::optional<uint32_t> next_;
    std::unique_ptr<History<Cu8>> history_;
};
} // namespace zdx
