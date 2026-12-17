#include "requests.hpp"
#include <nlohmann/json.hpp>
#include <nng/protocol/reqrep0/req.h>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
using json = nlohmann::json;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static uint32_t receiver_result = OBS_MESSAGE_BUS_RETRY;
static std::string last_id, last_payload;
static uint32_t receive_request(const obs_message_bus_request_v1 *request)
{
    CHECK(request && request->message.data && request->request_id);
    last_id = request->request_id;
    last_payload.assign(static_cast<const char *>(request->message.data), request->message.size);
    return receiver_result;
}
int main()
{
    obs_message_bus_ack_receiver_v1 receiver{1, sizeof(receiver), "test-receiver", receive_request};
    const obs_message_bus_ack_receiver_v1 *receivers[]{&receiver};
    CHECK(bus_valid_ack_receiver(&receiver));
    receiver.struct_size = 8; CHECK(!bus_valid_ack_receiver(&receiver)); receiver.struct_size = sizeof(receiver);
    receiver.version = 2; CHECK(!bus_valid_ack_receiver(&receiver)); receiver.version = 1;
    CHECK(!bus_valid_ack_receiver(nullptr));
    const json request{{"bus_request", 1}, {"id", "request-1"}, {"target", "test-receiver"},
        {"payload", {{"event", "marker"}, {"label", "Song"}}}};
    CHECK(json::parse(bus_route_request("{bad", "test", receivers))["status"] == OBS_MESSAGE_BUS_REJECTED);
    CHECK(json::parse(bus_route_request(std::string(OBS_MESSAGE_BUS_MAX_BYTES + 1, 'x'), "test", receivers))["status"] == OBS_MESSAGE_BUS_REJECTED);
    auto wrong = request; wrong["target"] = "absent";
    CHECK(json::parse(bus_route_request(wrong.dump(), "test", receivers))["status"] == OBS_MESSAGE_BUS_NO_RECEIVER);
    wrong = request; wrong["id"] = "";
    CHECK(json::parse(bus_route_request(wrong.dump(), "test", receivers))["status"] == OBS_MESSAGE_BUS_REJECTED);
    CHECK(json::parse(bus_route_request(request.dump(), "test", receivers))["status"] == OBS_MESSAGE_BUS_RETRY);
    CHECK(last_id == "request-1" && json::parse(last_payload) == request["payload"]);
    receiver_result = OBS_MESSAGE_BUS_ACCEPTED;
    CHECK(json::parse(bus_route_request(request.dump(), "test", receivers))["status"] == OBS_MESSAGE_BUS_ACCEPTED);
    bus_socket server;
    CHECK(bus_open_socket(server, socket_role::rep, "tcp://127.0.0.1:0", true) == 0);
    nng_socket client = NNG_SOCKET_INITIALIZER;
    CHECK(nng_req0_open(&client) == 0);
    CHECK(nng_socket_set_ms(client, NNG_OPT_SENDTIMEO, 2000) == 0);
    CHECK(nng_dial(client, server.source.c_str(), nullptr, 0) == 0);
    const auto bytes = request.dump();
    // One client receives distinct RETRY and ACCEPTED replies, not just queue ACKs.
    for (const auto result : {OBS_MESSAGE_BUS_RETRY, OBS_MESSAGE_BUS_ACCEPTED, OBS_MESSAGE_BUS_REJECTED}) {
        receiver_result = result;
        CHECK(nng_send(client, const_cast<char *>(bytes.data()), bytes.size(), 0) == 0);
        nng_msg *reply = nullptr;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!reply && std::chrono::steady_clock::now() < deadline) {
            bus_poll_requests(server, receivers);
            nng_recvmsg(client, &reply, NNG_FLAG_NONBLOCK);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(reply);
        auto response = json::parse(static_cast<char *>(nng_msg_body(reply)),
            static_cast<char *>(nng_msg_body(reply)) + nng_msg_len(reply));
        CHECK(response["bus_reply"] == 1 && response["id"] == "request-1" &&
            response["target"] == "test-receiver" && response["status"] == result);
        nng_msg_free(reply);
    }
    nng_close(client);
    std::puts("Targeted ACK/NACK routing, malformed requests, receiver validation and NNG REQ/REP passed.");
}
