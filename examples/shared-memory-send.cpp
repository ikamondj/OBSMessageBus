#include "local-inputs.hpp"
#include <QCoreApplication>
#include <cstdio>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) {
        std::fputs("Usage: message-bus-shared-send KEY PAYLOAD\n", stderr);
        return 2;
    }
    shared_writer writer(args[1]);
    const auto bytes = args[2].toUtf8();
    if (!writer.open() || !writer.publish({reinterpret_cast<const uint8_t *>(bytes.data()),
        static_cast<size_t>(bytes.size())})) {
        std::fputs("Shared queue unavailable, full, or payload exceeds the limit.\n", stderr);
        return 1;
    }
    return 0;
}
