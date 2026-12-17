#include "bus.hpp"
#include "transport.hpp"
#include "requests.hpp"
#include "receiver.hpp"
#include "http.hpp"
#include "local-inputs.hpp"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/bmem.h>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <algorithm>

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("OBSMessageBus")
MODULE_EXPORT const char *obs_module_description(void)
{
    return "C ABI message routing for OBS plugins, NNG IPC and network endpoints";
}

struct native_sender {
    const obs_message_bus_sender_v1 *api;
    std::unique_ptr<publisher_context> publisher;
    bool attached = false;
};
struct bus_state {
    explicit bus_state(bus_queue &ingress) : queue(ingress) {}
    bus_queue &queue;
    receiver_broker broker;
    QPointer<QWidget> dock;
    QPointer<QTimer> timer;
    QLineEdit *ingress = nullptr, *egress = nullptr, *requests = nullptr;
    QLineEdit *udp = nullptr, *osc = nullptr, *http = nullptr, *shared = nullptr;
    QLabel *status = nullptr;
    std::unique_ptr<QSettings> settings;
    std::vector<native_sender> senders;
    std::vector<const obs_message_bus_receiver_v1 *> receivers;
    std::vector<const obs_message_bus_ack_receiver_v1 *> ack_receivers;
    std::vector<bus_socket> inputs, outputs;
    bus_socket ingress_socket, egress_socket, request_socket;
    std::unique_ptr<QUdpSocket> udp_socket, osc_socket;
    std::unique_ptr<nng_http_server, bus_http_deleter> http_server;
    std::unique_ptr<shared_input> shared_queue;
    QString udp_endpoint, osc_endpoint, http_endpoint, shared_key;
    bool discovered = false, stopped = false;
    uint64_t delivered = 0, send_drops = 0;
    uint64_t reported_drops = 0, reported_failures = 0, next_report_ns = 0;
    size_t poll_cursor = 0;
};
// This queue lives with the exported function. Closing it serializes with
// queue writes, and later calls can still check availability until unload.
static bus_queue ingress_queue;
static std::unique_ptr<bus_state> app;
static std::atomic<const obs_receiver_api_v1 *> published_api{nullptr};
static constexpr const char *dock_id = "obs-message-bus";

MODULE_EXPORT const obs_receiver_api_v1 *OBS_RECEIVER_CALL obs_receiver_get_api_v1(void) noexcept
{
    return published_api.load();
}

MODULE_EXPORT int32_t OBS_MESSAGE_BUS_PUBLISH_CALL obs_message_bus_publish_v1(
    const char *source, uint32_t source_size, const void *payload, uint32_t payload_size) noexcept
{
    return bus_publish_direct(ingress_queue, source, source_size, payload, payload_size);
}

static void report_error(const char *operation, int rc)
{
    blog(LOG_WARNING, "[message-bus] %s: %s", operation, nng_strerror(rc));
}

static bool apply_endpoints(bus_state &s)
{
    // Construct both replacements before committing; retain working sockets if
    // an edited endpoint fails. Unchanged URLs reuse the bound socket.
    const auto in = s.ingress->text().trimmed().toUtf8();
    const auto out = s.egress->text().trimmed().toUtf8();
    const auto req = s.requests->text().trimmed().toUtf8();
    bus_socket next_in, next_out, next_req;
    const bool change_in = s.ingress_socket.source != in.constData();
    const bool change_out = s.egress_socket.source != out.constData();
    const bool change_req = s.request_socket.source != req.constData();
    for (const auto &url : {in, out, req}) {
        if (!url.isEmpty() && !url.startsWith("tcp://") && !url.startsWith("ipc://")) {
            s.status->setText("Use tcp:// or ipc:// endpoints, or leave blank for native only.");
            return false;
        }
    }
    int rc = 0;
    if (change_in && !in.isEmpty()) rc = bus_open_socket(next_in, socket_role::pull, in.constData(), true);
    if (!rc && change_out && !out.isEmpty()) rc = bus_open_socket(next_out, socket_role::pub, out.constData(), true);
    if (!rc && change_req && !req.isEmpty()) rc = bus_open_socket(next_req, socket_role::rep, req.constData(), true);
    if (rc) { s.status->setText(QString("NNG endpoint failed: %1").arg(nng_strerror(rc))); return false; }

    const auto udp = s.udp->text().trimmed();
    const auto osc = s.osc->text().trimmed();
    const auto http = s.http->text().trimmed();
    const auto shared = s.shared->text().trimmed();
    std::unique_ptr<QUdpSocket> next_udp, next_osc;
    std::unique_ptr<nng_http_server, bus_http_deleter> next_http;
    std::unique_ptr<shared_input> next_shared;
    QString error;
    if (udp != s.udp_endpoint && !udp.isEmpty()) {
        next_udp = bus_open_udp(udp, error);
        if (!next_udp) { s.status->setText("UDP: " + error); return false; }
    }
    if (osc != s.osc_endpoint && !osc.isEmpty()) {
        next_osc = bus_open_udp(osc, error);
        if (!next_osc) { s.status->setText("OSC: " + error); return false; }
    }
    if (shared != s.shared_key && !shared.isEmpty()) {
        next_shared = std::make_unique<shared_input>(shared);
        if (!next_shared->open()) { s.status->setText("Shared memory: " + next_shared->error()); return false; }
    }
    if (http != s.http_endpoint && !http.isEmpty()) {
        nng_http_server *server = nullptr;
        rc = bus_open_http(&server, http.toUtf8().constData(), s.queue);
        if (rc) { s.status->setText(QString("HTTP endpoint failed: %1").arg(nng_strerror(rc))); return false; }
        next_http.reset(server);
    }
    if (change_in) s.ingress_socket = std::move(next_in);
    if (change_out) s.egress_socket = std::move(next_out);
    if (change_req) s.request_socket = std::move(next_req);
    if (udp != s.udp_endpoint) s.udp_socket = std::move(next_udp);
    if (osc != s.osc_endpoint) s.osc_socket = std::move(next_osc);
    if (http != s.http_endpoint) s.http_server = std::move(next_http);
    if (shared != s.shared_key) s.shared_queue = std::move(next_shared);
    s.udp_endpoint = udp;
    s.osc_endpoint = osc;
    s.http_endpoint = http;
    s.shared_key = shared;
    s.settings->setValue("ingress", QString::fromUtf8(in));
    s.settings->setValue("egress", QString::fromUtf8(out));
    s.settings->setValue("requests", QString::fromUtf8(req));
    s.settings->setValue("udp", udp);
    s.settings->setValue("osc", osc);
    s.settings->setValue("http", http);
    s.settings->setValue("shared", shared);
    s.settings->sync();
    s.status->setText(s.settings->status() == QSettings::NoError ?
        "Endpoints applied. Native routing is always available." : "Endpoints applied; settings could not be saved.");
    return true;
}

static void discover(void *, obs_module_t *module) try
{
    auto &s = *app;
    void *lib = obs_get_module_lib(module);
    if (!lib) return;
    auto get_ack_receiver = reinterpret_cast<obs_message_bus_get_ack_receiver_fn>(
        os_dlsym(lib, "obs_message_bus_get_ack_receiver"));
    if (get_ack_receiver) {
        const auto *r = get_ack_receiver(OBS_MESSAGE_BUS_VERSION);
        if (bus_valid_ack_receiver(r)) s.ack_receivers.push_back(r);
        else blog(LOG_WARNING, "[message-bus] Invalid acknowledged receiver in %s", obs_get_module_name(module));
    }
    auto get_receiver = reinterpret_cast<obs_message_bus_get_receiver_fn>(
        os_dlsym(lib, "obs_message_bus_get_receiver"));
    auto get_sender = reinterpret_cast<obs_message_bus_get_sender_fn>(
        os_dlsym(lib, "obs_message_bus_get_sender"));
    if (get_receiver && !os_dlsym(lib, OBS_RECEIVER_CONSUMER_CONNECT_SYMBOL)) {
        const auto *r = get_receiver(OBS_MESSAGE_BUS_VERSION);
        if (!bus_valid_receiver(r)) {
            blog(LOG_WARNING, "[message-bus] Invalid receiver API in %s", obs_get_module_name(module));
        } else if (r->transport == OBS_MESSAGE_BUS_NATIVE) {
            s.receivers.push_back(r);
        } else {
            bus_socket socket;
            if (int rc = bus_open_socket(socket, socket_role::push, r->endpoint, false)) report_error(r->id, rc);
            else s.outputs.push_back(std::move(socket));
        }
    }
    if (get_sender) {
        const auto *p = get_sender(OBS_MESSAGE_BUS_VERSION);
        if (!bus_valid_sender(p)) {
            blog(LOG_WARNING, "[message-bus] Invalid sender API in %s", obs_get_module_name(module));
        } else if (p->transport == OBS_MESSAGE_BUS_NATIVE) {
            s.senders.push_back({p, std::make_unique<publisher_context>(publisher_context{&s.queue, p->id})});
        } else {
            bus_socket socket;
            if (int rc = bus_open_socket(socket, socket_role::pull, p->endpoint, false)) report_error(p->id, rc);
            else { socket.source = p->id; s.inputs.push_back(std::move(socket)); }
        }
    }
}
catch (...)
{
    blog(LOG_WARNING, "[message-bus] Legacy discovery failed in %s", obs_get_module_name(module));
}

static void discover_consumer(void *context, obs_module_t *module)
{
    void *lib = obs_get_module_lib(module);
    if (!lib) return;
    const auto connect = reinterpret_cast<obs_receiver_consumer_connect_fn_v1>(
        os_dlsym(lib, OBS_RECEIVER_CONSUMER_CONNECT_SYMBOL));
    if (!connect) return;
    const auto *api = static_cast<receiver_broker *>(context)->api();
    const auto status = receiver_connect(connect, api);
    if (status != OBS_RECEIVER_OK && status != OBS_RECEIVER_ERROR_UNAVAILABLE)
        blog(LOG_WARNING, "[message-bus] Receiver ABI connect in %s returned %d", obs_get_module_name(module), status);
}

static void pump(bus_state &s)
{
    if (!s.discovered || s.stopped) return;
    if (s.request_socket.open) bus_poll_requests(s.request_socket, s.ack_receivers);
    // Reserve a share of a tick for each configured non-NNG input.
    int budget = 256 - (s.udp_socket ? 32 : 0) - (s.osc_socket ? 32 : 0) - (s.shared_queue ? 16 : 0);
    const size_t input_count = s.inputs.size() + (s.ingress_socket.open ? 1 : 0);
    for (size_t visited = 0; visited < input_count && budget > 0; ++visited) {
        const size_t index = s.poll_cursor++ % input_count;
        auto &input = index < s.inputs.size() ? s.inputs[index] : s.ingress_socket;
        int allowance = std::min(32, budget);
        const int initial = allowance;
        bus_poll(input, s.queue, allowance);
        budget -= initial - allowance;
    }
    if (s.udp_socket) bus_poll_udp(*s.udp_socket, s.queue, false);
    if (s.osc_socket) bus_poll_udp(*s.osc_socket, s.queue, true);
    if (s.shared_queue) s.shared_queue->poll(s.queue);
    // Snapshot prevents a receiver republishing from creating recursive or
    // unbounded dispatch in this UI turn. New messages wait for the next tick.
    auto batch = bus_take(s.queue);
    for (const auto &message : batch) {
        s.broker.dispatch(message);
        if (message.legacy) {
            bus_deliver(message, s.receivers);
            for (auto &output : s.outputs) if (bus_send(output, message)) ++s.send_drops;
            if (s.egress_socket.open && bus_send(s.egress_socket, message)) ++s.send_drops;
        }
        ++s.delivered;
    }
    const auto now = bus_receipt_time();
    if (now >= s.next_report_ns) {
        const auto drops = bus_drops(s.queue);
        const auto failures = s.broker.failures();
        if (s.reported_drops != drops || s.reported_failures != failures)
            blog(LOG_WARNING, "[message-bus] Ingress drops: %llu, receiver callback failures: %llu (totals)",
                static_cast<unsigned long long>(drops), static_cast<unsigned long long>(failures));
        s.reported_drops = drops;
        s.reported_failures = failures;
        s.next_report_ns = now + 5'000'000'000;
        s.dock->setToolTip(QString("%1 native senders, %2 legacy receivers; %3 routed, %4 ingress drops, %5 NNG send drops")
            .arg(s.senders.size()).arg(s.receivers.size()).arg(s.delivered).arg(drops).arg(s.send_drops));
    }
}

static void stop_bus()
{
    if (!app || app->stopped) return;
    auto &s = *app;
    s.stopped = true;
    if (s.timer) s.timer->stop();
    // Reject new posts first, then join producers while publisher contexts and
    // all DLLs still exist. No callbacks are retained after frontend EXIT.
    bus_stop(s.queue);
    published_api.store(nullptr);
    s.broker.stop();
    for (auto &sender : s.senders) {
        if (!sender.attached) continue;
        try {
            sender.api->detach();
        } catch (...) {
            blog(LOG_WARNING, "[message-bus] Native sender %s threw during detach", sender.api->id);
        }
    }
    s.senders.clear(); s.receivers.clear(); s.ack_receivers.clear();
    s.inputs.clear(); s.outputs.clear();
    s.ingress_socket = {}; s.egress_socket = {}; s.request_socket = {};
    s.udp_socket.reset(); s.osc_socket.reset(); s.http_server.reset(); s.shared_queue.reset();
}
static void frontend_event(enum obs_frontend_event event, void *)
{
    if (event == OBS_FRONTEND_EVENT_EXIT) stop_bus();
    if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && app && app->discovered && !app->stopped)
        obs_enum_modules(discover_consumer, &app->broker);
}

bool obs_module_load(void)
{
    app = std::make_unique<bus_state>(ingress_queue);
    auto &s = *app;
    char *path = obs_module_config_path("settings.ini");
    const auto config_path = QString::fromUtf8(path); bfree(path);
    QDir().mkpath(QFileInfo(config_path).absolutePath());
    s.settings = std::make_unique<QSettings>(config_path, QSettings::IniFormat);
    s.dock = new QWidget;
    auto *layout = new QVBoxLayout(s.dock);
    auto *help = new QLabel("Plugin discovery and native delivery are automatic. External producers use NNG PUSH, acknowledged requests use NNG REQ, and listeners use NNG SUB. Blank endpoints disable external transport.");
    help->setWordWrap(true); layout->addWidget(help);
    auto *form = new QFormLayout;
    s.ingress = new QLineEdit(s.settings->value("ingress", "tcp://127.0.0.1:4456").toString());
    s.egress = new QLineEdit(s.settings->value("egress", "").toString());
    s.requests = new QLineEdit(s.settings->value("requests", "tcp://127.0.0.1:4457").toString());
    s.udp = new QLineEdit(s.settings->value("udp").toString());
    s.osc = new QLineEdit(s.settings->value("osc").toString());
    s.http = new QLineEdit(s.settings->value("http").toString());
    s.shared = new QLineEdit(s.settings->value("shared").toString());
    s.udp->setPlaceholderText("udp://127.0.0.1:9000");
    s.osc->setPlaceholderText("udp://127.0.0.1:9001");
    s.http->setPlaceholderText("http://127.0.0.1:9002");
    s.shared->setPlaceholderText("obs-message-bus");
    form->addRow("NNG PULL listen", s.ingress); form->addRow("NNG PUB listen", s.egress);
    form->addRow("NNG REP listen (ACK)", s.requests);
    form->addRow("UDP listen", s.udp);
    form->addRow("OSC over UDP listen", s.osc);
    form->addRow("HTTP POST listen", s.http);
    form->addRow("Shared memory key", s.shared);
    layout->addLayout(form);
    auto *apply = new QPushButton("Apply transport settings"); layout->addWidget(apply);
    s.status = new QLabel("Waiting for plugin discovery…");
    s.status->setWordWrap(true); s.status->setTextFormat(Qt::PlainText); layout->addWidget(s.status);
    layout->addStretch();
    QObject::connect(apply, &QPushButton::clicked, s.dock, [] { if (app && !app->stopped) apply_endpoints(*app); });
    s.timer = new QTimer(s.dock); s.timer->setInterval(10);
    QObject::connect(s.timer, &QTimer::timeout, s.dock, [] { if (app) pump(*app); });
    if (!obs_frontend_add_dock_by_id(dock_id, "OBS Message Bus", s.dock)) {
        delete s.dock; app.reset(); return false;
    }
    obs_frontend_add_event_callback(frontend_event, nullptr);
    return true;
}

void obs_module_post_load(void)
{
    if (!app || app->stopped) return;
    auto &s = *app;
    if (s.discovered) {
        obs_enum_modules(discover_consumer, &s.broker);
        return;
    }
    obs_enum_modules(discover, nullptr);
    s.discovered = true;
    bus_start(s.queue);
    s.broker.start();
    published_api.store(s.broker.api());
    obs_enum_modules(discover_consumer, &s.broker);
    // Attach only after the complete receiver set exists, independent of load order.
    for (auto &sender : s.senders) {
        const obs_message_bus_publisher_v1 publisher{OBS_MESSAGE_BUS_VERSION,
            sizeof(obs_message_bus_publisher_v1), sender.publisher.get(), bus_publish};
        sender.attached = true;
        try {
            sender.api->attach(&publisher);
        } catch (...) {
            blog(LOG_WARNING, "[message-bus] Native sender %s threw during attach", sender.api->id);
        }
    }
    apply_endpoints(s);
    s.timer->start();
    blog(LOG_INFO, "[message-bus] Discovered %zu native senders, %zu native receivers, %zu NNG senders, %zu NNG receivers",
        s.senders.size(), s.receivers.size(), s.inputs.size(), s.outputs.size());
    blog(LOG_INFO, "[message-bus] Discovered %zu acknowledged receivers", s.ack_receivers.size());
}

void obs_module_unload(void)
{
    if (!app) return;
    stop_bus();
    obs_frontend_remove_event_callback(frontend_event, nullptr);
    obs_frontend_remove_dock(dock_id);
    delete app->dock;
    // NNG is linked statically: join its runtime workers before this DLL leaves
    // memory. Keep ingress context alive until HTTP callbacks have drained.
    nng_fini();
    app.reset();
}
