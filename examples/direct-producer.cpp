// Compile into an existing OBS plugin with the standard OBS frontend imports.
#include "obs_message_bus_publish.h"
#include <obs.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <mutex>

namespace {
std::mutex publisher_mutex;
obs_message_bus_publish_fn_v1 publish = nullptr;
bool frontend_registered = false; // OBS control thread only.

void find_publisher(void *context, obs_module_t *module)
{
    auto &found = *static_cast<obs_message_bus_publish_fn_v1 *>(context);
    if (found) return;
    void *lib = obs_get_module_lib(module);
    if (lib) found = reinterpret_cast<obs_message_bus_publish_fn_v1>(
        os_dlsym(lib, OBS_MESSAGE_BUS_PUBLISH_SYMBOL));
}

void refresh_publisher()
{
    obs_message_bus_publish_fn_v1 found = nullptr;
    obs_enum_modules(find_publisher, &found);
    const std::lock_guard lock(publisher_mutex);
    publish = found;
}

void close_publisher()
{
    const std::lock_guard lock(publisher_mutex);
    publish = nullptr;
}

void frontend_event(enum obs_frontend_event event, void *)
{
    if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) refresh_publisher();
    if (event == OBS_FRONTEND_EVENT_EXIT) {
        close_publisher();
        obs_frontend_remove_event_callback(frontend_event, nullptr);
        frontend_registered = false;
    }
}
}

// Call once from obs_module_post_load, on the OBS control thread.
void example_start_direct_publisher()
{
    obs_frontend_add_event_callback(frontend_event, nullptr);
    frontend_registered = true;
    refresh_publisher();
}

// Call from obs_module_unload. The plugin must also stop and join its workers
// before unloading their code.
void example_stop_direct_publisher()
{
    close_publisher();
    if (frontend_registered) {
        obs_frontend_remove_event_callback(frontend_event, nullptr);
        frontend_registered = false;
    }
}

// A worker or an OBS callback can publish. The lock covers the entire call
// so closing the publisher also waits for any call already in progress.
int32_t example_emit_direct_boss_marker()
{
    constexpr char source[] = "example-marker-source";
    constexpr char payload[] = "{\"event\":\"marker\",\"label\":\"Boss defeated\"}";
    const std::lock_guard lock(publisher_mutex);
    return publish ? publish(source, sizeof(source) - 1, payload, sizeof(payload) - 1)
                   : OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE;
}
