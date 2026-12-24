#pragma once
#include "model.hpp"
#include "core/listen_bands.hpp"
#include <array>

namespace zdx {
struct SoftKey { const char* caption; int key; };
using SoftKeys = std::array<SoftKey,5>;

// The label and the shortcut are one contract. A blank position never shifts
// its neighbors. Editors use the number row for literal input instead.
inline SoftKeys softkeys(const Model& m) {
    if (m.dx.field != Field::None) return {};
    constexpr SoftKey back{"Back",27}, prev{"Prev",'f'}, next{"Next",'x'}, map{"Map",'g'}, log{"Log",'j'};
    constexpr SoftKey audio{"Audio",'m'}, save{"Save",'r'}, dial{"Dial",'d'}, hunt{"Hunt",'y'};
    constexpr SoftKey sources{"Source",'s'}, files{"Files",'p'}, setup{"Setup",'o'};
    const auto& s = m.search;
    const bool replay = s.current() && s.current()->receiver.source == Source::Replay;
    switch (m.page) {
    case Page::Home: return {{{"Mode",'v'}, {"Band",'c'}, sources, files, setup}};
    case Page::Modes: return {{prev, next, {}, {"Use",13}, back}};
    case Page::Radio: case Page::Decode:
        if (m.waiting || s.status == Status::Connecting)
            return {{sources, {"Next",'n'}, dial, {"Stop",'k'}, back}};
        if (!s.active() && s.status != Status::Finished)
            return {{{"Retry",13},sources,dial,files,back}};
        if (m.page == Page::Decode) return {{{"Scope",' '},prev,next,map,save}};
        if (replay) return {{{"Read",' '},audio,{"Rewind",'['},{"Live",'0'},save}};
        return {{{"Read",' '},{"Next",'n'},m.dx.hunter.active()?hunt:SoftKey{s.request.locked.empty()?"Lock":"Free",'l'},audio,save}};
    case Page::Receivers: return {{{"Use",13},{"Country",'w'},{"Add",'e'},{"Fav",'v'},{"Auto",'a'}}};
    case Page::Country: return {{prev, next, {}, {"Use",13}, back}};
    case Page::Files:
        if (m.confirm_delete) return {{{},{},{},{"Delete",13},{"Cancel",27}}};
        // Enter opens; Del or Backspace also starts deletion.
        return {{prev,next,m.files.empty()?SoftKey{}:SoftKey{"Delete",8},{"Lab",'v'},back}};
    case Page::Signal: return {{{"Check",'v'},{"Theme",'t'},{},m.can_switch_signal()?SoftKey{"Switch",13}:SoftKey{},back}};
    case Page::Listen: {
        const auto& v=m.listen;
        if (v.panel==ListenView::Panel::Dial) return {};
        if (v.panel==ListenView::Panel::Bands)
            return {{prev,next,scan_kind(listen_bands()[v.row])!=ScanKind::None
                     ?SoftKey{"Scan",'n'}:SoftKey{"Page",'c'},{"Use",13},back}};
        if (v.panel==ListenView::Panel::Beacon) return {{{"Check",'i'},{},{},{},back}};
        if (v.panel==ListenView::Panel::Airport) {
            if (v.air.typing) return {};
            return {{prev,next,{"Search",'a'},v.air.current()?SoftKey{"Listen",13}:SoftKey{"Open",13},back}};
        }
        if (v.panel==ListenView::Panel::Scan) {
            const SoftKey use=v.scan.hits.empty()?SoftKey{}:SoftKey{"Listen",13};
            if (v.scan.active()) return {{prev,next,v.scan.holding>=0?SoftKey{"Skip",' '}:SoftKey{},use,{"Stop",'k'}}};
            return {{prev,next,{"Rescan",'n'},use,back}};
        }
        if (v.panel==ListenView::Panel::Memory) return {{prev,next,save,{"Load",13},back}};
        if (v.playing_file()) return {{audio,{"Rewind",'['},{"Fwd",']'},{"Again",13},back}};
        if (v.receiving()) {
            const bool found=!v.label.empty() || (v.scan.band==v.preset.band && !v.scan.hits.empty());
            const SoftKey third=found?SoftKey{"Next",'n'}:v.preset.tuning.demod==Demod::NFM?
                SoftKey{v.squelch?"Sq off":"Sq on",'l'}:SoftKey{"Step",'e'};
            return {{{"Down",'z'},{"Up",'c'},third,audio,{"Stop",'k'}}};
        }
        return {{{"Mode",'v'},{"Band",'b'},sources,{"Start",13},back}};
    }
    case Page::Multi: {
        const auto& live=m.multi;
        if (live.picking) return {{prev,next,{"Toggle",13},{},{"Done",27}}};
        if (live.stopping) return {{{"Theme",'t'},{},{},{},{}}};
        if (live.pending) return {{{"Theme",'t'},{},{},{},{"Cancel",27}}};
        if (live.reading) return {{{"Older",'f'},{"Newer",'x'},{"Mode",'c'},{"Theme",'t'},back}};
        if (live.running) return {{prev,next,{"Read",13},{"Theme",'t'},{"Stop",'k'}}};
        return {{{"Source",'x'},{"Modes",'b'},{"Band",'c'},{"Start",13},back}};
    }
    case Page::Lab: {
        if (m.lab.edit!=Lab::Edit::None) return {};
        if (m.lab.choosing_channels) return {{{"FT8",'a'},{"JS8",'b'},{"FT4",'c'},{"WSPR",'d'},{"Done",27}}};
        const auto kind=m.lab.input.config.kind;
        if (m.lab.viewing) {
            if (m.lab.output.metadata.split) {
                if (m.lab.show_messages) return {{{"Up",'f'},{"Down",'x'},{"Theme",'t'},{"Stats",'g'},back}};
                return {{{"Theme",'t'},{},{},m.lab.output.reports?SoftKey{"Text",'g'}:SoftKey{},back}};
            }
            if (m.lab.map) return {{prev,next,{"Theme",'t'},{"Text",'g'},back}};
            if (hf::audible(kind)) return {{audio,{"Vol -",'-'},{"Vol +",'+'},{"Theme",'t'},back}};
            if (!m.lab.output.fixes.empty()) return {{{"Up",'f'},{"Down",'x'},{"Theme",'t'},map,back}};
            if (m.lab.output.frame) return {{{"Save",'r'},{"Theme",'t'},{},{},back}};
            return {{{"Up",'f'},{"Down",'x'},{"Theme",'t'},{},back}};
        }
        if (hf::uses_iq(kind)) {
            if (m.lab.input.path.extension()==".jsonl") return {{{"Read",13},{},{"Mode",'c'},{},back}};
            return {{{"Rate",'i'},{"Center",'d'},{"Mode",'c'},{"Run",13},back}};
        }
        if (kind==hf::Kind::Dmr) return {{{"Mode",'c'},dial,{"Slot",'b'},{"Run",13},back}};
        const SoftKey adjust = m.lab.profile().tone ? SoftKey{"Tone",'f'} : dial;
        const SoftKey option = hf::reversible(kind) ? SoftKey{"Rev",'v'} :
                               !m.lab.profile().tone || kind==hf::Kind::Beacon ? SoftKey{"UTC",'u'} : dial;
        return {{{"Mode",'c'},adjust,option,{"Run",13},back}};
    }
    case Page::Settings:
        if (m.selected==about_row) return {{prev,next,{},{"Open",13},back}};
        return {{prev,next,{"Less",'z'},{"More",'c'},back}};
    case Page::About: return {{{"Theme",'t'},{},{},{},back}};
    case Page::Help: return {{log,{"Info",'i'},hunt,setup,back}};
    case Page::Detail:
        if (m.selected < int(m.rows.size()) && !m.rows[size_t(m.selected)].fields.empty())
            return {{{"Up",'f'},{"Down",'x'},{"Newer",'z'},{"Older",'c'},back}};
        [[fallthrough]];
    case Page::Map: return {{log,{"Info",'i'},hunt,audio,back}};
    case Page::Journal: return {{{"Find",'/'},{"Band",'b'},{"Mode",'m'},{"RX",'v'},{"All",'a'}}};
    case Page::Sites: return {{prev,next,log,hunt,back}};
    case Page::Report: return {{prev,next,map,{"Info",'i'},back}};
    case Page::Atlas: return {{log,{"Info",'i'},hunt,{"Theme",'t'},back}};
    case Page::Lookup: return {{{"Query",13},{"Region",'b'},next,{"Data",'v'},back}};
    case Page::Catalogs: return {{prev,next,log,hunt,back}};
    case Page::Hunt: return {{{"Band",'c'},m.dx.hunter.active() ? SoftKey{"Alerts",'a'} : SoftKey{"Toggle",' '},
                               {"Watch",'w'},{"New",'v'},{m.dx.hunter.active()?"Stop":"Start",13}}};
    case Page::Alerts: return {{prev,next,log,{"Info",'i'},back}};
    case Page::Dial: case Page::Host: return {};
    }
    return {};
}
}
