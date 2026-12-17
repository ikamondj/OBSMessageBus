#include "osc.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>

namespace {
using packet_view = std::span<const uint8_t>;
using json = nlohmann::json;

std::string_view read_string(packet_view &bytes)
{
    const auto *start = reinterpret_cast<const char *>(bytes.data());
    if (bytes.empty()) return {};
    const auto *nul = static_cast<const char *>(std::memchr(start, 0, bytes.size()));
    if (!nul) return {};
    const auto length = static_cast<size_t>(nul - start);
    const size_t padded = (length + 4) & ~size_t{3};
    if (padded > bytes.size()) return {};
    for (size_t i = length; i < padded; ++i)
        if (bytes[i]) return {};
    bytes = bytes.subspan(padded);
    return {start, length};
}

template<typename T> bool read_number(packet_view &bytes, T &number)
{
    if (bytes.size() < sizeof(T)) return false;
    number = 0;
    for (const auto byte : bytes.first(sizeof(T))) number = (number << 8) | byte;
    bytes = bytes.subspan(sizeof(T));
    return true;
}

struct osc_message {
    packet_view raw;
    std::string_view address;
    std::string normalized;
};

bool decode_message(packet_view packet, std::vector<osc_message> &messages)
{
    auto remaining = packet;
    const auto address = read_string(remaining);
    if (!address.starts_with('/') || !bus_valid_utf8({
        reinterpret_cast<const uint8_t *>(address.data()), address.size()})) return false;
    auto arguments = json::array();
    std::array<json *, 9> arrays{&arguments};
    size_t nesting = 0;
    bool representable = true;
    if (!remaining.empty()) {
        const auto tags = read_string(remaining);
        if (!tags.starts_with(',')) return false;
        for (const auto tag : tags.substr(1)) {
            auto &values = *arrays[nesting];
            switch (tag) {
            case 'i':
            case 'f': {
                uint32_t bits;
                if (!read_number(remaining, bits)) return false;
                if (tag == 'i') values.push_back(std::bit_cast<int32_t>(bits));
                else if (const auto value = std::bit_cast<float>(bits); std::isfinite(value))
                    values.push_back(value);
                else representable = false;
                break;
            }
            case 'h':
            case 'd':
            case 't': {
                uint64_t bits;
                if (!read_number(remaining, bits)) return false;
                if (tag == 'h') values.push_back(std::bit_cast<int64_t>(bits));
                else if (tag == 'd' && std::isfinite(std::bit_cast<double>(bits)))
                    values.push_back(std::bit_cast<double>(bits));
                else representable = false;
                break;
            }
            case 's':
            case 'S': {
                const auto old_size = remaining.size();
                const auto value = read_string(remaining);
                if (old_size == remaining.size()) return false;
                if (bus_valid_utf8({reinterpret_cast<const uint8_t *>(value.data()), value.size()}))
                    values.push_back(value);
                else representable = false;
                break;
            }
            case 'T': values.push_back(true); break;
            case 'F': values.push_back(false); break;
            case 'N': values.push_back(nullptr); break;
            case '[':
                if (nesting + 1 == arrays.size()) return false;
                values.push_back(json::array());
                arrays[++nesting] = &values.back();
                break;
            case ']':
                if (!nesting) return false;
                --nesting;
                break;
            case 'I': representable = false; break;
            case 'b': {
                uint32_t length;
                if (!read_number(remaining, length) || length > remaining.size()) return false;
                const size_t padded = (static_cast<size_t>(length) + 3) & ~size_t{3};
                if (padded > remaining.size()) return false;
                for (const auto byte : remaining.subspan(length, padded - length))
                    if (byte) return false;
                remaining = remaining.subspan(padded);
                representable = false;
                break;
            }
            case 'c':
            case 'r':
            case 'm':
                if (remaining.size() < 4) return false;
                remaining = remaining.subspan(4);
                representable = false;
                break;
            default:
                // Unknown encoding. Preserve the entire message and its type tags.
                messages.push_back({packet, address, {}});
                return true;
            }
        }
        if (nesting || !remaining.empty()) return false;
    }
    auto payload = representable ? arguments.dump() : std::string{};
    if (payload.size() > OBS_MESSAGE_BUS_MAX_BYTES) payload.clear();
    messages.push_back({packet, address, std::move(payload)});
    return true;
}

bool decode_packet(packet_view packet, std::vector<osc_message> &messages, unsigned depth)
{
    constexpr std::string_view bundle{"#bundle\0", 8};
    if (packet.empty() || packet.size() % 4 || depth > 8 || messages.size() >= bus_queue_capacity) return false;
    const std::string_view wire(reinterpret_cast<const char *>(packet.data()), packet.size());
    if (!wire.starts_with(bundle)) return decode_message(packet, messages);
    auto bytes = packet.subspan(bundle.size());
    uint64_t timetag;
    if (!read_number(bytes, timetag)) return false;
    const auto first = messages.size();
    while (!bytes.empty()) {
        uint32_t length;
        if (!read_number(bytes, length) || length > bytes.size() ||
            !decode_packet(bytes.first(length), messages, depth + 1)) return false;
        bytes = bytes.subspan(length);
    }
    if (timetag != 1 || messages.size() == first) {
        // Preserve timing information the event ABI has no field for.
        messages.resize(first);
        messages.push_back({packet, {}, {}});
    }
    return true;
}
}

void bus_ingest_osc(bus_queue &queue, std::span<const uint8_t> packet, uint64_t received_ns) noexcept
{
    if (packet.size() > OBS_MESSAGE_BUS_MAX_BYTES) return;
    try {
        std::vector<osc_message> messages;
        if (!decode_packet(packet, messages, 0)) return;
        for (const auto &message : messages) {
            const bool binary = message.normalized.empty();
            const void *data = binary ? static_cast<const void *>(message.raw.data()) : message.normalized.data();
            bus_enqueue(queue, data, binary ? message.raw.size() : message.normalized.size(), {},
                OBS_RECEIVER_EVENT_OSC, OBS_RECEIVER_TRANSPORT_UDP, OBS_RECEIVER_PROTOCOL_OSC,
                received_ns, message.address, binary ? OBS_RECEIVER_PAYLOAD_BINARY : OBS_RECEIVER_PAYLOAD_JSON);
        }
    } catch (...) {
    }
}
