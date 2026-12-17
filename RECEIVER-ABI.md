# OBS Receiver ABI 1.0

Vendor [obs_receiver_abi.h](include/obs_receiver_abi.h) in each consumer. It
compiles as C11 and C++ and requires no OBS, Qt, or Message Bus imports. Receiver
and consumer run in the same OBS process and must have the same architecture and
bitness. Use the platform's natural struct alignment and `OBS_RECEIVER_CALL`
(`__cdecl` on Windows). Export each entry point with C linkage and your module's
visibility macro.

| Role | Symbol and signature |
| --- | --- |
| Receiver | `const obs_receiver_api_v1 *obs_receiver_get_api_v1(void)` |
| Consumer | `int32_t obs_receiver_consumer_connect_v1(const obs_receiver_api_v1 *api)` |

Every header contains the full structure size, ABI major 1, ABI minor 0, and a
zero reserved field. Check that the major is 1 and that the declared size
includes the required prefix before reading its fields. The prefix is
`offsetof(struct_type, last_field) + sizeof(last_field)` for the fields below.
Larger structs and later minor versions can append fields. Consumers should
ignore unknown category values. A breaking change requires a new major and new
export names.

| Struct | Last required v1 field |
| --- | --- |
| `obs_receiver_api_v1` | `unsubscribe` |
| `obs_receiver_subscribe_desc_v1` | `on_state` |
| `obs_receiver_event_v1` | `address` |

## Consumer integration

1. Initialize one module-level consumer context in `obs_module_load`. Keep
   settings editable while the Receiver is unavailable.
2. Export the connect function and subscribe once per active instance. Treat a
   repeated connect with the current API as success. Provide both callbacks and
   initialize the context before calling subscribe. Receiver copies the
   descriptor and calls `READY` synchronously before events can reach it.
   Subscription IDs are nonzero and are never reused within a Receiver lifetime.
3. Dispatch events internally. Validate span sizes and pointers, then copy any
   data that will outlive the callback. Neither span has a terminator. A zero
   length may have a null pointer. Both spans and the event struct are borrowed,
   and no ownership, allocator, or exception crosses the ABI.
4. Explicitly unsubscribe before destroying the consumer context or unloading
   its code. A successful unsubscribe waits for all callbacks for that ID to
   finish. During Receiver shutdown, `DETACHED` is the final callback. Clear the
   API pointer and subscription ID, invalidate queued network work, and retain
   editable settings. Treat `UNAVAILABLE` as temporary and retain the
   subscription until it becomes ready again or is detached.

Receiver discovers consumers through OBS's already opened modules at
`obs_module_post_load` and refreshes on the frontend's finished-loading event
and subsequent post-load calls. A late consumer can also enumerate the already
opened OBS modules on the control thread, find the getter through
`os_dlsym(obs_get_module_lib(module), OBS_RECEIVER_GET_API_SYMBOL)`, and call its
own connect function if the getter returns a table. The getter returns null
before startup and once shutdown starts. `READY` means dispatch is operational
even when all external listeners are disabled. Finish context initialization before
accepting connect. Receiver stops on OBS frontend EXIT, before ordinary module
unload. Arbitrary live module unload is unsupported. [OBS Module API](https://docs.obsproject.com/reference-modules)

The Qt timer dispatches this implementation's callbacks on the OBS control
thread. ABI consumers should support callback calls from Receiver dispatch
threads. Keep callbacks short and avoid graphics, rendering waits, and
subscription or lifecycle changes inside callbacks. Receiver releases its
registry lock before callbacks and contains C++ callback exceptions. A slow
callback can delay the current batch, and dispatch has a bounded backlog.

[receiver-consumer.c](examples/receiver-consumer.c) implements the export,
idempotent connect, borrowed-event handling and explicit disconnect. Compile it
into an OBS consumer module and call `example_receiver_disconnect()` before
teardown. CTest uses that same C implementation for simulated discovery.
The legacy broadcast export `obs_message_bus_get_receiver` remains supported
for modules that have yet to export the new connect symbol. Modules exporting
the new symbol receive broadcasts through that contract only. Legacy native
publishers, NNG egress, and targeted ACK requests keep their existing behavior.

## Event fields and ingress

`received_monotonic_ns` is a Receiver-local monotonic timestamp sampled at
ingress. `sequence` is assigned once when the event enters the common queue.
Every subscriber sees the same ID. There is no wall-clock meaning, replay, or
ordering promise across receivers, processes, or restarts. `address` is
optional UTF-8 protocol address text. The broker recognizes valid JSON and UTF-8
without changing the bytes and tags embedded NUL or invalid UTF-8 as binary.
Empty payloads carry unknown format. Limits are 16 KiB each for payload and
address, 256 waiting events, and 64 subscriptions. Queue overload rejects
new arrivals and the dock reports aggregate ingress drops.

| Ingress | Event, transport, and protocol | Message and address |
| --- | --- | --- |
| [Direct or legacy native publish](README.md#direct-publishing-from-an-obs-plugin) | Unknown, unknown, unknown | Publisher bytes |
| NNG TCP | TCP, TCP, unknown | One NNG frame, with no delimiter |
| NNG IPC on Windows | Named pipe, named pipe, unknown | One NNG frame over an OS named pipe |
| NNG IPC on Unix | Unknown, unknown, unknown | One NNG frame over a Unix-domain socket. ABI v1 has no Unix socket category |
| UDP | UDP, UDP, raw | One datagram, including an empty datagram |
| OSC over UDP | OSC, UDP, OSC | OSC message with its original address and ordered JSON arguments when losslessly representable |
| HTTP | HTTP, TCP, HTTP | Loopback HTTP POST body and path without the query |
| Shared memory | Shared memory, shared memory, raw | One local queue entry |

The new listeners are disabled by default. Under **Docks → OBS Message Bus**,
enter `udp://127.0.0.1:9000` for UDP, `udp://127.0.0.1:9001` for OSC,
`http://127.0.0.1:9002` for HTTP, or a local key such as `obs-message-bus`
for shared memory. Apply the settings. UDP and OSC accept numeric IPv4 or
bracketed IPv6 addresses. Clear any field to disable its ingress. The new
listeners deliver through the new ABI.

OSC uses an empty array for no arguments. Messages containing blobs, non-finite
numbers, or unrepresentable types carry their original binary bytes. Immediate
bundles are expanded in packet order. Timed bundles are delivered as binary so
their timetags survive. Receiver does not schedule OSC events. Malformed
messages with known framing are dropped. [OSC 1.0 specification](https://opensoundcontrol.stanford.edu/spec-1_0.html)

HTTP is loopback-only and uses NNG HTTP/1.x with a 16 KiB request body limit.
Use a POST with a Content-Length when sending a body. A 202 response means
the event entered the queue, and 503 indicates queue rejection. Connection
handling and parsing are provided by NNG. Chunked uploads are unsupported.
[NNG HTTP server reference](https://nng.nanomsg.org/ref/dev/api/http.html)

The shared-memory transport uses the platform's Qt native mapping backend and
a lock-free 16-entry SPSC ring with acquire/release publication. Use one writer
process per mapping, with the same native architecture and queue layout.
[shared-memory-send.cpp](examples/shared-memory-send.cpp) builds the producer
example `message-bus-shared-send KEY PAYLOAD`. Its shared layout is defined in
[local-inputs.cpp](src/local-inputs.cpp) separately from the in-process consumer
ABI. A full ring rejects a write. On normal disconnect, the writer releases its
claim, and a new writer can attach. If a writer crashes with the claim held,
recreate the mapping after all peers detach or switch to a new key.

## Build and verification

Build with the existing vcpkg manifest for NNG and nlohmann JSON, and match the
Qt Widgets and Network SDK to OBS. The plugin and shared-memory example use Qt.
The core and ABI tests also build with `-DBUILD_PLUGIN=OFF`. Windows uses the
provided PowerShell scripts. Linux and macOS use the packaged libobs and
obs-frontend-api CMake packages, matching Qt, and the vcpkg toolchain.

CTest exercises the legacy queue and ACK path, the C/C++ receiver ABI,
concurrent registry changes and callback drainage, and real TCP, IPC, UDP, OSC,
HTTP and shared-memory transport. The shared-memory test starts a separate
producer process. The Windows DLL check verifies that the Receiver loads
against the installed OBS/Qt runtime and exports its getter. The automated
suite uses simulated discovery without starting the OBS frontend.
