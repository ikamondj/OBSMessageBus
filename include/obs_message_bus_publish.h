#ifndef OBS_MESSAGE_BUS_PUBLISH_H
#define OBS_MESSAGE_BUS_PUBLISH_H

#include <stdint.h>

#ifdef _WIN32
#define OBS_MESSAGE_BUS_PUBLISH_CALL __cdecl
#else
#define OBS_MESSAGE_BUS_PUBLISH_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define OBS_MESSAGE_BUS_PUBLISH_SYMBOL "obs_message_bus_publish_v1"
#define OBS_MESSAGE_BUS_PUBLISH_MAX_PAYLOAD 16384u
#define OBS_MESSAGE_BUS_PUBLISH_MAX_SOURCE 128u

#define OBS_MESSAGE_BUS_PUBLISH_OK           0
#define OBS_MESSAGE_BUS_PUBLISH_INVALID     -1
#define OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE -2
#define OBS_MESSAGE_BUS_PUBLISH_FULL        -3
#define OBS_MESSAGE_BUS_PUBLISH_INTERNAL    -4

/* Resolve the versioned export from the loaded OBS module. Call from any
 * sender thread while that module is loaded. Source is a nonempty UTF-8
 * byte span without NUL; payload is a nonempty opaque byte span.
 * Both spans are borrowed for this call only. OK means copied and queued. */
typedef int32_t (OBS_MESSAGE_BUS_PUBLISH_CALL *obs_message_bus_publish_fn_v1)(
    const char *source, uint32_t source_size, const void *payload, uint32_t payload_size);

#ifdef __cplusplus
}
#endif
#endif
