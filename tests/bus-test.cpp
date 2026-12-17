#include "bus.hpp"
#include "transport.hpp"
#include <nng/protocol/pipeline0/push.h>
#include <nng/protocol/pipeline0/pull.h>
#include <nng/protocol/pubsub0/sub.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

extern "C" int abi_c_test(void);
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static void attach(const obs_message_bus_publisher_v1 *) {}
static void detach() {}
static void receive(const obs_message_bus_message_v1 *) {}
static publisher_context *reentrant_publisher;
static int first_count, second_count;
static void first_receiver(const obs_message_bus_message_v1 *message)
{
    CHECK(message->size == 3 && std::string(message->source) == "sender");
    ++first_count;
    CHECK(bus_publish(reentrant_publisher, message->data, message->size));
}
static void second_receiver(const obs_message_bus_message_v1 *message)
{
    CHECK(message->size == 3 && static_cast<const char *>(message->data)[0] == 'a');
    ++second_count;
}
static void fanout_test()
{
    bus_queue queue; bus_start(queue);
    publisher_context publisher{&queue, "sender"}; reentrant_publisher = &publisher;
    CHECK(bus_publish(&publisher, "abc", 3));
    obs_message_bus_receiver_v1 first{1, sizeof(first), "first", OBS_MESSAGE_BUS_NATIVE, nullptr, first_receiver};
    obs_message_bus_receiver_v1 second{1, sizeof(second), "second", OBS_MESSAGE_BUS_NATIVE, nullptr, second_receiver};
    const obs_message_bus_receiver_v1 *receivers[]{&first, &second};
    auto batch = bus_take(queue);
    for (const auto &message : batch) bus_deliver(message, receivers);
    CHECK(first_count == 1 && second_count == 1);
    CHECK(bus_take(queue).size() == 1); // Republishing is deferred, not recursive.
    bus_stop(queue);
}

static void queue_test()
{
    CHECK(abi_c_test());
    bus_queue queue;
    publisher_context p{&queue, "test-source"};
    char bytes[] = "marker";
    CHECK(!bus_publish(&p, bytes, sizeof(bytes)));
    bus_start(queue);
    CHECK(!bus_publish(nullptr, bytes, 1));
    CHECK(!bus_publish(&p, nullptr, 1));
    CHECK(!bus_publish(&p, bytes, 0));
    CHECK(!bus_publish(&p, bytes, OBS_MESSAGE_BUS_MAX_BYTES + 1));
    CHECK(bus_publish(&p, bytes, sizeof(bytes)));
    bytes[0] = 'X';
    auto batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch[0].data[0] == 'm' && batch[0].source == "test-source");
    CHECK(bus_take(queue).empty());
    for (size_t i = 0; i < bus_queue_capacity; ++i) CHECK(bus_publish(&p, bytes, 1));
    CHECK(!bus_publish(&p, bytes, 1));
    CHECK(bus_take(queue).size() == bus_queue_capacity);
    std::vector<unsigned char> large(OBS_MESSAGE_BUS_MAX_BYTES, 42);
    CHECK(bus_publish(&p, large.data(), large.size()));
    CHECK(bus_take(queue)[0].data == large);
    std::atomic<int> accepted{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t) workers.emplace_back([&] {
        for (int i = 0; i < 64; ++i) accepted += bus_publish(&p, bytes, 1);
    });
    for (auto &worker : workers) worker.join();
    CHECK(accepted == bus_queue_capacity);
    CHECK(bus_take(queue).size() == bus_queue_capacity);
    std::atomic<bool> done{false};
    std::thread racing([&] { while (!done) bus_publish(&p, bytes, 1); });
    bus_stop(queue); done = true; racing.join();
    CHECK(bus_take(queue).empty());
    CHECK(!bus_publish(&p, bytes, 1));
}

static void descriptor_test()
{
    obs_message_bus_sender_v1 s{1, sizeof(s), "sender", OBS_MESSAGE_BUS_NATIVE, nullptr, attach, detach};
    obs_message_bus_receiver_v1 r{1, sizeof(r), "receiver", OBS_MESSAGE_BUS_NATIVE, nullptr, receive};
    CHECK(bus_valid_sender(&s) && bus_valid_receiver(&r));
    CHECK(!bus_valid_sender(nullptr) && !bus_valid_receiver(nullptr));
    s.struct_size = 8; CHECK(!bus_valid_sender(&s)); s.struct_size = sizeof(s);
    r.version = 2; CHECK(!bus_valid_receiver(&r)); r.version = 1;
    s.detach = nullptr; CHECK(!bus_valid_sender(&s)); s.detach = detach;
    r.receive = nullptr; CHECK(!bus_valid_receiver(&r));
    s.transport = r.transport = OBS_MESSAGE_BUS_NNG;
    s.endpoint = r.endpoint = "tcp://127.0.0.1:5000";
    CHECK(bus_valid_sender(&s) && bus_valid_receiver(&r));
    s.endpoint = r.endpoint = "ipc://obs-message-bus-test";
    CHECK(bus_valid_sender(&s) && bus_valid_receiver(&r));
    s.endpoint = r.endpoint = "udp://localhost:5000";
    CHECK(!bus_valid_sender(&s) && !bus_valid_receiver(&r));
    r.transport = 123; CHECK(!bus_valid_receiver(&r));
}

static void transport_test(const std::string &url)
{
    bus_socket input;
    CHECK(bus_open_socket(input, socket_role::pull, url.c_str(), true) == 0);
    const auto connected_url = input.source;
    nng_socket producer = NNG_SOCKET_INITIALIZER;
    CHECK(nng_push0_open(&producer) == 0);
    CHECK(nng_socket_set_ms(producer, NNG_OPT_SENDTIMEO, 2000) == 0);
    CHECK(nng_dial(producer, connected_url.c_str(), nullptr, 0) == 0);
    char payload[] = "{\"event\":\"marker\",\"label\":\"NNG test\"}";
    CHECK(nng_send(producer, payload, sizeof(payload) - 1, 0) == 0);
    bus_queue queue; bus_start(queue);
    std::deque<bus_message> batch;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (batch.empty() && std::chrono::steady_clock::now() < deadline) {
        int budget = 16; bus_poll(input, queue, budget); batch = bus_take(queue);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(batch.size() == 1 && batch[0].source == connected_url);
    CHECK(std::string(batch[0].data.begin(), batch[0].data.end()) == payload);
    CHECK(batch[0].received_ns > 0 && batch[0].sequence == 1);
    if (url.starts_with("tcp://")) {
        CHECK(batch[0].event_type == OBS_RECEIVER_EVENT_TCP && batch[0].transport == OBS_RECEIVER_TRANSPORT_TCP);
    }
#ifdef _WIN32
    if (url.starts_with("ipc://")) {
        CHECK(batch[0].event_type == OBS_RECEIVER_EVENT_NAMED_PIPE &&
            batch[0].transport == OBS_RECEIVER_TRANSPORT_NAMED_PIPE);
    }
#endif
    nng_close(producer);
    input = {};
    // Also verify the discovered-receiver direction: bus PUSH dials PULL.
    nng_socket consumer = NNG_SOCKET_INITIALIZER;
    CHECK(nng_pull0_open(&consumer) == 0);
    CHECK(nng_socket_set_ms(consumer, NNG_OPT_RECVTIMEO, 2000) == 0);
    CHECK(nng_listen(consumer, connected_url.c_str(), nullptr, 0) == 0);
    bus_socket output;
    CHECK(bus_open_socket(output, socket_role::push, connected_url.c_str(), false) == 0);
    int rc = NNG_EAGAIN;
    const auto send_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (rc && std::chrono::steady_clock::now() < send_deadline) {
        rc = bus_send(output, batch[0]);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(rc == 0);
    nng_msg *message = nullptr;
    CHECK(nng_recvmsg(consumer, &message, 0) == 0);
    CHECK(nng_msg_len(message) == sizeof(payload) - 1);
    CHECK(std::string(static_cast<char *>(nng_msg_body(message)), nng_msg_len(message)) == payload);
    nng_msg_free(message); nng_close(consumer);
}

static void pub_test()
{
    bus_socket publisher;
    CHECK(bus_open_socket(publisher, socket_role::pub, "inproc://bus-pub-test", true) == 0);
    nng_socket subscriber = NNG_SOCKET_INITIALIZER;
    CHECK(nng_sub0_open(&subscriber) == 0);
    CHECK(nng_socket_set(subscriber, NNG_OPT_SUB_SUBSCRIBE, "", 0) == 0);
    CHECK(nng_socket_set_ms(subscriber, NNG_OPT_RECVTIMEO, 50) == 0);
    CHECK(nng_dial(subscriber, "inproc://bus-pub-test", nullptr, 0) == 0);
    bool received = false;
    for (int i = 0; i < 40 && !received; ++i) {
        CHECK(bus_send(publisher, {{1, 2, 3}, "native"}) == 0);
        nng_msg *message = nullptr;
        if (!nng_recvmsg(subscriber, &message, 0)) {
            CHECK(nng_msg_len(message) == 3); nng_msg_free(message); received = true;
        }
    }
    CHECK(received); nng_close(subscriber);
}

int main()
{
    queue_test(); descriptor_test(); fanout_test();
    transport_test("inproc://bus-test");
    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
    transport_test("ipc://obs-message-bus-test-" + unique);
#else
    transport_test("ipc://" + (std::filesystem::temp_directory_path() / ("bus-" + unique)).string());
#endif
    transport_test("tcp://127.0.0.1:0");
    pub_test();
    std::puts("Queue, concurrency, C ABI, native fan-out, NNG TCP/IPC, PUSH/PULL and PUB/SUB passed.");
}
