#include "obs-message-bus.h"
#include "obs_message_bus_publish.h"
#include <stddef.h>
_Static_assert(offsetof(struct obs_message_bus_sender_v1, version) == 0, "ABI prefix");
_Static_assert(offsetof(struct obs_message_bus_receiver_v1, struct_size) == 4, "ABI prefix");
_Static_assert(OBS_MESSAGE_BUS_PUBLISH_MAX_PAYLOAD == OBS_MESSAGE_BUS_MAX_BYTES, "Shared ingress limit");
int abi_c_test(void) { return OBS_MESSAGE_BUS_VERSION == 1u; }
