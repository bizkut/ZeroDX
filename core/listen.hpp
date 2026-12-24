#pragma once
#include "core/session.hpp"
#include <memory>
#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace zdx {
// Values are stored in memories and recordings: append only.
// SAM: synchronous AM, both sidebands, detected against a carrier PLL;
// SAMU/SAML: the same, upper or lower sideband only.
enum class Demod { AM, USB, LSB, NFM, WFM, SAM, SAMU, SAML };
// Cycling order.
inline constexpr Demod demods[]{Demod::AM,Demod::USB,Demod::LSB,Demod::SAM,Demod::SAMU,Demod::SAML,
                                Demod::NFM,Demod::WFM};
inline constexpr const char* label(Demod d) {
    return d==Demod::AM?"AM":d==Demod::USB?"USB":d==Demod::LSB?"LSB":d==Demod::NFM?"NFM":d==Demod::SAM?"SAM":
           d==Demod::SAMU?"SAM-U":d==Demod::SAML?"SAM-L":"WFM";
}
inline constexpr bool synchronous(Demod d) { return d==Demod::SAM || d==Demod::SAMU || d==Demod::SAML; }
// The contiguous RF range (Hz) holding dial where the demodulator is offered,
// if any: AM/USB/LSB/SAM on HF (0.1-30 MHz) and AM on the civil airband
// (118-137 MHz); NFM 25-1000 MHz outside the airband (CB, 10 m, VHF/UHF land
// mobile, marine, amateur); WFM 64-108 MHz broadcasting (OIRT, Japan and
// CCIR bands).
std::optional<std::pair<int,int>> demod_range(Demod, int dial);
// Demodulators offered at dial, in cycling order.
std::vector<Demod> demods_at(int dial);
// ACARS uses 2.4 kHz sidebands; this also passes them from a receiver 1.3 kHz
// off frequency (10 ppm). Not offered for listening.
inline constexpr int acars_cut=4500;
struct Tuning {
    Demod demod=Demod::AM;
    int dial=6070000; // original RF in Hz
    // AM/SAM/USB/LSB: audio high cut in Hz (AM and SAM pass both sides).
    // NFM/WFM: RF channel bandwidth in Hz, centered on the dial.
    int cut=4000;
    bool fm() const { return demod==Demod::NFM || demod==Demod::WFM; }
    // Audio passband: NFM starts at 300 Hz to drop CTCSS tones (67-254 Hz).
    int low() const { return demod==Demod::AM||synchronous(demod)||demod==Demod::WFM?50:demod==Demod::NFM?300:200; }
    // Playback and the scope stop at 4 kHz.
    int high() const { return demod==Demod::NFM?3000:demod==Demod::WFM?4000:cut; }
    std::span<const int> cuts() const;
    // NFM: 11 kHz for 12.5 kHz channels (2.5 kHz deviation), 16 kHz for
    // 25 kHz channels (5 kHz deviation). Broadcast FM: 75 kHz deviation.
    int deviation() const { return demod==Demod::WFM?75000:cut<=11000?2500:5000; }
    // RF passband the receiver must cover.
    std::pair<int,int> passband() const {
        if (fm()) return {dial-cut/2,dial+cut/2};
        return {dial-(demod==Demod::USB?0:cut),dial+(demod==Demod::LSB?0:cut)};
    }
    // Minimum complex sample rate: the 12 kHz listening channel, 24 kHz for
    // NFM, 240 kHz for broadcast FM with its 57 kHz RDS subcarrier.
    int channel_rate() const { return demod==Demod::NFM?24000:demod==Demod::WFM?240000:12000; }
    bool valid() const {
        if (!demod_range(demod,dial)) return false;
        if (demod==Demod::AM && cut==acars_cut) return true;
        for (int value:cuts()) if (value==cut) return true;
        return false;
    }
};
// The initial cut of a demodulator: AM 4 kHz, SSB 2.4 kHz, NFM a 25 kHz
// channel, WFM 200 kHz.
int default_cut(Demod);
// Text the FM demodulator reports while listening: RDS station data and
// squelch changes.
using ListenStatus = std::function<void(std::string_view)>;
// A second NFM output for data decoders: the discriminator without
// de-emphasis, voice filtering or squelch. Flat12 is 12 kHz audio
// (5 kHz low-pass) for AFSK; Flat48 is exactly 48 kHz for GMSK/GFSK and needs
// at least 48 kS/s IQ. Ticks: 12 kHz for Flat12, 48 kHz for Flat48.
enum class DataTap { None, Flat12, Flat48 };
struct ListenOptions {
    ListenStatus status;                      // "SQ:1"/"SQ:0", "PI:ABCD PS:NAME", SAM "LK:1"/"LK:0" (carrier lock)
    int itu_region = 0;                       // WFM de-emphasis: 75 us in Region 2, else 50 us
    const std::atomic<bool>* squelch = nullptr; // NFM squelch gates audio while true (always when null)
    int shift_hz = 0;                         // the dial lies this far below the IQ center
    DataTap tap = DataTap::None;              // NFM only
    UsbDemod::Sink data;                      // tap output; a new sequence run starts a segment
};
// Minimum IQ rate for the tuning and tap.
inline int listen_rate(Tuning t, DataTap tap) { return tap==DataTap::Flat48?std::max(48000,t.channel_rate()):t.channel_rate(); }
class ListenDemod {
public:
    ListenDemod(Tuning, UsbDemod::Sink, ListenOptions = {});
    ~ListenDemod();
    bool push(uint32_t seq,double rate,int64_t tick,std::span<const IQ> samples);
    // NFM squelch level (discriminator noise above 4 kHz / half the channel).
    double noise() const;
    void finish();
private:
    struct State;
    struct Fm;
    std::unique_ptr<State> state;
    std::unique_ptr<Fm> fm;
};
std::vector<Receiver> listen_receivers(const Request&,const std::vector<Receiver>&,Tuning,DataTap=DataTap::None);
// The receiver can listen to this tuning with this tap.
bool listen_compatible(const Receiver&,Tuning,DataTap=DataTap::None);
// VHF data modes run on the listening path: APRS as NFM with the flat 12 kHz
// tap, ACARS as airband AM. Other modes have no listening tuning.
inline std::optional<Tuning> data_tuning(Mode mode,int dial) {
    if (mode==Mode::APRS) return Tuning{Demod::NFM,dial,16000};
    if (mode==Mode::ACARS) return Tuning{Demod::AM,dial,acars_cut};
    return std::nullopt;
}
inline DataTap data_tap(Mode mode) { return mode==Mode::APRS?DataTap::Flat12:DataTap::None; }
// Data-mode service frequency minus USB dial: where the decoder expects the
// signal in audio (NAVTEX/SITOR-B/DSC FSK centered at 1700 Hz, NCDXF CW at
// 700 Hz, weather fax centered at 1900 Hz). Zero when the dial is the RF.
constexpr int data_offset(Mode mode) {
    switch (mode) {
    case Mode::NAVTEX: case Mode::SitorB: case Mode::DSC: return 1700;
    case Mode::NCDXF: return 700;
    case Mode::Fax: return 1900;
    default: return 0;
    }
}
// NFM squelch gates audio while *squelch is true (always when null). A data
// tap is delivered through hooks.data.
void run_listen(const Receiver&,Tuning,SessionHooks,std::stop_token,const std::atomic<bool>* squelch=nullptr,
                DataTap tap=DataTap::None);
}
