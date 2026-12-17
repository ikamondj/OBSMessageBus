#include "http.hpp"
#include "local-inputs.hpp"
#include <QCoreApplication>
#include <QProcess>
#include <QTcpSocket>
#include <QUuid>
#include <array>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static constexpr std::array<uint8_t, 3> binary{'x', 0, 'y'};

static void udp_test(bus_queue &queue)
{
    QString error;
    auto input = bus_open_udp("udp://127.0.0.1:0", error);
    CHECK(input && input->localPort());
    QUdpSocket sender;
    CHECK(sender.writeDatagram(reinterpret_cast<const char *>(binary.data()), binary.size(),
        QHostAddress::LocalHost, input->localPort()) == binary.size());
    CHECK(input->waitForReadyRead(2000));
    bus_poll_udp(*input, queue, false);
    auto batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch.front().data == std::vector<uint8_t>(binary.begin(), binary.end()));
    CHECK(batch.front().event_type == OBS_RECEIVER_EVENT_UDP && batch.front().protocol == OBS_RECEIVER_PROTOCOL_RAW);

    const uint8_t osc[]{'/', 'x', 0, 0, ',', 0, 0, 0};
    CHECK(sender.writeDatagram(reinterpret_cast<const char *>(osc), sizeof(osc),
        QHostAddress::LocalHost, input->localPort()) == sizeof(osc));
    CHECK(input->waitForReadyRead(2000));
    bus_poll_udp(*input, queue, true);
    batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch.front().address == "/x");
    CHECK(batch.front().format == OBS_RECEIVER_PAYLOAD_JSON && batch.front().event_type == OBS_RECEIVER_EVENT_OSC);

    const QByteArray oversized(OBS_MESSAGE_BUS_MAX_BYTES + 1, 'z');
    CHECK(sender.writeDatagram(oversized, QHostAddress::LocalHost, input->localPort()) == oversized.size());
    CHECK(input->waitForReadyRead(2000));
    const auto drops = bus_drops(queue);
    bus_poll_udp(*input, queue, false);
    CHECK(bus_take(queue).empty() && bus_drops(queue) == drops + 1);
}

static QByteArray post(quint16 port, const QByteArray &body)
{
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, port);
    CHECK(client.waitForConnected(2000));
    const QByteArray request = "POST /receiver/path?mode=test HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
        QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    CHECK(client.write(request) == request.size());
    if (client.bytesToWrite()) CHECK(client.waitForBytesWritten(2000));
    QByteArray response;
    do {
        response += client.readAll();
    } while (!response.contains("\r\n") && client.waitForReadyRead(2000));
    return response;
}

static void http_test(bus_queue &queue)
{
    nng_http_server *raw = nullptr;
    CHECK(bus_open_http(&raw, "http://0.0.0.0:0", queue) == NNG_EADDRINVAL);
    CHECK(bus_open_http(&raw, "http://127.0.0.1:0", queue) == 0);
    std::unique_ptr<nng_http_server, bus_http_deleter> server(raw);
    nng_sockaddr addr{};
    CHECK(nng_http_server_get_addr(server.get(), &addr) == 0 && addr.s_family == NNG_AF_INET);
    const auto *network_bytes = reinterpret_cast<const uint8_t *>(&addr.s_in.sa_port);
    const auto port = static_cast<quint16>((network_bytes[0] << 8) | network_bytes[1]);
    CHECK(port != 0);
    const auto response = post(port, QByteArray(reinterpret_cast<const char *>(binary.data()), binary.size()));
    if (!response.startsWith("HTTP/1.1 202")) std::fprintf(stderr, "HTTP response: %s\n", response.constData());
    CHECK(response.startsWith("HTTP/1.1 202"));
    auto batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch.front().data == std::vector<uint8_t>(binary.begin(), binary.end()));
    CHECK(batch.front().event_type == OBS_RECEIVER_EVENT_HTTP && batch.front().transport == OBS_RECEIVER_TRANSPORT_TCP);
    CHECK(batch.front().protocol == OBS_RECEIVER_PROTOCOL_HTTP && batch.front().address == "/receiver/path");
    CHECK(post(port, {}).startsWith("HTTP/1.1 202"));
    batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch.front().data.empty());
    CHECK(post(port, QByteArray(OBS_MESSAGE_BUS_MAX_BYTES + 1, 'z')).startsWith("HTTP/1.1 4"));
    CHECK(bus_take(queue).empty());
}

static void shared_test(bus_queue &queue)
{
    const QString key = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto input = std::make_unique<shared_input>(key);
    CHECK(input->open());
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {key});
    CHECK(child.waitForFinished(5000) && child.exitCode() == 0);
    input->poll(queue);
    auto batch = bus_take(queue);
    CHECK(batch.size() == 16);
    for (const auto &message : batch) {
        CHECK(message.data == std::vector<uint8_t>(binary.begin(), binary.end()));
        CHECK(message.event_type == OBS_RECEIVER_EVENT_SHARED_MEMORY);
        CHECK(message.transport == OBS_RECEIVER_TRANSPORT_SHARED_MEMORY && message.protocol == OBS_RECEIVER_PROTOCOL_RAW);
    }
    shared_writer writer(key), second_writer(key);
    CHECK(writer.open() && !second_writer.open());
    CHECK(writer.publish({}));
    input->poll(queue);
    batch = bus_take(queue);
    CHECK(batch.size() == 1 && batch.front().data.empty());
    input.reset();
    CHECK(!writer.publish(binary));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc == 2) {
        shared_writer writer(app.arguments().at(1));
        CHECK(writer.open());
        for (int i = 0; i < 16; ++i) CHECK(writer.publish(binary));
        CHECK(!writer.publish(binary));
        return 0;
    }
    bus_queue queue;
    bus_start(queue);
    udp_test(queue);
    http_test(queue);
    shared_test(queue);
    nng_fini();
}
