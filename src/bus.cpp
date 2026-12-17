#include "bus.hpp"
#include <chrono>
#include <cstring>

uint64_t bus_receipt_time() noexcept
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

static int32_t enqueue(bus_queue &queue, const void *data, size_t size, std::string_view source,
    uint32_t event_type, uint32_t transport, uint32_t protocol, uint64_t received_ns,
    std::string_view address, uint32_t format, bool legacy) noexcept
{
    try {
        const std::lock_guard lock(queue.mutex);
        if (!queue.running) return OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE;
        if ((size && !data) || size > OBS_MESSAGE_BUS_MAX_BYTES || address.size() > OBS_MESSAGE_BUS_MAX_BYTES) {
            ++queue.drops;
            return OBS_MESSAGE_BUS_PUBLISH_INVALID;
        }
        if (queue.messages.size() >= bus_queue_capacity) {
            ++queue.drops;
            return OBS_MESSAGE_BUS_PUBLISH_FULL;
        }
        if (!queue.next_sequence) {
            ++queue.drops;
            return OBS_MESSAGE_BUS_PUBLISH_INTERNAL;
        }
        const auto *bytes = static_cast<const unsigned char *>(data);
        bus_message message{{}, std::string(source), event_type, transport, protocol, format,
            std::string(address), received_ns, queue.next_sequence, legacy};
        if (size) message.data.assign(bytes, bytes + size);
        queue.messages.push_back(std::move(message));
        ++queue.next_sequence;
        return OBS_MESSAGE_BUS_PUBLISH_OK;
    } catch (...) { return OBS_MESSAGE_BUS_PUBLISH_INTERNAL; }
}

bool bus_enqueue(bus_queue &queue, const void *data, size_t size, std::string_view source,
    uint32_t event_type, uint32_t transport, uint32_t protocol, uint64_t received_ns,
    std::string_view address, uint32_t format, bool legacy) noexcept
{
    return enqueue(queue, data, size, source, event_type, transport, protocol, received_ns,
        address, format, legacy) == OBS_MESSAGE_BUS_PUBLISH_OK;
}

int32_t bus_publish_direct(bus_queue &queue, const char *source, uint32_t source_size,
    const void *payload, uint32_t payload_size) noexcept
{
    static_assert(OBS_MESSAGE_BUS_PUBLISH_MAX_PAYLOAD == OBS_MESSAGE_BUS_MAX_BYTES);
    const auto received = bus_receipt_time();
    if (!source || !source_size || source_size > OBS_MESSAGE_BUS_PUBLISH_MAX_SOURCE ||
        !payload || !payload_size || payload_size > OBS_MESSAGE_BUS_PUBLISH_MAX_PAYLOAD ||
        std::memchr(source, 0, source_size) ||
        !bus_valid_utf8({reinterpret_cast<const uint8_t *>(source), source_size}))
        return OBS_MESSAGE_BUS_PUBLISH_INVALID;
    return enqueue(queue, payload, payload_size, {source, source_size}, OBS_RECEIVER_EVENT_UNKNOWN,
        OBS_RECEIVER_TRANSPORT_UNKNOWN, OBS_RECEIVER_PROTOCOL_UNKNOWN, received,
        {}, OBS_RECEIVER_PAYLOAD_UNKNOWN, true);
}

int bus_publish(void *context, const void *data, size_t size) noexcept
{
    if (!context || !size) return 0;
    auto &p = *static_cast<publisher_context *>(context);
    return bus_enqueue(*p.queue, data, size, p.source, OBS_RECEIVER_EVENT_UNKNOWN,
        OBS_RECEIVER_TRANSPORT_UNKNOWN, OBS_RECEIVER_PROTOCOL_UNKNOWN, bus_receipt_time(),
        {}, OBS_RECEIVER_PAYLOAD_UNKNOWN, true);
}

uint64_t bus_drops(bus_queue &q)
{
    const std::lock_guard lock(q.mutex);
    return q.drops;
}

void bus_start(bus_queue &q) { const std::lock_guard lock(q.mutex); q.running = true; }
void bus_stop(bus_queue &q)
{
    const std::lock_guard lock(q.mutex);
    q.running = false;
    q.messages.clear();
}
std::deque<bus_message> bus_take(bus_queue &q)
{
    const std::lock_guard lock(q.mutex);
    std::deque<bus_message> batch;
    batch.swap(q.messages);
    return batch;
}
static bool valid_endpoint(uint32_t transport, const char *endpoint)
{
    if (transport == OBS_MESSAGE_BUS_NATIVE) return true;
    return transport == OBS_MESSAGE_BUS_NNG && endpoint &&
        (!strncmp(endpoint, "tcp://", 6) || !strncmp(endpoint, "ipc://", 6));
}
bool bus_valid_sender(const obs_message_bus_sender_v1 *s)
{
    return s && s->version == OBS_MESSAGE_BUS_VERSION && s->struct_size >= sizeof(*s) &&
        s->id && *s->id && valid_endpoint(s->transport, s->endpoint) &&
        (s->transport != OBS_MESSAGE_BUS_NATIVE || (s->attach && s->detach));
}
bool bus_valid_receiver(const obs_message_bus_receiver_v1 *r)
{
    return r && r->version == OBS_MESSAGE_BUS_VERSION && r->struct_size >= sizeof(*r) &&
        r->id && *r->id && valid_endpoint(r->transport, r->endpoint) &&
        (r->transport != OBS_MESSAGE_BUS_NATIVE || r->receive);
}
void bus_deliver(const bus_message &message,
    std::span<const obs_message_bus_receiver_v1 *const> receivers)
{
    const obs_message_bus_message_v1 view{message.data.data(), message.data.size(), message.source.c_str()};
    for (const auto *receiver : receivers) {
        try {
            receiver->receive(&view);
        } catch (...) {
        }
    }
}
