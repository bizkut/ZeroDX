#pragma once
#include "replay.hpp"
#include "core/iq.hpp"
namespace zdx::hf {
// One native dumphfdl tree per line. Incomplete payloads never yield a fix.
std::vector<Report> hfdl_reports(std::string_view line);
std::vector<Report> vdl2_reports(std::string_view line);
// Decode one local CU8 channel through the selected file-only helper or
// validate its native JSONL export without running a subprocess.
void link_replay(const Input&, Metadata&, Sink, std::stop_token, std::function<void(int)> progress);
// The helper program: the copy bundled with the package (ZDX_HELPER_DIR),
// else the first executable of this name on PATH; empty when there is none.
std::string helper_path(const char* name);
bool helper_installed(const char* name);
// Live HFDL: complex IQ centered on one HFDL channel (whole kHz, 2-30 MHz,
// 12000-3200000 samples/s) piped as CU8 into dumphfdl; its checked reports
// reach sink.report from a reader thread. Throws if dumphfdl is missing.
class HfdlLive {
public:
    HfdlLive(int hz, int rate, Sink sink);
    ~HfdlLive();
    HfdlLive(const HfdlLive&) = delete;
    HfdlLive& operator=(const HfdlLive&) = delete;
    void push(std::span<const zdx::IQ> iq);
private:
    struct State;
    std::unique_ptr<State> state;
};
}
