#include "requests.hpp"
#include <nlohmann/json.hpp>

bool bus_valid_ack_receiver(const obs_message_bus_ack_receiver_v1 *r)
{
    return r && r->version == OBS_MESSAGE_BUS_VERSION && r->struct_size >= sizeof(*r) &&
        r->id && *r->id && r->receive;
}
std::string bus_route_request(std::string_view wire, const char *source,
    std::span<const obs_message_bus_ack_receiver_v1 *const> receivers)
{
    using json = nlohmann::json;
    std::string id, target;
    uint32_t result = OBS_MESSAGE_BUS_REJECTED;
    if (!wire.empty() && wire.size() <= OBS_MESSAGE_BUS_MAX_BYTES) {
        auto request = json::parse(wire, nullptr, false);
        if (request.is_object() && request.value("bus_request", json()) == 1 &&
            request.contains("id") && request["id"].is_string() &&
            request.contains("target") && request["target"].is_string() &&
            request.contains("payload") && request["payload"].is_object()) {
            id = request["id"].get<std::string>(); target = request["target"].get<std::string>();
            if (!id.empty() && id.size() <= 128 && id.find('\0') == std::string::npos &&
                !target.empty() && target.size() <= 128 && target.find('\0') == std::string::npos) {
                const auto payload = request["payload"].dump();
                result = OBS_MESSAGE_BUS_NO_RECEIVER;
                for (const auto *receiver : receivers) if (target == receiver->id) {
                    const obs_message_bus_request_v1 view{{payload.data(), payload.size(), source}, id.c_str()};
                    try {
                        result = receiver->receive(&view);
                    } catch (...) {
                        result = OBS_MESSAGE_BUS_RETRY;
                    }
                    if (result > OBS_MESSAGE_BUS_NO_RECEIVER) result = OBS_MESSAGE_BUS_REJECTED;
                    break;
                }
            }
        }
    }
    return json{{"bus_reply", 1}, {"id", id}, {"target", target}, {"status", result}}.dump();
}
void bus_poll_requests(bus_socket &socket,
    std::span<const obs_message_bus_ack_receiver_v1 *const> receivers)
{
    // REP serializes requests; a bounded budget prevents UI starvation. NNG
    // retains routing metadata so the reply goes back to the requesting REQ.
    for (int budget = 0; budget < 16; ++budget) {
        if (!socket.pending_reply.empty()) {
            int rc = nng_send(socket.socket, socket.pending_reply.data(), socket.pending_reply.size(), NNG_FLAG_NONBLOCK);
            if (rc == NNG_EAGAIN) return;
            socket.pending_reply.clear();
        }
        nng_msg *request = nullptr;
        if (nng_recvmsg(socket.socket, &request, NNG_FLAG_NONBLOCK)) return;
        socket.pending_reply = bus_route_request({static_cast<const char *>(nng_msg_body(request)),
            nng_msg_len(request)}, socket.source.c_str(), receivers);
        nng_msg_free(request);
        // Failure to send is intentionally not acceptance at the sender. It
        // times out/retries the same ID; receiver deduplication prevents replay.
    }
}
