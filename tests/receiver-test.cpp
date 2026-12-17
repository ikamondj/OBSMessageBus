#include "bus.hpp"
#include "osc.hpp"
#include "receiver.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

extern "C" int32_t OBS_RECEIVER_CALL obs_receiver_consumer_connect_v1(const obs_receiver_api_v1 *);
extern "C" int32_t example_receiver_disconnect(void);
extern "C" uint64_t example_receiver_event_count(void);
extern "C" uint32_t example_receiver_state(void);

struct observer {
    uint32_t state = OBS_RECEIVER_STATE_UNAVAILABLE;
    std::vector<obs_receiver_event_v1> metadata;
    std::string payload;
    std::string address;
};

static void OBS_RECEIVER_CALL observe(void *context, const obs_receiver_event_v1 *event)
{
    auto &o = *static_cast<observer *>(context);
    CHECK(o.state == OBS_RECEIVER_STATE_READY);
    CHECK(event->header.struct_size == sizeof(*event) && event->header.abi_minor == 0);
    CHECK(event->sequence && event->received_monotonic_ns);
    auto copy = *event;
    copy.payload.data = copy.address.data = nullptr;
    o.metadata.push_back(copy);
    o.payload.clear(); o.address.clear();
    if (event->payload.size)
        o.payload.assign(reinterpret_cast<const char *>(event->payload.data), event->payload.size);
    if (event->address.size)
        o.address.assign(reinterpret_cast<const char *>(event->address.data), event->address.size);
}

static void OBS_RECEIVER_CALL update_state(void *context, uint32_t state)
{
    static_cast<observer *>(context)->state = state;
}

static void descriptor_and_delivery()
{
    bus_queue queue;
    receiver_broker broker;
    CHECK(!broker.api());
    CHECK(receiver_connect(obs_receiver_consumer_connect_v1, broker.api()) == OBS_RECEIVER_ERROR_UNAVAILABLE);
    broker.start(); bus_start(queue);
    const auto *api = broker.api();
    CHECK(receiver_connect(nullptr, api) == OBS_RECEIVER_ERROR_UNAVAILABLE);
    auto wrong_api = *api;
    wrong_api.header.abi_major = 2;
    CHECK(receiver_connect(obs_receiver_consumer_connect_v1, &wrong_api) == OBS_RECEIVER_ERROR_INCOMPATIBLE);
    CHECK(receiver_connect(obs_receiver_consumer_connect_v1, api) == OBS_RECEIVER_OK);
    CHECK(receiver_connect(obs_receiver_consumer_connect_v1, api) == OBS_RECEIVER_OK);
    CHECK(example_receiver_state() == OBS_RECEIVER_STATE_READY);

    observer first, second;
    struct extended_desc { obs_receiver_subscribe_desc_v1 prefix; uint64_t extension; };
    extended_desc desc{{{sizeof(desc), 2, 1, 0}, &first, observe, update_state}, 0xabc};
    obs_receiver_subscription_id_v1 id = 99;
    CHECK(api->subscribe(api->receiver_context, &desc.prefix, &id) == OBS_RECEIVER_ERROR_INCOMPATIBLE && id == 0);
    desc.prefix.header.abi_major = 1;
    desc.prefix.header.struct_size = sizeof(obs_receiver_header_v1);
    CHECK(api->subscribe(api->receiver_context, &desc.prefix, &id) == OBS_RECEIVER_ERROR_INCOMPATIBLE && id == 0);
    desc.prefix.header.struct_size = sizeof(desc);
    CHECK(api->subscribe(api->receiver_context, &desc.prefix, &id) == OBS_RECEIVER_OK && id != 0);
    desc.prefix.consumer_context = &second;
    obs_receiver_subscription_id_v1 later = 0;
    CHECK(api->subscribe(api->receiver_context, &desc.prefix, &later) == OBS_RECEIVER_OK && later > id);
    CHECK(first.state == OBS_RECEIVER_STATE_READY && second.state == first.state);
    const auto send = [&](std::string_view bytes, uint32_t expected) {
        CHECK(bus_enqueue(queue, bytes.data(), bytes.size(), {}, 42, OBS_RECEIVER_TRANSPORT_UNKNOWN,
            99, bus_receipt_time()));
        for (const auto &message : bus_take(queue)) broker.dispatch(message);
        CHECK(first.payload == bytes && second.payload == bytes);
        CHECK(first.metadata.back().payload_format == expected);
        CHECK(first.metadata.back().sequence == second.metadata.back().sequence);
        CHECK(first.metadata.back().protocol == 99 && first.metadata.back().event_type == 42);
    };
    send("text", OBS_RECEIVER_PAYLOAD_UTF8);
    send("{\"a\":1}", OBS_RECEIVER_PAYLOAD_JSON);
    send(std::string_view("a\0b", 3), OBS_RECEIVER_PAYLOAD_BINARY);
    send(std::string_view("\xc0\x80", 2), OBS_RECEIVER_PAYLOAD_BINARY);
    send({}, OBS_RECEIVER_PAYLOAD_UNKNOWN);
    CHECK(!bus_enqueue(queue, nullptr, 1, {}, 0, 0, 0, bus_receipt_time()));
    CHECK(!bus_enqueue(queue, "a", OBS_MESSAGE_BUS_MAX_BYTES + 1, {}, 0, 0, 0, bus_receipt_time()));
    const uint8_t osc[]{'/', 'x', 0, 0, ',', 'i', 's', 0, 0, 0, 0, 42, 'o', 'k', 0, 0};
    bus_ingest_osc(queue, osc, bus_receipt_time());
    bus_ingest_osc(queue, std::span(osc).first(12), bus_receipt_time());
    auto batch = bus_take(queue);
    CHECK(batch.size() == 1);
    broker.dispatch(batch.front());
    CHECK(first.address == "/x" && first.payload == "[42,\"ok\"]");
    CHECK(first.metadata.back().event_type == OBS_RECEIVER_EVENT_OSC);
    CHECK(first.metadata.back().transport == OBS_RECEIVER_TRANSPORT_UDP);
    CHECK(first.metadata.back().protocol == OBS_RECEIVER_PROTOCOL_OSC);
    const uint8_t empty_osc[]{'/', 'x', 0, 0, ',', 0, 0, 0};
    const uint8_t blob[]{'/', 'x', 0, 0, ',', 'b', 0, 0, 0, 0, 0, 1, 42, 0, 0, 0};
    bus_ingest_osc(queue, empty_osc, bus_receipt_time());
    bus_ingest_osc(queue, blob, bus_receipt_time());
    batch = bus_take(queue);
    CHECK(batch.size() == 2);
    broker.dispatch(batch.front());
    CHECK(first.payload == "[]");
    broker.dispatch(batch.back());
    CHECK(first.metadata.back().payload_format == OBS_RECEIVER_PAYLOAD_BINARY && first.payload.size() == sizeof(blob));
    CHECK(example_receiver_event_count() == 8);
    CHECK(example_receiver_disconnect() == OBS_RECEIVER_OK);
    CHECK(api->unsubscribe(api->receiver_context, id) == OBS_RECEIVER_OK);
    CHECK(api->unsubscribe(api->receiver_context, id) == OBS_RECEIVER_ERROR_INVALID);
    broker.dispatch(batch.front());
    CHECK(example_receiver_event_count() == 8 && first.metadata.size() == 8 && second.metadata.size() == 9);
    broker.stop();
    broker.dispatch(batch.front());
    CHECK(!broker.api() && second.state == OBS_RECEIVER_STATE_DETACHED && second.metadata.size() == 9);
    CHECK(api->subscribe(api->receiver_context, &desc.prefix, &id) == OBS_RECEIVER_ERROR_UNAVAILABLE && id == 0);

    receiver_broker restarted;
    restarted.start();
    CHECK(receiver_connect(obs_receiver_consumer_connect_v1, restarted.api()) == OBS_RECEIVER_OK);
    restarted.stop();
    CHECK(example_receiver_state() == OBS_RECEIVER_STATE_DETACHED);
}

struct blocked_consumer {
    std::promise<void> entered;
    std::shared_future<void> release;
    std::atomic<uint32_t> state{0};
};
static void OBS_RECEIVER_CALL block(void *context, const obs_receiver_event_v1 *)
{
    auto &consumer = *static_cast<blocked_consumer *>(context);
    consumer.entered.set_value();
    consumer.release.wait();
    throw 1; // A failing callback must still release its in-flight lease.
}
static void OBS_RECEIVER_CALL blocked_state(void *context, uint32_t state)
{
    static_cast<blocked_consumer *>(context)->state = state;
}

static void concurrent_ingress()
{
    bus_queue queue;
    bus_start(queue);
    receiver_broker broker;
    broker.start();
    const auto *api = broker.api();
    observer first, second;
    obs_receiver_subscription_id_v1 id = 0;
    obs_receiver_subscribe_desc_v1 desc{{sizeof(desc), 1, 0, 0}, &first, observe, update_state};
    CHECK(api->subscribe(api->receiver_context, &desc, &id) == OBS_RECEIVER_OK);
    desc.consumer_context = &second;
    CHECK(api->subscribe(api->receiver_context, &desc, &id) == OBS_RECEIVER_OK);
    std::array<std::thread, 4> producers;
    std::atomic<unsigned> full = 0;
    for (auto &producer : producers) producer = std::thread([&] {
        for (int i = 0; i < 80; ++i) {
            const auto status = bus_publish_direct(queue, "direct", 6, "text", 4);
            CHECK(status == OBS_MESSAGE_BUS_PUBLISH_OK || status == OBS_MESSAGE_BUS_PUBLISH_FULL);
            if (status == OBS_MESSAGE_BUS_PUBLISH_FULL) ++full;
        }
    });
    for (auto &producer : producers) producer.join();
    CHECK(bus_drops(queue) == producers.size() * 80 - bus_queue_capacity);
    CHECK(full == bus_drops(queue));
    for (const auto &message : bus_take(queue)) broker.dispatch(message);
    CHECK(first.metadata.size() == bus_queue_capacity && second.metadata.size() == bus_queue_capacity);
    for (size_t i = 0; i < first.metadata.size(); ++i) {
        CHECK(first.metadata[i].sequence == i + 1);
        CHECK(second.metadata[i].sequence == first.metadata[i].sequence);
    }
    auto oversized = bus_message{};
    oversized.data.resize(OBS_MESSAGE_BUS_MAX_BYTES + 1);
    broker.dispatch(oversized);
    CHECK(first.metadata.size() == bus_queue_capacity);
    broker.stop();
}

static void direct_publish_lifecycle()
{
    bus_queue queue;
    char source[]{'i', 'd'};
    char payload[]{'x', 0, 'y'};
    const auto publish = [&] { return bus_publish_direct(queue, source, sizeof(source), payload, sizeof(payload)); };
    CHECK(publish() == OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE);
    bus_start(queue);
    CHECK(bus_publish_direct(queue, source, 0, payload, sizeof(payload)) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, source, 129, payload, sizeof(payload)) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, "\xc0\x80", 2, payload, sizeof(payload)) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, "id\0", 3, payload, sizeof(payload)) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, source, sizeof(source), nullptr, 3) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, source, sizeof(source), payload, 0) == OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(bus_publish_direct(queue, source, sizeof(source), payload, OBS_MESSAGE_BUS_PUBLISH_MAX_PAYLOAD + 1) ==
        OBS_MESSAGE_BUS_PUBLISH_INVALID);
    CHECK(publish() == OBS_MESSAGE_BUS_PUBLISH_OK);
    source[0] = 's';
    payload[0] = 'z';
    const auto first = bus_take(queue);
    CHECK(first.size() == 1 && first.front().source == "id" && first.front().legacy);
    CHECK(first.front().data == std::vector<uint8_t>({'x', 0, 'y'}));

    std::promise<void> entered;
    auto worker = std::async(std::launch::async, [&] {
        CHECK(publish() == OBS_MESSAGE_BUS_PUBLISH_OK);
        entered.set_value();
        while (publish() != OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE) std::this_thread::yield();
    });
    entered.get_future().get();
    bus_stop(queue);
    worker.get();
    CHECK(publish() == OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE);
    CHECK(bus_take(queue).empty());
}

static void osc_bundles()
{
    bus_queue queue;
    bus_start(queue);
    uint8_t packet[]{
        '#', 'b', 'u', 'n', 'd', 'l', 'e', 0, 0, 0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 12, '/', 'x', 0, 0, ',', '[', 'T', ']', 0, 0, 0, 0,
        0, 0, 0, 8, '/', 'y', 0, 0, ',', 0, 0, 0};
    const auto received = bus_receipt_time();
    bus_ingest_osc(queue, packet, received);
    auto messages = bus_take(queue);
    CHECK(messages.size() == 2 && messages[0].address == "/x" && messages[1].address == "/y");
    CHECK(std::string(messages[0].data.begin(), messages[0].data.end()) == "[[true]]");
    CHECK(messages[0].received_ns == received && messages[1].received_ns == received);
    packet[15] = 2;
    bus_ingest_osc(queue, packet, received);
    messages = bus_take(queue);
    CHECK(messages.size() == 1 && messages[0].address.empty());
    CHECK(messages[0].format == OBS_RECEIVER_PAYLOAD_BINARY);
    CHECK(messages[0].data == std::vector<uint8_t>(std::begin(packet), std::end(packet)));
}

static void quiescence(bool stop)
{
    using namespace std::chrono_literals;
    receiver_broker broker;
    broker.start();
    const auto *api = broker.api();
    std::promise<void> release;
    blocked_consumer consumer{{}, release.get_future()};
    obs_receiver_subscribe_desc_v1 desc{{sizeof(desc), 1, 0, 0}, &consumer, block, blocked_state};
    obs_receiver_subscription_id_v1 id = 0;
    CHECK(api->subscribe(api->receiver_context, &desc, &id) == OBS_RECEIVER_OK);
    auto dispatch = std::async(std::launch::async, [&] { broker.dispatch({{}, {}}); });
    CHECK(consumer.entered.get_future().wait_for(2s) == std::future_status::ready);
    // Another registry operation succeeds while a callback is in progress.
    observer other;
    desc.consumer_context = &other; desc.on_event = observe; desc.on_state = update_state;
    obs_receiver_subscription_id_v1 other_id = 0;
    CHECK(api->subscribe(api->receiver_context, &desc, &other_id) == OBS_RECEIVER_OK);
    auto drain = std::async(std::launch::async, [&] {
        if (stop) broker.stop();
        else CHECK(api->unsubscribe(api->receiver_context, id) == OBS_RECEIVER_OK);
    });
    CHECK(drain.wait_for(50ms) == std::future_status::timeout);
    CHECK(consumer.state == OBS_RECEIVER_STATE_READY);
    release.set_value();
    drain.get(); dispatch.get();
    CHECK(broker.failures() == 1);
    CHECK(consumer.state == (stop ? OBS_RECEIVER_STATE_DETACHED : OBS_RECEIVER_STATE_READY));
    broker.stop();
}

int main()
{
    descriptor_and_delivery();
    quiescence(false);
    quiescence(true);
    concurrent_ingress();
    direct_publish_lifecycle();
    osc_bundles();
}
