#include "wide.hpp"
#include <array>
#include <fstream>
#include <stdexcept>

namespace zdx::hf {
void validate_rf(Kind kind, int hz) {
    const auto in=[&](int low,int high) {return hz>=low && hz<=high;};
    bool valid=true;
    switch (kind) {
    case Kind::Am: valid=in(100000,30000000) || in(118000000,136999999); break;
    case Kind::Nfm: valid=in(25000000,1000000000); break;
    case Kind::Wfm: valid=in(64000000,108000000); break;
    case Kind::Ism: valid=hz==433920000 || in(868100000,868500000); break;
    case Kind::Adsb: valid=hz==1090000000; break;
    case Kind::Ais: valid=hz==161975000 || hz==162025000; break;
    case Kind::Acars: valid=in(118000000,136999999); break;
    case Kind::Rs41: valid=in(400000000,406000000); break;
    case Kind::Vdl2: valid=in(136000000,136975000) && hz%25000==0; break;
    default: break; // No RF range is inferred from untagged discriminator audio.
    }
    if (!valid) throw std::invalid_argument(std::string(profile(kind).label)+": unsupported RF center");
}

void iq_replay(const Input& input,Metadata& meta,Sink sink,std::stop_token stop,std::function<void(int)> progress) {
    const auto& cfg=input.config;
    if (input.path.extension()!=".cu8" || !std::filesystem::is_regular_file(input.path))
        throw std::invalid_argument("Expected channel-centered .cu8 file");
    if (cfg.reverse || cfg.tone) throw std::invalid_argument("Audio tuning is not valid for IQ");
    if (input.iq_rate<=0 || input.iq_rate>3072000 || !cfg.dial)
        throw std::invalid_argument("Set the actual IQ rate and RF center");
    validate_rf(cfg.kind,cfg.dial);
    const auto total=std::filesystem::file_size(input.path);
    if (!total || total%2) throw std::invalid_argument("Expected complete unsigned IQ pairs");
    std::ifstream file(input.path,std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open IQ file");
    meta={input.path.filename().string(),cfg.dial,input.start_ms.has_value(),false,input.start_ms.value_or(0)*12,{}};
    auto factory=cfg.kind==Kind::Adsb ? adsb : cfg.kind==Kind::Ism ? ism : analog;
    auto decoder=factory(cfg,input.iq_rate,meta.start,std::move(sink));
    std::array<uint8_t,32768> block;
    int last=-1;
    for (uintmax_t pos=0;pos<total && !stop.stop_requested();) {
        const auto n=std::min<uintmax_t>(block.size(),total-pos);
        if (!file.read(reinterpret_cast<char*>(block.data()),n)) throw std::runtime_error("Incomplete IQ recording");
        decoder->push(std::span(block).first(n));
        pos+=n;
        const int pct=int(100.0*pos/total);
        if (progress && pct!=last) { progress(pct);last=pct; }
    }
    if (!stop.stop_requested()) decoder->finish();
}
}
