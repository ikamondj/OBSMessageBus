#pragma once
#include "obs-message-bus.h"
#include "obs_message_bus_publish.h"
#include "obs_receiver_abi.h"
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <span>

struct bus_message {
    std::vector<unsigned char> data;
    std::string source;
    uint32_t event_type = OBS_RECEIVER_EVENT_UNKNOWN;
    uint32_t transport = OBS_RECEIVER_TRANSPORT_UNKNOWN;
    uint32_t protocol = OBS_RECEIVER_PROTOCOL_UNKNOWN;
    uint32_t format = OBS_RECEIVER_PAYLOAD_UNKNOWN;
    std::string address{};
    uint64_t received_ns = 0;
    uint64_t sequence = 0;
    bool legacy = true;
};
struct bus_queue {
    std::mutex mutex;
    bool running = false;
    std::deque<bus_message> messages;
    uint64_t next_sequence = 1, drops = 0;
};
struct publisher_context { bus_queue *queue; std::string source; };
constexpr size_t bus_queue_capacity = 256;

int bus_publish(void *context, const void *data, size_t size) noexcept;
int32_t bus_publish_direct(bus_queue &queue, const char *source, uint32_t source_size,
    const void *payload, uint32_t payload_size) noexcept;
uint64_t bus_receipt_time() noexcept;
bool bus_valid_utf8(std::span<const uint8_t> bytes) noexcept;
bool bus_enqueue(bus_queue &queue, const void *data, size_t size, std::string_view source,
    uint32_t event_type, uint32_t transport, uint32_t protocol, uint64_t received_ns,
    std::string_view address = {}, uint32_t format = OBS_RECEIVER_PAYLOAD_UNKNOWN,
    bool legacy = false) noexcept;
uint64_t bus_drops(bus_queue &queue);
void bus_start(bus_queue &queue);
void bus_stop(bus_queue &queue);
std::deque<bus_message> bus_take(bus_queue &queue);
bool bus_valid_sender(const obs_message_bus_sender_v1 *sender);
bool bus_valid_receiver(const obs_message_bus_receiver_v1 *receiver);
void bus_deliver(const bus_message &message,
    std::span<const obs_message_bus_receiver_v1 *const> receivers);
