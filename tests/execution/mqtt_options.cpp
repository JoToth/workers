#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include "../../src/multinode/mqtt_options.hpp"
#include <cstdlib>
#include <Workers/multinode/registry.hpp>
#include <iostream>
using namespace Workers;
using namespace Workers::Multinode;
using namespace Workers::Multinode::mqtt_detail;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
int main() {
    CHECK(endpoint("mqtt://localhost")->port == 1883);
    CHECK(endpoint("tcp://127.0.0.1:1234")->port == 1234);
    CHECK(endpoint("mqtts://localhost")->tls && endpoint("mqtts://localhost")->port == 8883);
    CHECK(endpoint("ssl://[::1]:8884")->host == "::1");
    for (auto uri : {"", "localhost", "http://localhost", "mqtt://", "mqtt://:1883", "mqtt://a:",
                     "mqtt://a:0", "mqtt://a:65536", "mqtt://a:-1", "mqtt://a:12x", "mqtt://a/b",
                     "mqtt://u:p@a", "mqtt://a?x", "mqtt://a#x", "mqtt://[::1", "mqtt://::1", "mqtt://a b"}) CHECK(!endpoint(uri));
    CHECK(!endpoint(std::string("mqtt://a\0b",10)));
    MqttOptions opt{.id="test",.broker_uri="mqtt://localhost",.client_id="test",.subscribe_topics={"test/#"}};
    auto ep = *endpoint(opt.broker_uri);
    CHECK(valid(opt,{},ep));
    opt.qos=3; CHECK(!valid(opt,{},ep)); opt.qos=2; CHECK(valid(opt,{},ep));
    opt.clean_session=false; opt.client_id.clear(); CHECK(!valid(opt,{},ep)); opt.client_id="test";
    CHECK(!valid(opt,{.password="x"},ep)); CHECK(!valid(opt,{.ca_file="ca"},ep));
    auto tls=*endpoint("mqtts://localhost"); CHECK(!valid(opt,{},tls));
    CHECK(valid(opt,{.ca_file="ca"},tls)); CHECK(!valid(opt,{.ca_file="ca",.certificate_file="cert"},tls));
    CHECK(valid(opt,{.ca_file="ca",.certificate_file="cert",.private_key_file="key"},tls));
#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_MQTT
    CHECK(make_mqtt(opt)); CHECK(make_mqtt(opt,ThreadOptions{}));
    CHECK(make_mqtt(opt,MqttSecurityOptions{}));
    auto pool=create_pool(); CHECK(pool);
    CHECK(make_mqtt(opt,ThreadOptions{},pool));
    Registry registry; register_builtin_connectors(registry);
    auto connector=registry.create("mqtt",opt); CHECK(connector); CHECK(connector->id()==opt.id);
    CHECK(pool.remove()); CHECK(Workers::stop());
    auto invalid=opt; invalid.broker_uri="bad"; CHECK(!make_mqtt(invalid));
#else
    CHECK(!make_mqtt(opt)); CHECK(!make_mqtt(opt,ThreadOptions{}));
    CHECK(!make_mqtt(opt,MqttSecurityOptions{})); CHECK(!make_mqtt(opt,MqttSecurityOptions{},ThreadOptions{}));
    auto pool=create_pool(); CHECK(pool);
    CHECK(!make_mqtt(opt,ThreadOptions{},pool)); CHECK(!make_mqtt(opt,MqttSecurityOptions{},ThreadOptions{},pool));
    CHECK(pool.remove()); CHECK(Workers::stop());
#endif
}
