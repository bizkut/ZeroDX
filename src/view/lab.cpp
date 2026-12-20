#include "screen.hpp"
#include "core/multi.hpp"
#include <algorithm>

namespace zdx {
void Screen::lab() {
    using std::to_string;
    using hf::Kind;
    const auto& state = m.lab;
    const auto& config = state.input.config;
    const auto& profile = state.profile();
    const auto& out = state.output;
    if (state.choosing_channels) {
        lab_channels(state.input.channels);
        return;
    }
    if (state.edit != Lab::Edit::None) {
        const bool time = state.edit==Lab::Edit::Utc;
        const bool rate=state.edit==Lab::Edit::Rate;
        const bool iq=hf::uses_iq(config.kind);
        heading(time ? "Capture start time" : rate ? "Complex IQ rate" : iq ? "Channel center" :
            state.edit==Lab::Edit::Dial ? "USB dial" : "Audio tone", time ? "Unix UTC ms" : rate ? "Samples / s" : "Hz");
        text(10,39,300,time ? "First sample, in Unix milliseconds" : rate ? "Complex samples per second" :
            iq ? "Channel center in Hz" : state.edit==Lab::Edit::Dial ?
            "Original dial, before upconversion" : config.kind==Kind::Rtty ? "Upper of the two RTTY tones" : "Signal center in the recording",p.dim);
        box(8,64,304,36,p.raised,4);
        text(15,72,292,m.entry+"_",p.accent,16);
        text(10,113,300,iq ? "Use the actual capture parameters" : "Blank restores the file tag or default",p.dim);
        return;
    }
    if (!state.viewing) {
        const bool iq=state.input.path.extension()==".cu8";
        const bool flat=profile.feed==hf::Feed::Discriminator;
        heading("Radio Lab",iq ? "Centered CU8" : flat ? "Flat 48 kHz" :
                profile.feed==hf::Feed::DataLink ? "JSONL import" : "Offline WAV");
        text(8,30,304,state.input.path.filename().string(),p.dim);
        box(6,50,308,41,p.panel,4);
        text(13,59,151,profile.label,p.accent,18);
        if (hf::uses_iq(config.kind)) {
            if (!iq) {
                text(163,63,145,config.kind==Kind::Hfdl ? "dumphfdl export" : "dumpvdl2 export",p.text);
                text(9,99,304,"Read supported, intact message trees",p.text);
                text(9,123,304,"Imported checks are not authenticated",p.dim,10);
                return;
            }
            std::string requirement;
            switch (config.kind) {
            case Kind::Multi: requirement="B Channels     U UTC ms: "+
                (state.input.start_ms ? to_string(*state.input.start_ms) : "unset"); break;
            case Kind::Hfdl: requirement="12-192 kS/s    Requires dumphfdl"; break;
            case Kind::Vdl2: requirement="105 kS/s multiples    Requires dumpvdl2"; break;
            case Kind::Wfm: requirement="240+ kS/s    B De-emphasis: "+to_string(config.deemphasis)+" us"; break;
            case Kind::Nfm: requirement="48+ kS/s    Narrow FM"; break;
            case Kind::Am: requirement="48+ kS/s    Airband or AM broadcast"; break;
            case Kind::Adsb: requirement="2 MS/s    1090 MHz    DF17"; break;
            case Kind::Ism: requirement="250 kS/s  433.92 or 868.1-868.5 MHz"; break;
            default: break;
            }
            if (config.kind==Kind::Multi) {
                std::string names;
                for (size_t i=0;i<multi_bands[0].channels.size();++i)
                    if (state.input.channels&(1u<<i)) { names+=label(multi_bands[0].channels[i].mode); names+=' '; }
                text(135,63,175,names,p.good);
            } else text(165,63,140,"Single channel",p.text);
            text(9,99,304,"Rate: "+(state.input.iq_rate ? to_string(state.input.iq_rate) : "unset")+
                 "   RF: "+(config.dial ? to_string(config.dial)+" Hz" : "unset"),p.text);
            text(9,123,304,requirement,p.dim,10);
            return;
        }
        const int tone = config.tone ? config.tone : profile.tone;
        const char* format = config.kind==Kind::Fax ? "IOC 576 / 120 LPM" : config.kind==Kind::Selcal ? "16 tones" :
                             config.kind==Kind::Volmet ? "USB speech" : "Auto VIS";
        text(172,63,138,flat ? "Discriminator" : config.kind==Kind::Aprs ? "AFSK1200" :
             config.kind==Kind::Acars ? "MSK 2400" : tone ? to_string(tone)+" Hz audio" : format,p.text);
        std::string detail;
        switch (config.kind) {
        case Kind::Rtty:
            detail = std::string("A  ")+(config.us_tty?"USTTY":"ITA2")+"    B  5N"+(config.short_stop?"1":"1.5")+
                     "    170 Hz   "+(config.reverse?"REV":"NORM"); break;
        case Kind::Sstv: detail="Martin / Scottie / Robot / PD"; break;
        case Kind::Fax: detail=config.reverse ? "White 1500 Hz    Black 2300 Hz" : "Black 1500 Hz    White 2300 Hz"; break;
        case Kind::Beacon: detail="UTC required   /   10 s per step sequence"; break;
        case Kind::Navtex: case Kind::SitorB: case Kind::Dsc:
            detail=std::string("100 Bd   170 Hz   ")+(config.reverse?"REV":"NORM")+"   Replay only"; break;
        case Kind::MarineRtty: detail=std::string("DWD   50 Bd   450 Hz   ")+(config.reverse?"REV":"NORM"); break;
        case Kind::Selcal: detail="Classic two-pair calling tones"; break;
        case Kind::Volmet: detail="Listen only   /   M toggles audio"; break;
        case Kind::Aprs: detail="AX.25 UI   /   Bell 202 audio"; break;
        case Kind::Acars: detail="VHF ACARS   /   AM audio"; break;
        case Kind::Ais: detail="9600 baud    AIS 1 or AIS 2"; break;
        case Kind::Rs41: detail="Vaisala RS41    4800 baud"; break;
        case Kind::Pocsag: detail="Auto   512 / 1200 / 2400 bps"; break;
        case Kind::Flex: detail="1600 bps   /   2-FSK alphanumeric"; break;
        case Kind::Dmr: detail=config.slot ? "Clear voice   /   TS"+to_string(config.slot) : "First clear slot   /   B changes slot"; break;
        case Kind::Dstar: detail="Clear D-STAR voice and slow data"; break;
        case Kind::M17: detail="Clear M17 voice   /   Codec2"; break;
        case Kind::Ysf: detail="C4FM frame metadata   /   no speech"; break;
        default: detail="Differential BPSK   /   Varicode"; break;
        }
        text(9,99,304,detail,p.text);
        text(9,123,304,std::string("D Dial: ")+(config.dial ? to_string(config.dial) : "file")+
             "    U UTC: "+(state.input.start_ms ? to_string(*state.input.start_ms) : "file"),p.dim,10);
        return;
    }
    std::string status = out.finished ? "End of file" : to_string(out.progress)+"%";
    if (out.frame) status = out.frame->complete ? "Complete" : "Partial";
    if (out.reports) status=to_string(out.reports)+(out.reports==1?" report":" reports");
    if (profile.feed==hf::Feed::DataLink)
        heading(std::string(config.kind==Kind::Hfdl ? "HFDL" : "VDL2")+
                (state.input.path.extension()==".jsonl" ? " / JSON import" : " / IQ replay"),status);
    else heading(std::string(config.kind>=Kind::Navtex ? "Replay / " : "HF  /  ")+profile.label,status);
    if (out.metadata.split && !state.show_messages) {
        text(9,29,304,out.metadata.hint,p.dim,10);
        for (size_t i=0;i<multi_bands[0].channels.size();++i) {
            const auto& channel=multi_bands[0].channels[i];
            const auto& row=out.metadata.split->channel[i];
            const int y=45+int(i)*14;
            box(6,y,308,13,p.panel,2);
            text(12,y,60,label(channel.mode),row.slots?p.accent:p.dim,10,13);
            text(72,y,70,to_string(channel.dial),p.dim,10,13);
            if (row.slots) {
                text(150,y,80,to_string(row.slots)+(row.slots==1?" slot":" slots"),p.text,10,13);
                text(236,y,72,to_string(row.messages)+" msg",row.messages?p.good:p.dim,10,13);
            } else text(236,y,72,"Off",p.dim,10,13);
        }
        return;
    }
    if (out.preview) {
        const auto& view = *out.preview;
        std::copy(view.pixels.begin(),view.pixels.end(),pixels.begin());
        picture(26,104);
        text(8,133,302,view.mode+"    "+to_string(view.width)+" x "+to_string(view.rows)+
             (view.height!=view.rows ? " / "+to_string(view.height)+" rows" : ""),out.frame && !out.frame->complete ? p.mark : p.dim,10);
        return;
    }
    if (profile.audible) {
        text(9,33,301,state.muted ? "Muted   /   M to listen" : "Volume  "+to_string(state.volume),p.accent,16);
        if (!out.text.empty()) {
            auto rows=std::string_view(out.text);
            if (rows.ends_with('\n')) rows.remove_suffix(1);
            auto last=rows.rfind('\n');
            text(9,59,302,std::string(rows.substr(last==rows.npos?0:last+1)),p.good,12,50);
        } else if (!out.metadata.hint.empty()) text(9,59,302,out.metadata.hint,p.dim,12,38);
        else if (out.audio_samples) text(9,59,302,"12 kHz mono    "+to_string(out.audio_samples/12000)+" s",p.dim);
        auto note=out.status.empty() ? (config.kind==Kind::Volmet ? "Voice only. Not for flight use." :
            out.finished ? "Replay finished" : "Offline playback") : out.status;
        text(9,110,301,note,p.text,10,31);
    } else if (out.text.empty()) {
        text(10,52,300,out.status.empty() ? "Listening for synchronization..." : out.status,p.dim,14,88);
    } else {
        std::string_view rest(out.text);
        std::vector<std::string_view> lines;
        while (!rest.empty()) {
            size_t length=0;
            int width=0;
            while (length<rest.size() && rest[length]!='\n') {
                width += lv_font_get_glyph_width(&lv_font_montserrat_12,rest[length],0);
                if (width>295) break;
                ++length;
            }
            if (length<rest.size() && rest[length]!='\n') {
                const auto space=rest.substr(0,length+1).rfind(' ');
                if (space!=rest.npos && space>0) length=space;
            }
            lines.push_back(rest.substr(0,length));
            rest.remove_prefix(length+(length<rest.size() && (rest[length]=='\n' || rest[length]==' ')));
        }
        const int visible=out.metadata.hint.empty()?7:6;
        const int first=std::max(0,int(lines.size())-visible-state.scroll);
        if (visible==6) text(8,29,304,out.metadata.hint,p.dim,10);
        for (int i=first;i<std::min(first+visible,int(lines.size()));++i)
            text(8,30+(7-visible+i-first)*16,302,std::string(lines[i]),p.text);
    }
    box(0,145,320,3,p.panel);
    if (out.progress) box(0,145,out.progress*320/100,3,p.accent);
}
}
