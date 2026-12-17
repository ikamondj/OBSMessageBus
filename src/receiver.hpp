#pragma once

#include "obs_receiver_abi.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>

struct bus_message;

class receiver_broker {
public:
    // Lifecycle changes and discovery take place on the OBS control thread.
    void start();
    void stop();
    const obs_receiver_api_v1 *api() noexcept;
    void dispatch(const bus_message &message);
    uint64_t failures() const noexcept { return callback_failures.load(); }

private:
    struct subscription {
        obs_receiver_subscription_id_v1 id = 0;
        void *context = nullptr;
        obs_receiver_on_event_v1 event = nullptr;
        obs_receiver_on_state_v1 state = nullptr;
        size_t in_flight = 0;
        bool enabled = false;
        bool closing = false;
    };
    static constexpr size_t capacity = 64;
    std::mutex mutex;
    std::condition_variable drained;
    std::array<subscription, capacity> slots{};
    obs_receiver_subscription_id_v1 next_id = 1;
    bool ready = false;
    bool stopped = false;
    std::atomic<uint64_t> callback_failures{0};

    static int32_t OBS_RECEIVER_CALL subscribe(void *, const obs_receiver_subscribe_desc_v1 *,
        obs_receiver_subscription_id_v1 *) noexcept;
    static int32_t OBS_RECEIVER_CALL unsubscribe(void *, obs_receiver_subscription_id_v1) noexcept;
    const obs_receiver_api_v1 table{{sizeof(table), OBS_RECEIVER_ABI_MAJOR, OBS_RECEIVER_ABI_MINOR, 0},
        this, subscribe, unsubscribe};
    void notify(const subscription &entry, uint32_t state) noexcept;
};

int32_t receiver_connect(obs_receiver_consumer_connect_fn_v1 connect,
    const obs_receiver_api_v1 *api) noexcept;
