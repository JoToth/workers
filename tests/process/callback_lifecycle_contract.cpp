#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/process_pool_domain_lifecycle.hpp>
#include <array>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

using namespace Workers::process;
using namespace Workers::runtime;
using Workers::Queue::Message;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
struct Fixture {
    DomainTree tree;
    DomainHandle sender = tree.create_child(tree.root()).value();
    DomainHandle target = tree.create_child(tree.root()).value();
    WorkerHandle worker = tree.attach_worker(sender).value();
    WorkerHandle broker = tree.attach_worker(target).value();
    std::vector<MessageRoute> routes{{sender,target}};
};
ProcessSpec spec() {
    ProcessSpec s; s.legacy_request_reply = true;
    s.executable = std::filesystem::canonical("/proc/self/exe");
    s.arguments = {"child"};
    s.startup_timeout = 3s; s.request_timeout = 3s; s.shutdown_timeout = 1s;
    return s;
}
int child() {
    LegacyRequestReplyPeer ch;
    if (!ch.start(ChildMode::basic, Clock::now()+3s)) return 1;
    for (;;) {
        auto e = ch.receive(Clock::now()+10s);
        if (!e.status) return 2;
        if (e.kind == ChildEventKind::shutdown) return 0;
        if (e.kind != ChildEventKind::request) return 3;
        if (!e.payload.empty() && e.payload.front()==std::byte{0xcc}) return 27;
        if (!ch.reply(e.id, {std::byte{1}, std::byte{1}, std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{42}}, Clock::now()+3s)) return 4;
    }
}
// Launch outside the callback's thread; on RED always release the callback
// before joining the other operation. Never leave a blocked future in scope.
template<class Deliver, class Probe>
void require_progress(Deliver deliver, Probe probe, const char* reason) {
    std::promise<void> entered, release, probe_entered;
    auto ready=entered.get_future(), gate=release.get_future(), started=probe_entered.get_future();
    auto delivery=std::async(std::launch::async,[&]{return deliver([&]{entered.set_value(); gate.wait();});});
    if (ready.wait_for(4s)!=std::future_status::ready) {release.set_value(); (void)delivery.get(); throw std::runtime_error("callback did not enter");}
    auto check=std::async(std::launch::async,[&]{probe_entered.set_value(); return probe();});
    started.wait();
    const bool progressed=check.wait_for(600ms)==std::future_status::ready;
    release.set_value();
    const bool delivered=delivery.get(), observed=check.get();
    require(delivered && observed && progressed, reason);
}
template<class Deliver, class Retire>
void require_drain(Deliver deliver, Retire retire, bool exceptional=false) {
    std::promise<void> entered, release, retire_entered;
    auto ready=entered.get_future(), gate=release.get_future(), started=retire_entered.get_future();
    auto delivery=std::async(std::launch::async,[&]{
        try {return deliver([&]{entered.set_value(); gate.wait(); if(exceptional) throw std::runtime_error("callback exception");});}
        catch(const std::runtime_error& e){return exceptional && std::string_view(e.what())=="callback exception";}
    });
    if (ready.wait_for(4s)!=std::future_status::ready) {release.set_value(); (void)delivery.get(); throw std::runtime_error("callback did not enter");}
    auto stop=std::async(std::launch::async,[&]{retire_entered.set_value(); return retire();});
    started.wait();
    const bool early=stop.wait_for(250ms)==std::future_status::ready;
    release.set_value();
    const bool delivered=delivery.get(), retired=stop.get();
    require(!early && delivered && retired,"retirement did not drain callback");
}
void direct() {
    Fixture f; ProcessWorker worker(spec()); require(bool(worker.start()),"direct startup");
    ProcessMessageAdmission adapter(f.tree,worker,{f.sender,f.worker},1,f.routes);
    auto deliver=[&](auto fn){return adapter.request_and_deliver(f.target,"direct",{},[&](const auto&,const auto& m){require(m.body==std::vector<std::uint8_t>{42},"payload"); fn();});};
    require_progress(deliver,[&]{return worker.start().code==ErrorCode::invalid_configuration;},"direct lifecycle mutex blocked once-only start rejection");
    require(deliver([&]{require(worker.shutdown().code==ErrorCode::invalid_configuration,"direct reentrant shutdown"); require(deliver([]{}),"direct nested delivery");}),"direct outer delivery");
    require_drain(deliver,[&]{return bool(worker.shutdown());},true);
    require(!deliver([]{}),"direct callback admitted after shutdown");
}
void pool() {
    Fixture f; ProcessPool pool({spec()}); require(bool(pool.start()),"pool startup");
    auto handle=pool.slot_handle(0).value(); ProcessPoolMessageAdmission adapter(f.tree,pool,0,{f.sender,f.worker},1,f.routes);
    auto deliver=[&](auto fn){return adapter.request_and_deliver(f.target,"pool",{},[&](const auto&,const auto&){fn();});};
    require_progress(deliver,[&]{auto current=pool.slot_handle(0); return current && current->generation==handle.generation && current->slot_index==handle.slot_index && pool.is_current(handle) && !pool.unexpected_exit(handle);},"pool lifecycle mutex blocked read-only queries");
    require(deliver([&]{require(pool.shutdown().code==ErrorCode::invalid_configuration,"pool reentrant shutdown"); require(pool.supervise_once().code==ErrorCode::invalid_configuration,"pool reentrant supervision"); require(deliver([]{}),"pool nested delivery");}),"pool outer delivery");
    require_drain(deliver,[&]{return bool(pool.supervise_once());});
    require_drain(deliver,[&]{return bool(pool.shutdown());},true);
    require(!pool.is_current(handle) && !deliver([]{}),"pool callback admitted after shutdown");
}
void cross_tree() {
    Fixture first, second;
    ProcessWorker worker(spec()); require(bool(worker.start()),"cross-tree direct startup");
    ProcessMessageAdmission a(first.tree,worker,{first.sender,first.worker},1,first.routes);
    ProcessMessageAdmission b(second.tree,worker,{second.sender,second.worker},1,second.routes);
    auto deliver=[&](auto fn){return a.request_and_deliver(first.target,"first",{},[&](const auto&,const auto&){fn();});};
    require_drain(deliver,[&]{return b.request_and_deliver(second.target,"second",{},[](const auto&,const auto&){});});
    require(bool(worker.shutdown()),"cross-tree direct shutdown");
    ProcessPool pool({spec()}); require(bool(pool.start()),"cross-tree pool startup");
    ProcessPoolMessageAdmission c(first.tree,pool,0,{first.sender,first.worker},1,first.routes);
    ProcessPoolMessageAdmission d(second.tree,pool,0,{second.sender,second.worker},1,second.routes);
    auto pool_delivery=[&](auto fn){return c.request_and_deliver(first.target,"first",{},[&](const auto&,const auto&){fn();});};
    require_drain(pool_delivery,[&]{return d.request_and_deliver(second.target,"second",{},[](const auto&,const auto&){});});
    require(bool(pool.shutdown()),"cross-tree pool shutdown");
}
void replacement() {
    Fixture f; ProcessPool pool({spec()}); require(bool(pool.start()),"replacement startup");
    auto handle=pool.slot_handle(0).value(); ProcessPoolMessageAdmission adapter(f.tree,pool,0,{f.sender,f.worker},1,f.routes);
    auto deliver=[&](auto fn){return adapter.request_and_deliver(f.target,"pool",{},[&](const auto&,const auto&){
        constexpr std::array crash{std::byte{0xcc}};
        require(!adapter.request_and_deliver(f.target,"exit",crash,[](const auto&,const auto&){}),"exit request unexpectedly delivered");
        auto result=pool.unexpected_exit(handle);
        const auto deadline=Clock::now()+2s;
        while (!result && Clock::now()<deadline) {
            std::this_thread::sleep_for(1ms);
            result=pool.unexpected_exit(handle);
        }
        require(result && result->exit_code==27,"actual exit not observed");
        fn();
    });};
    require_drain(deliver,[&]{return bool(pool.supervise_once());});
    require(!pool.is_current(handle),"replacement reused stale generation");
    require(!adapter.request_and_deliver(f.target,"stale",{},[](const auto&,const auto&){}),"stale adapter delivered");
    ProcessPoolMessageAdmission fresh(f.tree,pool,0,{f.sender,f.worker},1,f.routes);
    require(fresh.request_and_deliver(f.target,"fresh",{},[](const auto&,const auto&){}),"fresh adapter denied");
    require(bool(pool.shutdown()),"replacement shutdown");
}
void managed() {
    Fixture f; Supervisor logical; auto monitor_worker=logical.attach_worker(logical.root()).value();
    ProcessPool pool({spec()}); ProcessPoolAdmission admission(f.tree,f.sender,f.worker,pool);
    ProcessPoolSupervisor monitor(logical,monitor_worker,pool,10ms);
    ProcessPoolDomainLifecycle lifecycle(f.tree,f.sender,admission,monitor,pool);
    require(bool(lifecycle.start()),"managed startup");
    const auto handle=pool.slot_handle(0).value();
    ProcessPoolMessageAdmission adapter(f.tree,pool,0,{f.sender,f.worker},1,f.routes);
    auto deliver=[&](auto fn){return adapter.request_and_deliver(f.target,"managed",{},[&](const auto&,const auto&){fn();});};
    require(deliver([&]{require(lifecycle.stop_subtree().code==ErrorCode::invalid_configuration,"managed reentrant shutdown"); require(f.tree.is_live(f.sender) && pool.is_current(handle),"managed reentrant mutation");}),"managed outer delivery");
    require_drain(deliver,[&]{return bool(lifecycle.stop_subtree());});
    require(!pool.is_current(handle) && !f.tree.is_live(f.sender) && f.tree.is_live(f.target) && !lifecycle.start(),"managed teardown state");
}

void tree() {
    Fixture f; MessageAdmission admission(f.tree,f.routes); MessageAdmissionQueue queue(f.tree,f.routes);
    auto deliver=[&](auto fn){return admission.deliver(f.sender,f.worker,f.target,Message{"tree",{}},[&](const auto&){fn();});};
    require_progress(deliver,[&]{return queue.enqueue(f.sender,f.worker,f.target,Message{"queue",{}});},"tree dispatch mutex blocked independent queue insertion");
    require(deliver([&]{require(!f.tree.revoke_capability(f.sender,Capability::message_send),"tree reentrant revocation"); require(!f.tree.stop_subtree(f.sender),"tree reentrant teardown"); require(deliver([]{}),"tree nested delivery");}),"tree outer delivery");
    require_drain(deliver,[&]{return f.tree.revoke_capability(f.sender,Capability::message_send);},true);
    require(!deliver([]{}) && queue.try_dispatch([](const auto&,const auto&){})==QueueDispatchResult::rejected,"tree policy not revalidated");
}
void broker_and_queue() {
    Fixture f; MessageAdmission admission(f.tree,f.routes); MessageAdmissionQueue queue(f.tree,f.routes);
    auto broker=[&](auto fn){return admission.deliver_on_behalf_of(f.sender,f.worker,f.target,f.broker,f.target,Message{"broker",{}},[&](const auto&){fn();});};
    require_progress(broker,[&]{return queue.enqueue(f.sender,f.worker,f.target,Message{"queue",{}});},"broker retained recursive tree lock");
    auto queued=[&](auto fn){return queue.try_dispatch([&](const auto&,const auto&){fn();})==QueueDispatchResult::delivered;};
    require_progress(queued,[&]{return queue.enqueue(f.sender,f.worker,f.target,Message{"next",{}});},"queue callback retained tree lock");
    require_drain(queued,[&]{return f.tree.stop_subtree(f.sender);},true);
    require(queue.try_dispatch([](const auto&,const auto&){})==QueueDispatchResult::empty,"exceptional queued item not consumed");
}
}
int main(int argc,char** argv) {
    if(argc==2 && std::string_view(argv[1])=="child")return child();
    int failures=0;
    for(auto [name,fn]:std::array<std::pair<const char*,void(*)()>,7>{{{"direct callback reservation and shutdown drain",direct},{"pool callback reservation and lifecycle drain",pool},{"tree callback reservation and revocation drain",tree},{"broker and queued callback reservation and teardown drain",broker_and_queue},{"cross-tree session and pool callback serialization",cross_tree},{"pool replacement drains callback and invalidates generation",replacement},{"managed subtree lifecycle drains callback and refuses reentrancy",managed}}}) {
        try {fn();std::cout<<"PASS: "<<name<<'\n';}
        catch(const std::exception& e){++failures;std::cerr<<"FAIL: "<<name<<": "<<e.what()<<'\n';}
    }
    return failures?1:0;
}
