// Add to an OBS plugin and include OBSMessageBus/include. No bus link library.
#include "obs-message-bus.h"
#include <mutex>

static std::mutex publisher_mutex;
static obs_message_bus_publisher_v1 publisher{};

static void attach(const obs_message_bus_publisher_v1 *api)
{
    const std::lock_guard lock(publisher_mutex);
    publisher = *api;
}
static void detach()
{
    // Real producers must also stop/join any worker that could still call into
    // the bus. This mutex covers each in-flight call and clears the borrowed API.
    const std::lock_guard lock(publisher_mutex);
    publisher = {};
}
extern "C" OBS_MESSAGE_BUS_EXPORT const obs_message_bus_sender_v1 *obs_message_bus_get_sender(uint32_t version)
{
    static const obs_message_bus_sender_v1 api{OBS_MESSAGE_BUS_VERSION, sizeof(api),
        "example-native-producer", OBS_MESSAGE_BUS_NATIVE, nullptr, attach, detach};
    return version == OBS_MESSAGE_BUS_VERSION ? &api : nullptr;
}
int example_publish_native_message()
{
    constexpr char payload[] = "Hello from OBS Message Bus";
    const std::lock_guard lock(publisher_mutex);
    return publisher.publish ? publisher.publish(publisher.context, payload, sizeof(payload) - 1) : 0;
}
// Also call detach() from this producer's unload path as a defensive fallback.
