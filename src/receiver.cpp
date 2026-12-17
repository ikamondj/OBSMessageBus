#include "receiver.hpp"
#include "bus.hpp"
#include <algorithm>
#include <nlohmann/json.hpp>

bool bus_valid_utf8(std::span<const uint8_t> bytes) noexcept
{
    size_t i = 0;
    while (i < bytes.size()) {
        const uint8_t lead = bytes[i++];
        if (lead <= 0x7f) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const size_t count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (bytes.size() - i < count) return false;
        const uint8_t next = bytes[i];
        // Reject overlong encodings, surrogates, and values above U+10FFFF.
        if ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next > 0x9f) ||
            (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next > 0x8f)) return false;
        for (size_t end = i + count; i < end; ++i)
            if ((bytes[i] & 0xc0) != 0x80) return false;
    }
    return true;
}

namespace {
uint32_t payload_format(std::span<const uint8_t> bytes) noexcept
{
    if (bytes.empty()) return OBS_RECEIVER_PAYLOAD_UNKNOWN;
    if (!bus_valid_utf8(bytes) || std::ranges::find(bytes, uint8_t{0}) != bytes.end())
        return OBS_RECEIVER_PAYLOAD_BINARY;
    try {
        // JSON recognition supplies metadata only. The parser never changes bytes.
        if (nlohmann::json::accept(bytes.begin(), bytes.end())) return OBS_RECEIVER_PAYLOAD_JSON;
    } catch (...) {
    }
    return OBS_RECEIVER_PAYLOAD_UTF8;
}
}

void receiver_broker::start()
{
    const std::lock_guard lock(mutex);
    if (!stopped) ready = true;
}

const obs_receiver_api_v1 *receiver_broker::api() noexcept
{
    try {
        const std::lock_guard lock(mutex);
        return ready ? &table : nullptr;
    } catch (...) {
        return nullptr;
    }
}

void receiver_broker::notify(const subscription &entry, uint32_t state) noexcept
{
    try {
        entry.state(entry.context, state);
    } catch (...) {
        ++callback_failures;
    }
}

int32_t OBS_RECEIVER_CALL receiver_broker::subscribe(void *context,
    const obs_receiver_subscribe_desc_v1 *desc, obs_receiver_subscription_id_v1 *out_id) noexcept
{
    if (out_id) *out_id = 0;
    if (!context || !desc || !out_id) return OBS_RECEIVER_ERROR_INVALID;
    constexpr auto prefix = offsetof(obs_receiver_subscribe_desc_v1, on_state) + sizeof(desc->on_state);
    if (desc->header.struct_size < prefix || desc->header.abi_major != OBS_RECEIVER_ABI_MAJOR)
        return OBS_RECEIVER_ERROR_INCOMPATIBLE;
    if (desc->header.reserved || !desc->on_event || !desc->on_state) return OBS_RECEIVER_ERROR_INVALID;

    auto &broker = *static_cast<receiver_broker *>(context);
    try {
        std::unique_lock lock(broker.mutex);
        if (!broker.ready) return OBS_RECEIVER_ERROR_UNAVAILABLE;
        auto slot = std::ranges::find(broker.slots, 0, &subscription::id);
        if (slot == broker.slots.end() || !broker.next_id) return OBS_RECEIVER_ERROR_UNAVAILABLE;
        const auto id = broker.next_id++;
        *slot = {id, desc->consumer_context, desc->on_event, desc->on_state, 1};
        lock.unlock();
        broker.notify(*slot, OBS_RECEIVER_STATE_READY);
        lock.lock();
        *out_id = id;
        slot->enabled = !slot->closing && broker.ready;
        --slot->in_flight;
        broker.drained.notify_all();
        return OBS_RECEIVER_OK;
    } catch (...) {
        return OBS_RECEIVER_ERROR_INTERNAL;
    }
}

int32_t OBS_RECEIVER_CALL receiver_broker::unsubscribe(void *context,
    obs_receiver_subscription_id_v1 id) noexcept
{
    if (!context || !id) return OBS_RECEIVER_ERROR_INVALID;
    auto &broker = *static_cast<receiver_broker *>(context);
    try {
        std::unique_lock lock(broker.mutex);
        auto slot = std::ranges::find(broker.slots, id, &subscription::id);
        if (slot == broker.slots.end()) return OBS_RECEIVER_ERROR_INVALID;
        if (slot->closing) {
            broker.drained.wait(lock, [&] { return slot->id != id; });
        } else {
            slot->closing = true;
            broker.drained.wait(lock, [&] { return slot->in_flight == 0; });
            *slot = {};
            broker.drained.notify_all();
        }
        return OBS_RECEIVER_OK;
    } catch (...) {
        return OBS_RECEIVER_ERROR_INTERNAL;
    }
}

void receiver_broker::stop()
{
    std::unique_lock lock(mutex);
    ready = false;
    stopped = true;
    for (auto &slot : slots) {
        if (!slot.id) continue;
        if (slot.closing) {
            drained.wait(lock, [&] { return !slot.id; });
            continue;
        }
        slot.closing = true;
        drained.wait(lock, [&] { return slot.in_flight == 0; });
        lock.unlock();
        notify(slot, OBS_RECEIVER_STATE_DETACHED);
        lock.lock();
        slot = {};
        drained.notify_all();
    }
}

void receiver_broker::dispatch(const bus_message &message)
{
    if (message.data.size() > OBS_MESSAGE_BUS_MAX_BYTES || message.address.size() > OBS_MESSAGE_BUS_MAX_BYTES) return;
    std::array<obs_receiver_subscription_id_v1, capacity> ids{};
    {
        const std::lock_guard lock(mutex);
        if (!ready) return;
        for (size_t i = 0; i < slots.size(); ++i)
            if (slots[i].enabled && !slots[i].closing) ids[i] = slots[i].id;
    }
    if (std::ranges::all_of(ids, [](auto id) { return id == 0; })) return;
    const obs_receiver_event_v1 event{
        {sizeof(obs_receiver_event_v1), OBS_RECEIVER_ABI_MAJOR, OBS_RECEIVER_ABI_MINOR, 0},
        message.event_type, message.transport, message.protocol,
        message.format == OBS_RECEIVER_PAYLOAD_UNKNOWN ? payload_format(message.data) : message.format,
        message.received_ns, message.sequence, {message.data.data(), message.data.size()},
        {reinterpret_cast<const uint8_t *>(message.address.data()), message.address.size()}};
    for (size_t i = 0; i < ids.size(); ++i) {
        if (!ids[i]) continue;
        std::unique_lock lock(mutex);
        if (!ready) return;
        auto &slot = slots[i];
        if (slot.id != ids[i] || slot.closing) continue;
        ++slot.in_flight;
        lock.unlock();
        try {
            slot.event(slot.context, &event);
        } catch (...) {
            ++callback_failures;
        }
        lock.lock();
        --slot.in_flight;
        if (!slot.in_flight) drained.notify_all();
    }
}

int32_t receiver_connect(obs_receiver_consumer_connect_fn_v1 connect,
    const obs_receiver_api_v1 *api) noexcept
{
    if (!connect || !api) return OBS_RECEIVER_ERROR_UNAVAILABLE;
    try {
        return connect(api);
    } catch (...) {
        return OBS_RECEIVER_ERROR_INTERNAL;
    }
}
