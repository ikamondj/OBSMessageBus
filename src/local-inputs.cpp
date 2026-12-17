#include "local-inputs.hpp"
#include "osc.hpp"
#include <QUrl>
#include <array>
#include <atomic>
#include <cstring>
#include <new>

namespace {
constexpr uint32_t shared_magic = 0x4f425301;
constexpr uint32_t slot_count = 16;
struct shared_slot {
    uint32_t size;
    std::array<uint8_t, OBS_MESSAGE_BUS_MAX_BYTES> payload;
};
struct shared_ring {
    alignas(64) uint32_t version;
    alignas(64) uint32_t writer;
    alignas(64) uint32_t read;
    alignas(64) uint32_t written;
    std::array<shared_slot, slot_count> records;
};
using word = std::atomic_ref<uint32_t>;
static_assert(word::is_always_lock_free, "The shared queue requires native lock-free 32-bit atomics");
static_assert(word::required_alignment <= 64);
}

shared_input::shared_input(const QString &key) : memory(QSharedMemory::platformSafeKey(key)) {}

shared_input::~shared_input()
{
    if (memory.isAttached()) {
        auto &ring = *static_cast<shared_ring *>(memory.data());
        word(ring.version).store(0, std::memory_order_release);
    }
}

bool shared_input::open()
{
    if (memory.isAttached()) return true;
    if (!memory.create(sizeof(shared_ring))) return false;
    // New OS mappings are zero-filled; start object lifetime without writing
    // the version word until the queue is ready to be acquired by a peer.
    auto *ring = ::new (memory.data()) shared_ring;
    word(ring->version).store(shared_magic, std::memory_order_release);
    return true;
}

void shared_input::poll(bus_queue &queue)
{
    auto &ring = *static_cast<shared_ring *>(memory.data());
    uint32_t read = word(ring.read).load(std::memory_order_relaxed);
    const uint32_t written = word(ring.written).load(std::memory_order_acquire);
    if (written - read > slot_count) return;
    while (read != written) {
        const auto &slot = ring.records[read % slot_count];
        bus_enqueue(queue, slot.payload.data(), slot.size, {}, OBS_RECEIVER_EVENT_SHARED_MEMORY,
            OBS_RECEIVER_TRANSPORT_SHARED_MEMORY, OBS_RECEIVER_PROTOCOL_RAW, bus_receipt_time());
        word(ring.read).store(++read, std::memory_order_release);
    }
}

shared_writer::shared_writer(const QString &key) : memory(QSharedMemory::platformSafeKey(key)) {}

shared_writer::~shared_writer()
{
    if (claimed) {
        auto &ring = *static_cast<shared_ring *>(memory.data());
        word(ring.writer).store(0, std::memory_order_release);
    }
}

bool shared_writer::open()
{
    if (claimed) return true;
    if (!memory.attach()) return false;
    if (memory.size() >= static_cast<qsizetype>(sizeof(shared_ring))) {
        auto &ring = *static_cast<shared_ring *>(memory.data());
        if (word(ring.version).load(std::memory_order_acquire) == shared_magic) {
            uint32_t empty = 0;
            claimed = word(ring.writer).compare_exchange_strong(empty, 1, std::memory_order_acq_rel);
        }
    }
    if (!claimed) memory.detach();
    return claimed;
}

bool shared_writer::publish(std::span<const uint8_t> payload)
{
    if (!claimed || payload.size() > OBS_MESSAGE_BUS_MAX_BYTES) return false;
    auto &ring = *static_cast<shared_ring *>(memory.data());
    if (word(ring.version).load(std::memory_order_acquire) != shared_magic) return false;
    const uint32_t written = word(ring.written).load(std::memory_order_relaxed);
    if (written - word(ring.read).load(std::memory_order_acquire) >= slot_count) return false;
    auto &slot = ring.records[written % slot_count];
    slot.size = static_cast<uint32_t>(payload.size());
    if (!payload.empty()) std::memcpy(slot.payload.data(), payload.data(), payload.size());
    word(ring.written).store(written + 1, std::memory_order_release);
    return true;
}

std::unique_ptr<QUdpSocket> bus_open_udp(const QString &endpoint, QString &error)
{
    const QUrl url(endpoint, QUrl::StrictMode);
    const QHostAddress address(url.host());
    const int port = url.port(-1);
    if (!url.isValid() || url.scheme() != "udp" || address.isNull() || port < 0 ||
        !url.userInfo().isEmpty() || !url.path().isEmpty() || url.hasQuery() || url.hasFragment()) {
        error = QStringLiteral("Use udp:// followed by a numeric address and port.");
        return {};
    }
    auto socket = std::make_unique<QUdpSocket>();
    if (!socket->bind(address, static_cast<quint16>(port), QUdpSocket::DontShareAddress)) {
        error = socket->errorString();
        return {};
    }
    return socket;
}

void bus_poll_udp(QUdpSocket &socket, bus_queue &queue, bool osc)
{
    std::array<uint8_t, OBS_MESSAGE_BUS_MAX_BYTES> buffer;
    for (int budget = 32; budget > 0 && socket.hasPendingDatagrams(); --budget) {
        const auto pending = socket.pendingDatagramSize();
        const auto size = socket.readDatagram(reinterpret_cast<char *>(buffer.data()), buffer.size());
        const auto time = bus_receipt_time();
        if (size < 0) return;
        if (pending > static_cast<qint64>(buffer.size())) {
            // Reject a truncated datagram and include it in the ingress drop count.
            bus_enqueue(queue, nullptr, static_cast<size_t>(pending), {}, 0, 0, 0, time);
        } else if (osc) {
            bus_ingest_osc(queue, {buffer.data(), static_cast<size_t>(size)}, time);
        } else {
            bus_enqueue(queue, buffer.data(), static_cast<size_t>(size), {}, OBS_RECEIVER_EVENT_UDP,
                OBS_RECEIVER_TRANSPORT_UDP, OBS_RECEIVER_PROTOCOL_RAW, time);
        }
    }
}
