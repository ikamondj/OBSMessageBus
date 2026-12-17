#include "http.hpp"
#include <memory>

namespace {
void receive_http(nng_aio *aio) noexcept
{
    auto *request = static_cast<nng_http_req *>(nng_aio_get_input(aio, 0));
    auto *handler = static_cast<nng_http_handler *>(nng_aio_get_input(aio, 1));
    auto &queue = *static_cast<bus_queue *>(nng_http_handler_get_data(handler));
    const auto received = bus_receipt_time();
    const std::string_view target = nng_http_req_get_uri(request);
    const auto path = target.substr(0, target.find('?'));
    void *body = nullptr;
    size_t size = 0;
    nng_http_req_get_data(request, &body, &size);

    uint16_t status = 400;
    if (path.starts_with('/') && bus_valid_utf8({reinterpret_cast<const uint8_t *>(path.data()), path.size()}) &&
        !nng_http_req_get_header(request, "Transfer-Encoding")) {
        status = bus_enqueue(queue, body, size, {}, OBS_RECEIVER_EVENT_HTTP, OBS_RECEIVER_TRANSPORT_TCP,
            OBS_RECEIVER_PROTOCOL_HTTP, received, path) ? 202 : 503;
    }
    nng_http_res *response = nullptr;
    int rc = nng_http_res_alloc(&response);
    if (!rc) rc = nng_http_res_set_status(response, status);
    if (!rc) rc = nng_http_res_set_header(response, "Connection", "close");
    if (!rc) rc = nng_http_res_set_header(response, "Content-Length", "0");
    if (rc) {
        if (response) nng_http_res_free(response);
    } else {
        nng_aio_set_output(aio, 0, response);
    }
    nng_aio_finish(aio, rc);
}
}

void bus_http_deleter::operator()(nng_http_server *server) const noexcept
{
    nng_http_server_stop(server);
    nng_http_server_release(server);
}

int bus_open_http(nng_http_server **out, const char *address, bus_queue &queue)
{
    nng_url *parsed = nullptr;
    int rc = nng_url_parse(&parsed, address);
    if (rc) return rc;
    const std::unique_ptr<nng_url, decltype(&nng_url_free)> url(parsed, nng_url_free);
    // Bind only a numeric loopback address. The listener is local, opt-in HTTP.
    const std::string_view host = url->u_hostname;
    const std::string_view path = url->u_path;
    if (std::string_view(url->u_scheme) != "http" || (host != "127.0.0.1" && host != "::1") ||
        (!path.empty() && path != "/") || url->u_userinfo || url->u_query || url->u_fragment)
        return NNG_EADDRINVAL;

    nng_http_server *server = nullptr;
    rc = nng_http_server_hold(&server, url.get());
    if (rc) return rc;
    std::unique_ptr<nng_http_server, decltype(&nng_http_server_release)> hold(server, nng_http_server_release);
    nng_http_handler *handler = nullptr;
    // NNG matches tree prefixes at a slash boundary, so an empty prefix
    // matches "/" and every path beneath it.
    rc = nng_http_handler_alloc(&handler, "", receive_http);
    if (rc) return rc;
    std::unique_ptr<nng_http_handler, decltype(&nng_http_handler_free)> owned(handler, nng_http_handler_free);
    if ((rc = nng_http_handler_set_method(handler, "POST")) ||
        (rc = nng_http_handler_set_tree(handler)) ||
        (rc = nng_http_handler_collect_body(handler, true, OBS_MESSAGE_BUS_MAX_BYTES)) ||
        (rc = nng_http_handler_set_data(handler, &queue, nullptr)) ||
        (rc = nng_http_server_add_handler(server, handler))) return rc;
    owned.release(); // Registration transfers ownership to the server.
    if ((rc = nng_http_server_start(server))) {
        nng_http_server_del_handler(server, handler);
        nng_http_handler_free(handler);
        return rc;
    }
    *out = hold.release();
    return rc;
}
