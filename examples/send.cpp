#include <nng/nng.h>
#include <nng/protocol/pipeline0/push.h>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <thread>

int main(int argc, char **argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "Usage: message-bus-send <tcp://host:port|ipc://path> '<JSON>'\n");
        return 1;
    }
    nng_socket socket = NNG_SOCKET_INITIALIZER;
    int rc = nng_push0_open(&socket);
    if (rc) return 1;
    if (!(rc = nng_socket_set_ms(socket, NNG_OPT_SENDTIMEO, 2000)) &&
        !(rc = nng_dial(socket, argv[1], nullptr, 0)))
        rc = nng_send(socket, argv[2], std::strlen(argv[2]), 0);
    if (rc) std::fprintf(stderr, "%s\n", nng_strerror(rc));
    // NNG send acceptance is not a receiver/disk acknowledgement. Give the
    // asynchronous pipe time to flush before closing this one-shot producer.
    if (!rc) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    nng_close(socket);
    return rc ? 1 : 0;
}
