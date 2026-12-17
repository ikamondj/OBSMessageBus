#pragma once

#include "bus.hpp"
#include <nng/nng.h>
#include <nng/supplemental/http/http.h>

struct bus_http_deleter {
    void operator()(nng_http_server *server) const noexcept;
};

int bus_open_http(nng_http_server **server, const char *url, bus_queue &queue);
