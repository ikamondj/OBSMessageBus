#include "transport.hpp"
#include <nng/protocol/pipeline0/pull.h>
#include <nng/protocol/pipeline0/push.h>
#include <nng/protocol/pubsub0/pub.h>
#include <nng/protocol/reqrep0/rep.h>
#include <utility>

bus_socket::~bus_socket() { if (open) nng_close(socket); }
bus_socket::bus_socket(bus_socket &&o) noexcept
    : socket(o.socket), open(std::exchange(o.open, false)), transport(o.transport), source(std::move(o.source)),
      pending_reply(std::move(o.pending_reply)) {}
bus_socket &bus_socket::operator=(bus_socket &&o) noexcept
{
    if (this != &o) {
        if (open) nng_close(socket);
        socket = o.socket; open = std::exchange(o.open, false); transport = o.transport; source = std::move(o.source);
        pending_reply = std::move(o.pending_reply);
    }
    return *this;
}
int bus_open_socket(bus_socket &out, socket_role role, const char *url, bool listen)
{
    bus_socket next;
    int rc = role == socket_role::pull ? nng_pull0_open(&next.socket) :
        role == socket_role::push ? nng_push0_open(&next.socket) :
        role == socket_role::pub ? nng_pub0_open(&next.socket) : nng_rep0_open(&next.socket);
    if (rc) return rc;
    next.open = true;
    if ((rc = nng_socket_set_size(next.socket, NNG_OPT_RECVMAXSZ, OBS_MESSAGE_BUS_MAX_BYTES)) ||
        (rc = nng_socket_set_int(next.socket, NNG_OPT_RECVBUF, 32)) ||
        (rc = nng_socket_set_int(next.socket, NNG_OPT_SENDBUF, 32))) return rc;
    nng_listener listener = NNG_LISTENER_INITIALIZER;
    rc = listen ? nng_listen(next.socket, url, &listener, 0) :
        nng_dial(next.socket, url, nullptr, NNG_FLAG_NONBLOCK);
    if (rc) return rc;
    next.source = url;
    if (next.source.starts_with("tcp://")) next.transport = OBS_RECEIVER_TRANSPORT_TCP;
#ifdef _WIN32
    if (next.source.starts_with("ipc://")) next.transport = OBS_RECEIVER_TRANSPORT_NAMED_PIPE;
#endif
    // Resolve an ephemeral TCP listen port for callers/tests that request :0.
    if (listen && next.source.starts_with("tcp://") && next.source.ends_with(":0")) {
        int port = 0;
        if (!(rc = nng_listener_get_int(listener, NNG_OPT_TCP_BOUND_PORT, &port)))
            next.source = next.source.substr(0, next.source.size() - 1) + std::to_string(port);
        else return rc;
    }
    out = std::move(next);
    return 0;
}
void bus_poll(bus_socket &s, bus_queue &queue, int &budget)
{
    const uint32_t category = s.transport == OBS_RECEIVER_TRANSPORT_TCP ? OBS_RECEIVER_EVENT_TCP :
        s.transport == OBS_RECEIVER_TRANSPORT_NAMED_PIPE ? OBS_RECEIVER_EVENT_NAMED_PIPE :
        OBS_RECEIVER_EVENT_UNKNOWN;
    while (budget > 0) {
        nng_msg *message = nullptr;
        if (nng_recvmsg(s.socket, &message, NNG_FLAG_NONBLOCK)) return;
        --budget;
        const auto size = nng_msg_len(message);
        bus_enqueue(queue, nng_msg_body(message), size, s.source, category, s.transport,
            OBS_RECEIVER_PROTOCOL_UNKNOWN, bus_receipt_time(), {}, OBS_RECEIVER_PAYLOAD_UNKNOWN, size != 0);
        nng_msg_free(message);
    }
}
int bus_send(bus_socket &s, const bus_message &message)
{
    return nng_send(s.socket, const_cast<unsigned char *>(message.data.data()),
        message.data.size(), NNG_FLAG_NONBLOCK);
}
