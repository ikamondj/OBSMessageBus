#ifndef OBS_RECEIVER_ABI_H
#define OBS_RECEIVER_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define OBS_RECEIVER_CALL __cdecl
#else
#define OBS_RECEIVER_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define OBS_RECEIVER_ABI_MAJOR 1u
#define OBS_RECEIVER_ABI_MINOR 0u
#define OBS_RECEIVER_GET_API_SYMBOL "obs_receiver_get_api_v1"
#define OBS_RECEIVER_CONSUMER_CONNECT_SYMBOL "obs_receiver_consumer_connect_v1"

#define OBS_RECEIVER_OK                       0
#define OBS_RECEIVER_ERROR_INVALID           -1
#define OBS_RECEIVER_ERROR_INCOMPATIBLE      -2
#define OBS_RECEIVER_ERROR_UNAVAILABLE       -3
#define OBS_RECEIVER_ERROR_INTERNAL          -4

/* Event categories: stable numbered constants, not ABI-sized C/C++ enums. */
#define OBS_RECEIVER_EVENT_UNKNOWN           0u
#define OBS_RECEIVER_EVENT_OSC               1u
#define OBS_RECEIVER_EVENT_TCP               2u
#define OBS_RECEIVER_EVENT_HTTP              3u
#define OBS_RECEIVER_EVENT_UDP               4u
#define OBS_RECEIVER_EVENT_NAMED_PIPE        5u
#define OBS_RECEIVER_EVENT_SHARED_MEMORY     6u

#define OBS_RECEIVER_TRANSPORT_UNKNOWN       0u
#define OBS_RECEIVER_TRANSPORT_TCP           1u
#define OBS_RECEIVER_TRANSPORT_UDP           2u
#define OBS_RECEIVER_TRANSPORT_NAMED_PIPE    3u
#define OBS_RECEIVER_TRANSPORT_SHARED_MEMORY 4u

#define OBS_RECEIVER_PROTOCOL_UNKNOWN        0u
#define OBS_RECEIVER_PROTOCOL_RAW            1u
#define OBS_RECEIVER_PROTOCOL_OSC            2u
#define OBS_RECEIVER_PROTOCOL_HTTP           3u

#define OBS_RECEIVER_PAYLOAD_UNKNOWN         0u
#define OBS_RECEIVER_PAYLOAD_UTF8            1u
#define OBS_RECEIVER_PAYLOAD_JSON            2u
#define OBS_RECEIVER_PAYLOAD_BINARY          3u

#define OBS_RECEIVER_STATE_UNAVAILABLE       0u
#define OBS_RECEIVER_STATE_READY             1u
#define OBS_RECEIVER_STATE_DETACHED          2u

typedef uint64_t obs_receiver_subscription_id_v1; /* 0 is invalid. */

typedef struct obs_receiver_header_v1 {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
} obs_receiver_header_v1;

typedef struct obs_receiver_bytes_v1 {
    const uint8_t *data;
    uint64_t size;
} obs_receiver_bytes_v1;

typedef struct obs_receiver_event_v1 {
    obs_receiver_header_v1 header;
    uint32_t event_type;
    uint32_t transport;
    uint32_t protocol;
    uint32_t payload_format;
    uint64_t received_monotonic_ns;
    uint64_t sequence;
    obs_receiver_bytes_v1 payload;
    obs_receiver_bytes_v1 address;
} obs_receiver_event_v1;

typedef void (OBS_RECEIVER_CALL *obs_receiver_on_event_v1)(
    void *consumer_context, const obs_receiver_event_v1 *event);

typedef void (OBS_RECEIVER_CALL *obs_receiver_on_state_v1)(
    void *consumer_context, uint32_t state);

typedef struct obs_receiver_subscribe_desc_v1 {
    obs_receiver_header_v1 header;
    void *consumer_context;
    obs_receiver_on_event_v1 on_event;
    obs_receiver_on_state_v1 on_state;
} obs_receiver_subscribe_desc_v1;

typedef int32_t (OBS_RECEIVER_CALL *obs_receiver_subscribe_v1)(
    void *receiver_context, const obs_receiver_subscribe_desc_v1 *desc,
    obs_receiver_subscription_id_v1 *out_id);

typedef int32_t (OBS_RECEIVER_CALL *obs_receiver_unsubscribe_v1)(
    void *receiver_context, obs_receiver_subscription_id_v1 id);

typedef struct obs_receiver_api_v1 {
    obs_receiver_header_v1 header;
    void *receiver_context;
    obs_receiver_subscribe_v1 subscribe;
    obs_receiver_unsubscribe_v1 unsubscribe;
} obs_receiver_api_v1;

/* Exported by Receiver: const obs_receiver_api_v1 *obs_receiver_get_api_v1(void); */
typedef const obs_receiver_api_v1 *(OBS_RECEIVER_CALL *obs_receiver_get_api_fn_v1)(void);

/* Exported by each consumer: int32_t obs_receiver_consumer_connect_v1(const obs_receiver_api_v1 *api); */
typedef int32_t (OBS_RECEIVER_CALL *obs_receiver_consumer_connect_fn_v1)(
    const obs_receiver_api_v1 *api);

#ifdef __cplusplus
}
#endif
#endif
