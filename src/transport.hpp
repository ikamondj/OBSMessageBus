#pragma once
#include "bus.hpp"
#include <nng/nng.h>
#include <string>

// Move-only RAII socket; no transport hierarchy or background plugin threads.
struct bus_socket {
    nng_socket socket = NNG_SOCKET_INITIALIZER;
    bool open = false;
    uint32_t transport = OBS_RECEIVER_TRANSPORT_UNKNOWN;
    std::string source;
    std::string pending_reply;
    bus_socket() = default;
    ~bus_socket();
    bus_socket(const bus_socket &) = delete;
    bus_socket &operator=(const bus_socket &) = delete;
    bus_socket(bus_socket &&other) noexcept;
    bus_socket &operator=(bus_socket &&other) noexcept;
};
enum class socket_role { pull, push, pub, rep };
int bus_open_socket(bus_socket &socket, socket_role role, const char *url, bool listen);
void bus_poll(bus_socket &socket, bus_queue &queue, int &budget);
int bus_send(bus_socket &socket, const bus_message &message);
