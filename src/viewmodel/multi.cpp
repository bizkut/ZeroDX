#include "controller.hpp"
#include "core/live_multi.hpp"
#include <algorithm>
#include <mutex>
#include <thread>

namespace zdx {
using namespace std::chrono_literals;

// A session owns its receiver, pending reports and cancellation. No callbacks
// into the controller after stop, even while a slow WSPR decode drains.
struct MultiJob {
    struct Report { Channel channel; int64_t tick; Messages messages; };
    Receiver receiver;
    std::mutex mutex;
    std::vector<Report> reports;
    int64_t tick=0;
    int rate=0;
    bool done=false, slow=false;
    std::string error;
    std::jthread worker;

    MultiJob(Receiver source,unsigned mask) : receiver(std::move(source)),worker([this,mask](std::stop_token stop){
        LiveHooks hooks;
        hooks.stream=[this](int64_t t,int hz){
            std::lock_guard lock(mutex);
            tick=t; rate=hz;
        };
        hooks.decoded=[this](const Channel& ch,int64_t t,const Messages& rows){
            std::lock_guard lock(mutex);
            if (reports.size()>=32) throw std::runtime_error("Display backlog");
            reports.push_back({ch,t,rows});
        };
        std::string reason="Stream ended";
        bool too_slow=false;
        try { run_multi(receiver,mask,std::move(hooks),stop); }
        catch (const SlowSource& ex) { reason=ex.what(); too_slow=true; }
        catch (const std::exception& ex) { reason=ex.what(); }
        std::lock_guard lock(mutex);
        error=std::move(reason);
        slow=too_slow;
        done=true;
    }) {}
};

void Controller::multi_start() {
    auto& v=model.multi;
    auto request=model.controls;
    request.locked=v.selected;
    auto choices=multi_receivers(request,model.receivers);
    std::erase_if(choices,[&](const Receiver& r){
        return (r.public_directory && (!remote.error.empty() || options.no_directory || Clock::now()-refreshed>=30s)) ||
               std::ranges::find(attempted,r.id)!=attempted.end();
    });
    v.pending=false;
    dirty=true;
    if (choices.empty()) {
        if (attempted.empty()) {
            if (!v.selected.empty()) v.status="Selected receiver unavailable";
            else v.status=remote.error.empty()?"No available wideband HF receiver":"Airspy offline; no saved wideband source";
        }
        return;
    }
    auto& rx=choices.front();
    attempted.push_back(rx.id);
    v.name=std::string(label(rx.source))+"  "+(rx.public_directory?rx.host:rx.name);
    multi_job=std::make_shared<MultiJob>(std::move(rx),v.mask);
    v.status.clear(); v.running=true;
    v.tick=v.rate=v.row=0;
    v.activity={};
    v.channel=0;
    while (!(v.mask&(1u<<v.channel))) ++v.channel;
}

void Controller::multi_tick() {
    auto& v=model.multi;
    if (v.pending && !fetching.valid() && !enumerating.valid()) multi_start();
    if (!multi_job) return;
    auto& job=*multi_job;
    std::vector<MultiJob::Report> reports;
    bool done, slow;
    {
        std::lock_guard lock(job.mutex);
        done=job.done;
        slow=job.slow;
        if (!done && job.tick==v.tick && job.reports.empty()) return;
        v.tick=job.tick; v.rate=job.rate;
        reports.swap(job.reports);
    }
    dirty=true;
    for (auto& report:reports) {
        if (v.stopping) break;
        const auto& ch=report.channel;
        const int i=int(std::ranges::find(channels20,ch.mode,&Channel::mode)-channels20.begin());
        auto& a=v.activity[i];
        ++a.slots;
        a.messages+=report.messages.size();
        if (report.messages.empty()) continue;
        store.log({job.receiver,ch.dial,"Multi"},ch.mode,report.tick,report.messages);
        for (auto& msg:report.messages) {
            if (v.reading && i==v.channel && v.row) v.row=std::min(63,v.row+1);
            a.recent.push_front(std::move(msg));
            if (a.recent.size()>64) a.recent.pop_back();
        }
    }
    if (!done) return;
    // Automatic moves on after a failed connection or a receiver too slow to
    // keep up; a chosen receiver never silently switches.
    const bool retry=!v.stopping && (!v.rate || slow) && v.selected.empty() && attempted.size()<3;
    v.status=v.stopping?"Stopped":job.error;
    multi_job.reset();
    v.running=v.reading=v.stopping=false;
    if (retry) { v.pending=true; refresh(true); }
}

void Controller::multi_key(int c) {
    auto& v=model.multi;
    if (v.stopping) return;
    if (v.picking) {
        if (c>='a' && c<='d') {
            unsigned mask=v.mask^(1u<<(c-'a'));
            if (!mask) { notify("Keep at least one channel"); return; }
            v.mask=mask; model.hint.clear();
        }
        if (c==27 || c==13) v.picking=false;
        return;
    }
    if (v.pending) {
        if (c==27 || c=='k') { v.pending=false; v.status="Cancelled"; }
        return;
    }
    int delta=c=='f'||c==1001?-1:c=='x'||c==1002?1:0;
    if (v.running) {
        if (c=='k' || (c==27 && !v.reading)) {
            v.stopping=true; multi_job->worker.request_stop(); return;
        }
        if (c==13 || c==' ' || c==27) { v.reading=!v.reading; v.row=0; return; }
        if (delta && v.reading) {
            const int last=std::max(0,int(v.activity[v.channel].recent.size())-1);
            v.row=std::clamp(v.row-delta,0,last);
        } else if (delta || c=='c') {
            do { v.channel=(v.channel+(delta<0?3:1))%4; } while (!(v.mask&(1u<<v.channel)));
            v.row=0;
        }
        return;
    }
    if (c==27 || c=='k') { open(Page::Home); return; }
    if (c=='b') v.picking=true;
    if (c=='u') { v.status.clear(); refresh(true); }
    if (delta) {
        auto req=model.controls; req.locked.clear();
        auto choices=multi_receivers(req,model.receivers);
        auto it=std::ranges::find(choices,v.selected,&Receiver::id);
        const int n=int(choices.size())+1;
        int next=(int(it-choices.begin())+delta+n)%n;
        v.selected=next==n-1?"":choices[next].id;
        v.status.clear();
    }
    if (c==13) {
        attempted.clear(); v.pending=true; v.status.clear();
        if (Clock::now()-refreshed>=15s) refresh(true);
    }
}
}
