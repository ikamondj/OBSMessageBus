#pragma once
#include "bus.hpp"
#include "transport.hpp"

bool bus_valid_ack_receiver(const obs_message_bus_ack_receiver_v1 *receiver);
std::string bus_route_request(std::string_view wire, const char *source,
    std::span<const obs_message_bus_ack_receiver_v1 *const> receivers);
// Nonblocking REP processing on the UI thread, separate from broadcast ingress.
void bus_poll_requests(bus_socket &socket,
    std::span<const obs_message_bus_ack_receiver_v1 *const> receivers);
