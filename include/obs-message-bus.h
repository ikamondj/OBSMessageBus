#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OBS_MESSAGE_BUS_VERSION 1u
#define OBS_MESSAGE_BUS_MAX_BYTES 16384u
#define OBS_MESSAGE_BUS_NATIVE 0u
#define OBS_MESSAGE_BUS_NNG 1u

#if defined(_WIN32)
#define OBS_MESSAGE_BUS_EXPORT __declspec(dllexport)
#else
#define OBS_MESSAGE_BUS_EXPORT __attribute__((visibility("default")))
#endif

/* Export either or both getter symbols below from an OBS plugin. Descriptors
 * and strings have static lifetime. Unknown versions return NULL. No allocator,
 * Qt, STL object, exception, or ownership crosses this ABI.
 *
 * Native publish is thread safe and copies bytes before returning. 1 means
 * queued, 0 means invalid input, full queue, or stopped. Delivery is best effort,
 * on the OBS UI thread, after discovery, never recursively inside publish.
 * Messages are opaque bytes; receivers decide schema/filtering. source is a
 * UTF-8 sender ID or endpoint, set by the bus, not by the payload.
 */
struct obs_message_bus_message_v1 {
    const void *data;
    size_t size;
    const char *source;
};

struct obs_message_bus_publisher_v1 {
    uint32_t version;
    uint32_t struct_size;
    void *context;
    int (*publish)(void *context, const void *data, size_t size);
};

struct obs_message_bus_sender_v1 {
    uint32_t version;
    uint32_t struct_size;
    const char *id;
    uint32_t transport;
    /* NNG: bus dials this PUSH listener with a PULL socket. tcp:// or ipc://.
     * Native: endpoint is NULL, attach/detach are required. */
    const char *endpoint;
    /* Copy the publisher table; it is borrowed for this call only. attach may
     * publish immediately. detach must stop/join all publishers and discard the
     * table before returning. Both run on the UI thread. Never throw. */
    void (*attach)(const struct obs_message_bus_publisher_v1 *publisher);
    void (*detach)(void);
};

struct obs_message_bus_receiver_v1 {
    uint32_t version;
    uint32_t struct_size;
    const char *id;
    uint32_t transport;
    /* NNG: bus dials this PULL listener with a PUSH socket. */
    const char *endpoint;
    /* Native: borrowed message/data/source valid only during this call.
     * Copy to retain. Must return promptly and never throw. May publish.
     * No dynamic unloading: stop bus on frontend EXIT before module unload. */
    void (*receive)(const struct obs_message_bus_message_v1 *message);
};

typedef const struct obs_message_bus_sender_v1 *(*obs_message_bus_get_sender_fn)(uint32_t);
typedef const struct obs_message_bus_receiver_v1 *(*obs_message_bus_get_receiver_fn)(uint32_t);

/* Optional end-to-end request/reply receiver. Independent additive v1 API;
 * existing broadcast receivers and publishers remain binary compatible.
 * request_id is a producer-generated UUID, reused on retries. A receiver must
 * deduplicate IDs, and return ACCEPTED only after its own acceptance contract
 * is satisfied. RETRY is transient (e.g. idle output or disk failure).
 * The call and all borrowed pointers are limited to the OBS UI thread. */
#define OBS_MESSAGE_BUS_ACCEPTED 0u
#define OBS_MESSAGE_BUS_RETRY 1u
#define OBS_MESSAGE_BUS_REJECTED 2u
#define OBS_MESSAGE_BUS_NO_RECEIVER 3u
struct obs_message_bus_request_v1 {
    struct obs_message_bus_message_v1 message;
    const char *request_id;
};
struct obs_message_bus_ack_receiver_v1 {
    uint32_t version;
    uint32_t struct_size;
    const char *id;
    uint32_t (*receive)(const struct obs_message_bus_request_v1 *request);
};
typedef const struct obs_message_bus_ack_receiver_v1 *(*obs_message_bus_get_ack_receiver_fn)(uint32_t);
OBS_MESSAGE_BUS_EXPORT const struct obs_message_bus_ack_receiver_v1 *obs_message_bus_get_ack_receiver(uint32_t version);

OBS_MESSAGE_BUS_EXPORT const struct obs_message_bus_sender_v1 *obs_message_bus_get_sender(uint32_t version);
OBS_MESSAGE_BUS_EXPORT const struct obs_message_bus_receiver_v1 *obs_message_bus_get_receiver(uint32_t version);

#ifdef __cplusplus
}
#endif
