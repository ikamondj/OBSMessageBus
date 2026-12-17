#pragma once
#include "bus.hpp"

void bus_ingest_osc(bus_queue &queue, std::span<const uint8_t> packet, uint64_t received_ns) noexcept;
