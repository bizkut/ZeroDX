#pragma once
#include "hf.hpp"
#include "core/multi.hpp"
#include <array>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace zdx::hf {
enum class Feed { Audio, Discriminator, IQ, DataLink };
struct Profile {
    Kind kind;
    const char* key;
    const char* label;
    int tone;
    Feed feed = Feed::Audio;
    bool audible = false;
};
inline constexpr std::array profiles{
    Profile{Kind::Rtty,"rtty","RTTY 45",2125}, Profile{Kind::Psk31,"psk31","BPSK31",1000},
    Profile{Kind::Psk63,"psk63","BPSK63",1000}, Profile{Kind::Psk125,"psk125","BPSK125",1000},
    Profile{Kind::Sstv,"sstv","SSTV",0}, Profile{Kind::Fax,"fax","WeatherFax",0},
    Profile{Kind::Beacon,"beacon","NCDXF",700},
    Profile{Kind::Navtex,"navtex","NAVTEX",1700}, Profile{Kind::SitorB,"sitor-b","SITOR-B",1700},
    Profile{Kind::MarineRtty,"marine-rtty","Marine RTTY",1000}, Profile{Kind::Dsc,"dsc","HF DSC",1700},
    Profile{Kind::Selcal,"selcal","SELCAL",0}, Profile{Kind::Volmet,"volmet","VOLMET",0,Feed::Audio,true},
    Profile{Kind::Hfdl,"hfdl","HFDL",0,Feed::DataLink},
    Profile{Kind::Am,"am","AM",0,Feed::IQ,true}, Profile{Kind::Nfm,"nfm","NFM",0,Feed::IQ,true},
    Profile{Kind::Wfm,"wfm","FM / RDS",0,Feed::IQ,true}, Profile{Kind::Aprs,"aprs","APRS",0},
    Profile{Kind::Ais,"ais","AIS",0,Feed::Discriminator}, Profile{Kind::Acars,"acars","VHF ACARS",0},
    Profile{Kind::Vdl2,"vdl2","VDL Mode 2",0,Feed::DataLink}, Profile{Kind::Adsb,"adsb","ADS-B",0,Feed::IQ},
    Profile{Kind::Pocsag,"pocsag","POCSAG",0,Feed::Discriminator}, Profile{Kind::Flex,"flex","FLEX",0,Feed::Discriminator},
    Profile{Kind::Ism,"ism","Weather",0,Feed::IQ}, Profile{Kind::Rs41,"rs41","RS41",0,Feed::Discriminator},
    Profile{Kind::Dmr,"dmr","DMR",0,Feed::Discriminator,true}, Profile{Kind::Dstar,"dstar","D-STAR",0,Feed::Discriminator,true},
    Profile{Kind::M17,"m17","M17",0,Feed::Discriminator,true}, Profile{Kind::Ysf,"ysf","YSF",0,Feed::Discriminator},
    Profile{Kind::Multi,"multi","20 m split",0,Feed::IQ}
};
static_assert([]{
    for (size_t i=0;i<profiles.size();++i) if (size_t(profiles[i].kind)!=i) return false;
    return profiles.back().kind==Kind::Multi;
}());
inline constexpr const Profile& profile(Kind kind) { return profiles.at(size_t(kind)); }
inline constexpr bool audible(Kind kind) { return profile(kind).audible; }
inline constexpr bool uses_iq(Kind kind) {
    return profile(kind).feed==Feed::IQ || profile(kind).feed==Feed::DataLink;
}
inline bool reversible(Kind kind) {
    return kind==Kind::Rtty || kind==Kind::Fax || kind==Kind::Navtex ||
           kind==Kind::SitorB || kind==Kind::MarineRtty || kind==Kind::Dsc;
}
struct Input {
    std::filesystem::path path;
    Config config;
    std::optional<int64_t> start_ms;
    int iq_rate = 0; // complex samples/s of CU8
    unsigned channels = 1; // 20 m split starts with FT8 only
};
struct Metadata {
    std::string source;
    int dial = 0;
    bool timed = false, estimated = false;
    int64_t start = 0;
    std::string hint;
    std::optional<MultiStats> split;
};
// Source and clock are set before the first callback. Split statistics are
// final only at successful EOF. Progress is input percent, not frame validity.
void replay(const Input& input, Metadata& metadata, Sink sink, std::stop_token stop = {},
            std::function<void(int)> progress = {});
void save_png(const std::filesystem::path& path, const Image& image, const Metadata& metadata);
}
