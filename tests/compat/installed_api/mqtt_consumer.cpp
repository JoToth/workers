// Installed-package MQTT contract: public headers and Workers::Workers only.
// Real broker transport is supplied by the existing disposable loopback harness.
#include <Workers/multinode/connectors.hpp>
#include <Workers/multinode/registry.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unistd.h>

using namespace Workers::Multinode;
using namespace std::chrono_literals;
static_assert(WORKERS_ENABLE_MULTINODE == 1 && WORKERS_ENABLE_TCP == 1 && WORKERS_ENABLE_MQTT == 1,
              "MQTT-enabled installed target must export the feature macros");
namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
template<class Pointer> void verify_symbol(Pointer fn, const char* expected) {
    Dl_info info{};
    std::error_code ec;
    require(expected && *expected && dladdr(reinterpret_cast<const void*>(fn), &info) &&
            info.dli_fname && std::filesystem::equivalent(info.dli_fname, expected, ec) && !ec,
            "MQTT factory symbol did not resolve to the exact installed Workers library");
}
void verify_symbols(const char* expected) {
    using T = Workers::ThreadOptions;
    using P = Workers::PoolHandle;
    using O = MqttOptions;
    using S = MqttSecurityOptions;
    verify_symbol(static_cast<ConnectorPtr(*)(const O&) noexcept>(&make_mqtt), expected);
    verify_symbol(static_cast<ConnectorPtr(*)(const O&,const T&) noexcept>(&make_mqtt), expected);
    verify_symbol(static_cast<ConnectorPtr(*)(const O&,const T&,const P&) noexcept>(&make_mqtt), expected);
    verify_symbol(static_cast<ConnectorPtr(*)(const O&,const S&) noexcept>(&make_mqtt), expected);
    verify_symbol(static_cast<ConnectorPtr(*)(const O&,const S&,const T&) noexcept>(&make_mqtt), expected);
    verify_symbol(static_cast<ConnectorPtr(*)(const O&,const S&,const T&,const P&) noexcept>(&make_mqtt), expected);
}
void factory(const char* expected) {
    verify_symbols(expected);
    MqttOptions opt{.id="installed-mqtt-factory", .broker_uri="mqtt://127.0.0.1:1883", .client_id="factory", .subscribe_topics={}};
    // Factory construction does not connect to a broker.
    auto direct=make_mqtt(opt);
    require(direct && direct->id()==opt.id,"direct MQTT factory missing");
    Registry registry;
    register_builtin_connectors(registry);
    require(registry.has("mqtt"),"MQTT registry entry missing");
    auto registered=registry.create("mqtt",opt);
    require(registered && registered->id()==opt.id,"registry MQTT factory missing");
    auto invalid=opt; invalid.qos=3;
    require(!make_mqtt(invalid) && !registry.create("mqtt",invalid),"invalid QoS accepted");
    invalid=opt; invalid.broker_uri="mqtt://";
    require(!make_mqtt(invalid),"invalid URI accepted");
    invalid=opt; invalid.broker_uri="mqtts://localhost:8883";
    require(!make_mqtt(invalid),"TLS without trust material accepted");
    std::cout << "PASS: installed MQTT factory API and six exact library symbols\n";
}
void roundtrip(int argc, char** argv) {
    const std::string_view mode=argv[2];
    const bool tls=mode=="tls";
    require((mode=="plain" && argc==4) || (tls && argc==5),"invalid broker harness mode");
    verify_symbols(std::getenv("WORKERS_MQTT_EXPECTED_LIBRARY"));
    const std::string uri=argv[1];
    require(uri.starts_with(tls ? "mqtts://localhost:" : "mqtt://127.0.0.1:"),"non-loopback test URI refused");
    MqttSecurityOptions security;
    if (tls) security={.username="workers-test",.password="workers-test-password",.ca_file=argv[4],.ca_path={},.certificate_file={},.private_key_file={}};
    const std::string client_prefix="wmq"+std::to_string(getpid());
    const std::string prefix="workers/installed/"+std::to_string(getpid());
    const std::string topic=prefix+"/payload";
    const std::vector<std::uint8_t> bytes{0,1,255,0,42};
    // Callback state outlives both connector objects, including exception unwinding.
    std::atomic<bool> binary{false}, empty{false}, unexpected{false};
    MqttOptions rx{.id="receiver",.broker_uri=uri,.client_id=client_prefix+"rx",.subscribe_topics={topic},.qos=1};
    MqttOptions tx{.id="sender",.broker_uri=uri,.client_id=client_prefix+"tx",.subscribe_topics={},.qos=1};
    Registry registry;
    register_builtin_connectors(registry);
    auto receiver=tls ? make_mqtt(rx,security) : registry.create("mqtt",rx);
    auto sender=tls ? make_mqtt(tx,security) : make_mqtt(tx);
    require(receiver && sender,"installed MQTT connector creation failed");
    receiver->start([&](const Workers::Queue::Message& msg) {
        if (msg.topic!=topic) unexpected=true;
        else if (msg.body==bytes) binary=true;
        else if (msg.body.empty()) empty=true;
        else unexpected=true;
    });
    sender->start({});
    const auto deadline=std::chrono::steady_clock::now()+12s;
    while ((!binary.load() || !empty.load()) && !unexpected.load() && std::chrono::steady_clock::now()<deadline) {
        // start() is not a broker/subscription readiness guarantee. Retry a bounded
        // number of small payloads until the actual receiver observes both.
        if (!binary.load()) sender->publish({topic,bytes});
        if (!empty.load()) sender->publish({topic,{}});
        std::this_thread::sleep_for(150ms);
    }
    sender->stop(); receiver->stop();
    require(binary.load() && empty.load() && !unexpected.load(),"actual binary/empty MQTT delivery not observed");
    bool refused=false;
    try { sender->publish({topic,bytes}); }
    catch (const std::runtime_error&) { refused=true; }
    require(refused,"publish after stop accepted");
    sender->stop(); receiver->stop();
    std::cout << "PASS: installed MQTT " << mode << " binary and empty payload delivery; stop verified\n";
}
}
int main(int argc, char** argv) {
    try {
        if (argc==3 && std::string_view(argv[1])=="--factory") factory(argv[2]);
        else if (argc>=4) roundtrip(argc,argv);
        else throw std::runtime_error("invalid test arguments");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: installed MQTT: " << e.what() << '\n';
        return 1;
    }
}
