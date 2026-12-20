#include "core/search.hpp"
#include "core/session.hpp"
#include <stdexcept>
using namespace zdx;
using namespace std::chrono_literals;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
int main() {
    Search s;
    const Search::Time now{};
    Receiver a, b;
    a.id = "a"; b.id = "b";
    const std::vector<Candidate> list{{a,14074000},{b,14074000},{a,7074000},{b,7074000}};
    check(s.begin({}, {}, now)==Action::Stop && s.status==Status::Failed, "empty directory");
    s.begin({}, list, now);
    auto old = s.generation;
    s.stream(old,false,true);
    check(s.status==Status::Signal, "peak is not confirmation");
    s.decoded(old,false,now+15s);
    s.stream(old,true,false);
    check(s.windows==0 && s.status==Status::Streaming, "gap");
    check(s.decoded(old,false,now+30s)==Action::None, "after gap wait for two slots");
    check(s.decoded(old,false,now+45s)==Action::Start, "next receiver");
    s.decoded(old,true,now+46s);
    check(s.status==Status::Connecting, "stale decode");
    s.stream(s.generation,false,true);
    s.decoded(s.generation,true,now+60s);
    check(s.status==Status::Confirmed && s.update(now+500s)==Action::None, "must stay on confirmed stream");
    s.cancel();
    s.decoded(s.generation-1,true,now+501s);
    check(!s.active(), "late callback reopened cancelled stream");
    s.begin({},list,now);
    s.failed(s.generation,"busy",now+1s);
    check(s.failed(s.generation,"unreachable",now+2s)==Action::Stop, "cooldown applies across bands");
    s.begin({},list,now);
    s.stream(s.generation,false,false);
    s.decoded(s.generation,false,now+15s);
    s.decoded(s.generation,false,now+30s);
    s.stream(s.generation,false,false);
    s.decoded(s.generation,false,now+45s);
    s.decoded(s.generation,false,now+60s);
    s.stream(s.generation,false,false);
    s.decoded(s.generation,false,now+75s);
    s.decoded(s.generation,false,now+90s);
    check(s.status==Status::Quiet && s.attempts==3, "bounded quiet search");
    s.begin({},list,now);
    check(s.update(now+180s)==Action::Stop, "search timeout");
    Request fixed;
    fixed.locked = a.id; fixed.dial = list[0].dial;
    s.begin(fixed,{list.front()},now);
    check(s.next(now)==Action::None, "locked NEXT");
    check(s.failed(s.generation,"disconnect",now)==Action::Start && s.current()->receiver.id==a.id, "locked reconnect");
    check(s.failed(s.generation,"disconnect",now)==Action::Stop, "bounded reconnect");
    // Locked on a receiver that streamed: after the immediate retry, it keeps
    // reconnecting with growing waits, the same generation never restarting early.
    s.begin(fixed,{list.front()},now);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,"drop",now+1s)==Action::Start, "first locked drop reconnects at once");
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,"drop",now+2s)==Action::None && s.status==Status::Connecting && s.active(),
          "locked drop gave up instead of waiting to reconnect");
    check(s.update(now+6s)==Action::None && s.update(now+7s)==Action::Start && s.current()->receiver.id==a.id,
          "reconnect not after 5 s on the same receiver");
    check(s.failed(s.generation,"refused",now+8s)==Action::None && s.update(now+17s)==Action::None &&
          s.update(now+18s)==Action::Start, "second wait is not 10 s");
    // Then 20, 40, and 60 s from there on.
    auto at = now + 18s;
    for (int wait : {20, 40, 60, 60}) {
        check(s.failed(s.generation,"refused",at)==Action::None && s.update(at+std::chrono::seconds(wait-1))==Action::None &&
              s.update(at+std::chrono::seconds(wait))==Action::Start, "reconnect waits are not 20, 40, 60, 60 s");
        at += std::chrono::seconds(wait);
    }
    s.failed(s.generation,"refused",at);
    s.cancel();
    check(s.update(at+600s)==Action::None && !s.active(), "K did not end reconnecting");
    // A receiver whose owner refuses apps (cut after it streamed) is not retried.
    s.begin(fixed,{list.front()},now);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,std::string(zdx::owner_refused)+" (owner setting)",now+10s)==Action::Stop &&
          s.status==Status::Failed && !s.active(), "reconnected to a receiver that refuses apps");
    // Unlocked, a refusal moves on: to the next receiver, or back to one tried
    // earlier when the refusing one was the last.
    const std::string refusal = std::string(zdx::owner_refused) + " (owner setting)";
    s.begin({},{list[0],list[1]},now);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,refusal,now+10s)==Action::Start && s.current()->receiver.id==b.id &&
          s.status==Status::Connecting, "unlocked search did not move on from a refusing receiver");
    s.begin({},{list[0],list[1]},now);
    s.next(now+1s);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,refusal,now+10s)==Action::Start && s.current()->receiver.id==a.id,
          "unlocked search ended on a refusing last receiver instead of going back");
    s.begin({},{list[0],list[2]},now);
    check(s.failed(s.generation,refusal,now+1s)==Action::Stop && s.status==Status::Failed,
          "a refusal moved on to the same receiver on another band");
    // With the budget spent, a refusal goes back to a receiver already tried,
    // never on to an untried one; with none tried before, the search ends.
    Receiver c;
    c.id = "c";
    s.begin({},{list[0],list[1],{c,14074000}},now);
    s.next(now+1s);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,refusal,now+170s)==Action::Start && s.current()->receiver.id==a.id,
          "a refusal after the time budget started an untried receiver");
    s.begin({},{list[1],{c,14074000}},now);
    check(s.failed(s.generation,refusal,now+170s)==Action::Stop && s.status==Status::Failed,
          "a refusal after the time budget started an untried receiver instead of ending");
    // A published limit counts from the first connection: reconnects never extend it.
    auto limited = a;
    limited.session_seconds = 60;
    s.begin(fixed,{{limited,list[0].dial}},now);
    s.stream(s.generation,false,false);
    s.failed(s.generation,"drop",now+10s);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,"drop",now+20s)==Action::None, "drop inside the limit did not wait to reconnect");
    check(s.update(now+60s)==Action::Stop && s.status==Status::Failed, "reconnecting outlived the session limit");
    s.begin(fixed,{{limited,list[0].dial}},now);
    s.stream(s.generation,false,false);
    s.failed(s.generation,"drop",now+10s);
    s.stream(s.generation,false,false);
    check(s.failed(s.generation,"drop",now+61s)==Action::Stop, "drop after the limit reconnected");
    s.begin(fixed,{list.front()},now);
    s.lock(false);
    s.alternatives({list.front(),list[1]});
    check(s.next(now)==Action::Start && s.current()->receiver.id==b.id, "unlock restores other receivers");
    auto public_rx = a;
    public_rx.public_directory = true;
    public_rx.source = Source::Spy;
    s.begin({},{{public_rx,14074000},list[1]},now);
    public_rx.high = 14074500;
    check(s.recheck({public_rx},now)==Action::Start && s.current()->receiver.id==b.id, "stale tuning permission");
    s.begin({},{{public_rx,7074000}},now);
    check(s.recheck({},now)==Action::Stop, "expired availability");
    a.session_seconds = 10;
    s.begin({},{{a,14074000},{a,7074000},list[1]},now);
    s.stream(s.generation,false,false);
    check(s.update(now+10s)==Action::Start && s.current()->receiver.id==b.id, "expired receiver");
}
