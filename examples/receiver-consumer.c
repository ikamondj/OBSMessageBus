#include "obs_receiver_abi.h"

#if defined(_WIN32)
#define CONSUMER_EXPORT __declspec(dllexport)
#else
#define CONSUMER_EXPORT __attribute__((visibility("default")))
#endif

/* The bus dispatches on the OBS UI thread. Keep the example's connect,
 * disconnect and reads on that thread. Other dispatchers may need a lock. */
static struct {
    const obs_receiver_api_v1 *api;
    obs_receiver_subscription_id_v1 id;
    uint32_t state;
    uint64_t events;
    uint64_t last_sequence;
    uint8_t first_byte;
} consumer;

static void OBS_RECEIVER_CALL on_event(void *context, const obs_receiver_event_v1 *event)
{
    if (context != &consumer || !event ||
        event->header.struct_size < offsetof(obs_receiver_event_v1, address) + sizeof(event->address) ||
        event->header.abi_major != OBS_RECEIVER_ABI_MAJOR ||
        event->payload.size > 16384 || (event->payload.size && !event->payload.data) ||
        event->address.size > 16384 || (event->address.size && !event->address.data)) return;
    ++consumer.events;
    consumer.last_sequence = event->sequence;
    consumer.first_byte = event->payload.size ? event->payload.data[0] : 0;
}

static void OBS_RECEIVER_CALL on_state(void *context, uint32_t state)
{
    if (context != &consumer) return;
    consumer.state = state;
    if (state == OBS_RECEIVER_STATE_DETACHED) {
        consumer.api = NULL;
        consumer.id = 0;
        consumer.last_sequence = 0;
        consumer.first_byte = 0;
    }
}

CONSUMER_EXPORT int32_t OBS_RECEIVER_CALL obs_receiver_consumer_connect_v1(const obs_receiver_api_v1 *api)
{
    if (!api) return OBS_RECEIVER_ERROR_UNAVAILABLE;
    if (api->header.struct_size < offsetof(obs_receiver_api_v1, unsubscribe) + sizeof(api->unsubscribe) ||
        api->header.abi_major != OBS_RECEIVER_ABI_MAJOR) return OBS_RECEIVER_ERROR_INCOMPATIBLE;
    if (!api->subscribe || !api->unsubscribe) return OBS_RECEIVER_ERROR_INVALID;
    if (consumer.id) return api == consumer.api ? OBS_RECEIVER_OK : OBS_RECEIVER_ERROR_UNAVAILABLE;

    const obs_receiver_subscribe_desc_v1 desc = {
        {sizeof(desc), OBS_RECEIVER_ABI_MAJOR, OBS_RECEIVER_ABI_MINOR, 0},
        &consumer, on_event, on_state
    };
    consumer.api = api;
    const int32_t status = api->subscribe(api->receiver_context, &desc, &consumer.id);
    if (status != OBS_RECEIVER_OK) consumer.api = NULL;
    return status;
}

/* Call from the consumer's module teardown before destroying its context. */
int32_t example_receiver_disconnect(void)
{
    if (consumer.id) {
        const int32_t result = consumer.api->unsubscribe(consumer.api->receiver_context, consumer.id);
        if (result != OBS_RECEIVER_OK) return result;
    }
    on_state(&consumer, OBS_RECEIVER_STATE_DETACHED);
    return OBS_RECEIVER_OK;
}

uint64_t example_receiver_event_count(void) { return consumer.events; }
uint32_t example_receiver_state(void) { return consumer.state; }
