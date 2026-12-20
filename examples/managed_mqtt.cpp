// Run against a local MQTT broker. No broker or cgroup is created implicitly.
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
using namespace std::chrono_literals;
int main(int argc, char** argv) {
    using namespace Workers;
    using namespace Workers::Multinode;
    auto pool=create_pool({.lanes=1});
    if(!pool) return 1;
    const std::string uri=argc>1?argv[1]:"mqtt://localhost:1883";
    auto mqtt=make_mqtt({.id="example",.broker_uri=uri,.subscribe_topics={"workers/example"},.qos=1},ThreadOptions{},pool);
    if(!mqtt) { std::cerr << "MQTT unavailable or invalid options\n"; (void)pool.remove(); (void)Workers::stop(); return 2; }
    std::atomic<bool> received=false;
    int result=0;
    try {
        mqtt->start([&](const Queue::Message& msg) {
            if(msg.topic=="workers/example" && msg.body==std::vector<std::uint8_t>{0,1,255}) received=true;
        });
        const auto deadline=std::chrono::steady_clock::now()+5s;
        while(!received && std::chrono::steady_clock::now()<deadline) {
            // start() is asynchronous; repeat this harmless demo message until
            // the subscription is active. Not a delivery-retry API contract.
            mqtt->publish({.topic="workers/example",.body={0,1,255}});
            std::this_thread::sleep_for(200ms);
        }
        if(!received) result=3;
        mqtt->stop();
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; result=4; }
    mqtt.reset();
    if(!pool.remove() || !Workers::stop()) return 5;
    if(!result) std::cout << "MQTT binary message received\n";
    return result;
}
