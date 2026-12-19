#pragma once
#include "core/hf/replay.hpp"

namespace zdx {
struct LabPreview {
    int width, height, rows;
    std::string mode;
    std::array<uint32_t,320*104> pixels;
};
// A 320x104 screen preview of the received rows.
std::shared_ptr<LabPreview> thumbnail(const hf::Image& image);
struct LabOutput {
    int progress = 0;
    bool finished = false;
    std::string text, status;
    std::shared_ptr<const LabPreview> preview;
    std::shared_ptr<const hf::Image> frame;
    hf::Metadata metadata;
    std::vector<hf::Fix> fixes;
    int reports = 0;
    int64_t audio_samples = 0;
};
struct Lab {
    enum class Edit { None, Tone, Dial, Utc, Rate } edit = Edit::None;
    hf::Input input;
    LabOutput output;
    int scroll = 0;
    bool viewing = false, map = false;
    bool muted = true;
    int volume = 50;
    int fix = 0;
    bool flat_wav = false;
    bool choosing_channels = false;
    bool show_messages = false;
    const hf::Profile& profile() const { return hf::profile(input.config.kind); }
    bool supports(hf::Feed feed) const {
        const auto ext=input.path.extension();
        if (ext==".jsonl") return feed==hf::Feed::DataLink;
        if (ext==".cu8") return feed==hf::Feed::DataLink || feed==hf::Feed::IQ;
        if (ext==".dis") return feed==hf::Feed::Discriminator;
        return feed==hf::Feed::Audio || (flat_wav && feed==hf::Feed::Discriminator);
    }
};
}
