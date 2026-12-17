#pragma once

#include "bus.hpp"
#include <QSharedMemory>
#include <QUdpSocket>
#include <memory>

class shared_input {
public:
    explicit shared_input(const QString &key);
    ~shared_input();
    bool open();
    void poll(bus_queue &queue);
    QString error() const { return memory.errorString(); }

private:
    QSharedMemory memory;
};

// One writer per mapping. A stopped receiver requires a new attachment.
class shared_writer {
public:
    explicit shared_writer(const QString &key);
    ~shared_writer();
    bool open();
    bool publish(std::span<const uint8_t> payload);

private:
    QSharedMemory memory;
    bool claimed = false;
};

std::unique_ptr<QUdpSocket> bus_open_udp(const QString &endpoint, QString &error);
void bus_poll_udp(QUdpSocket &socket, bus_queue &queue, bool osc);
