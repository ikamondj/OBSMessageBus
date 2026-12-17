# OBSMessageBus

An OBS plugin that discovers senders and receivers, then broadcasts messages.
Plain state structs and free functions, a versioned C ABI, C++20 ownership helpers,
Qt dock widgets, and NNG 1.x for IPC/network transport. No custom class hierarchy.

New native consumers use [Receiver ABI 1.0](RECEIVER-ABI.md), which adds event
metadata, explicit subscriptions, and opt-in UDP, OSC, HTTP, and shared-memory
ingress. The original broadcast and request APIs are available to legacy modules.

## Architecture

```mermaid
flowchart LR
  Native[Native sender plugins] -->|function pointer, copied bytes| Queue[Bus bounded queue]
  External[External NNG PUSH producers] --> Pull[NNG PULL ingress]
  Pull --> Queue
  RemoteSender[Discovered NNG PUSH endpoint] -->|bus PULL dials| Queue
  Queue -->|borrowed pointer on UI thread| Stamper[YoutubeStreamStamper receiver]
  Queue --> Other[Other native receivers]
  Queue -->|bus PUSH dials| RemoteReceiver[Discovered NNG PULL endpoint]
  Queue --> Pub[Optional NNG PUB egress]
  Pub --> Subscribers[External NNG SUB listeners]
```

The bus scans for legacy modules in `obs_module_post_load` using
`obs_enum_modules` and `os_dlsym(obs_get_module_lib(...), ...)`. Each plugin can
export a sender getter, a receiver getter, or both. All receivers are collected
before any native sender is attached, so attach-time messages are not lost due
to enumeration order. A plugin must make its descriptor usable by the end of
`obs_module_load`; ordering between different plugins' post-load hooks is not
assumed. Invalid versions, short descriptors, and unsupported transports are
logged and skipped.

Native senders receive a publisher function table and opaque context. Publishing
uses ordinary process memory and a mutex-protected bounded queue; it does not use
NNG, shared-memory mappings, serialization, or IPC. The bus copies the payload
before returning, so producer buffers can immediately be reused. A Qt timer
drains at most one 256-message batch every 10 ms and invokes native receivers
directly with borrowed pointers. Receivers can publish; those messages wait for
a later batch. Receivers should return promptly and avoid broadcast echo loops.

The bus imposes no JSON schema or timestamp semantics. Stamper validates JSON,
filters marker events, samples OBS output clocks, and stores results. Its OAuth,
YouTube requests, and chapter editor remain in Stamper. There is no link-time
dependency between the plugins; they share only the C header.

## C ABI

### Direct publishing from an OBS plugin

Include [obs_message_bus_publish.h](include/obs_message_bus_publish.h). During
post-load or another OBS control-thread callback, enumerate loaded modules with
`obs_enum_modules` and resolve `OBS_MESSAGE_BUS_PUBLISH_SYMBOL` using
`os_dlsym(obs_get_module_lib(module), ...)`. Use the returned
`obs_message_bus_publish_fn_v1` to call `obs_message_bus_publish_v1`. The
versioned function is the whole sender interface. A sender uses its regular OBS
lifecycle and can opt in without a sender export, registration, or an import
library for Message Bus. [OBS Module API](https://docs.obsproject.com/reference-modules)

Pass a UTF-8 source ID of 1–128 bytes and a payload of 1–16384 bytes. The source
excludes its terminating NUL and cannot contain an embedded NUL. Payloads are
opaque and may contain embedded NULs. The call copies both buffers into the
bounded queue and returns immediately after enqueueing. The usual dispatch loop
then fans out to Receiver ABI subscribers, legacy broadcast receivers, and
configured NNG broadcast outputs. The source ID appears in the legacy message
view. Direct publishing doesn't invoke the ACK request path.

| Return status | Meaning |
| --- | --- |
| `OBS_MESSAGE_BUS_PUBLISH_OK` | Copied and queued for best-effort dispatch |
| `OBS_MESSAGE_BUS_PUBLISH_INVALID` | Invalid source or payload span |
| `OBS_MESSAGE_BUS_PUBLISH_UNAVAILABLE` | Queue has yet to start or has shut down |
| `OBS_MESSAGE_BUS_PUBLISH_FULL` | Queue is at capacity |
| `OBS_MESSAGE_BUS_PUBLISH_INTERNAL` | Queue could not accept the event due to an internal failure |

If the export is missing, treat publishing as unavailable and retry discovery
at an OBS lifecycle point such as `OBS_FRONTEND_EVENT_FINISHED_LOADING`. A
resolved function can still report unavailable before the bus completes startup.
The function is thread-safe while the bus module is loaded. At
`OBS_FRONTEND_EVENT_EXIT`, prevent new calls, wait for in-flight calls to finish,
and clear the cached function pointer. The bus rejects valid posts during
shutdown while its code remains loaded. Arbitrary live native module unload is
unsupported. [OBS Frontend API](https://docs.obsproject.com/reference-frontend-api)

[direct-producer.cpp](examples/direct-producer.cpp) shows discovery and cleanup.
Its mutex makes clearing the pointer a barrier for worker calls, and it resolves
the symbol again when OBS finishes loading.

### Legacy broadcast discovery

Include [obs-message-bus.h](include/obs-message-bus.h). Export
`obs_message_bus_get_sender(uint32_t)` and/or
`obs_message_bus_get_receiver(uint32_t)`. Return a static v1 descriptor for
`OBS_MESSAGE_BUS_VERSION`, and NULL for unknown versions. Every descriptor has a
version and structure size. Strings/descriptors live for the module lifetime;
no C++/Qt objects, ownership, or exceptions may cross the ABI.

| Role | Native transport | NNG transport |
| --- | --- | --- |
| Sender | Required attach/detach callbacks; publish using supplied table | Advertise PUSH listener URL; bus dials with PULL |
| Receiver | Required receive callback; borrowed data/source during call | Advertise PULL listener URL; bus dials with PUSH |

NNG descriptors support `tcp://` and `ipc://` endpoint URLs. Native descriptors
use NULL endpoints. A plugin currently advertises at most one endpoint per role.
Additional producers/listeners may use the dock's shared ingress/egress.

See [native-producer.cpp](examples/native-producer.cpp) for a sender and
[Stamper's receiver](../YoutubeStreamStamper/src/plugin.cpp) for a consumer.
The legacy example can be compiled into an existing OBS plugin, with no bus library.
Calls before attachment or after detachment must return failure locally.

At `OBS_FRONTEND_EVENT_EXIT`, the bus stops accepting posts, stops its timer,
calls native senders' detach callbacks, discards queued messages, and clears
receivers/sockets. Detach must quiesce/join producer work and discard the borrowed
publisher table before returning. Contexts stay valid until detach completes.
Sender plugins should also quiesce themselves in their own unload paths. OBS's
normal frontend shutdown is supported; arbitrary live DLL unloading is not.
Neither callbacks nor publisher pointers may outlive their modules.

## Transport dock and delivery

Open **Docks → OBS Message Bus**:

* **NNG PULL listen** defaults to `tcp://127.0.0.1:4456`. Producers connect using
  NNG PUSH. For local IPC, use an endpoint such as `ipc://obs-message-bus`.
* **NNG PUB listen** is blank by default. Set an endpoint to broadcast each
  message to external NNG SUB clients (subscribe to the empty prefix for all).
* Blank either endpoint to disable it. Blank both for native-only operation.
  Apply opens replacements before retiring working sockets; failed edits retain
  the working configuration. Unchanged endpoints keep their sockets.

Each NNG frame contains exactly the application bytes: no newline delimiter,
topic envelope, or terminating NUL is added. Native receivers additionally get
source metadata: a discovered sender ID or shared ingress URL. External egress
contains only the payload. NNG PUSH distributes messages among PULL peers; use
the bus's PUB egress for multiple external subscribers. Network egress is
nonblocking and may drop if a peer is unavailable or backpressured.

Payloads must contain 1–16384 bytes. The shared application queue holds 256
messages, and NNG socket send/receive buffers hold 32 each. Native publish returns
1 for queued and 0 for invalid/full/stopped. The dock tooltip shows routed
messages, native participant counts, and failed NNG sends. Broadcast is best-effort
fan-out without persistence, replay, end-to-end ACKs, or a global ordering
guarantee across producers. PUB/SUB can lose messages during connection setup.
Use loopback or trusted network endpoints: plain TCP adds no authentication or
encryption. IPC access follows the platform/NNG defaults.

## Acknowledged delivery

**NNG REP listen (ACK)** defaults to `tcp://127.0.0.1:4457`. An external NNG REQ
producer sends this UTF-8 JSON envelope as one message:

```json
{"bus_request":1,"id":"producer-uuid-1","target":"youtube-stream-stamper","payload":{"event":"marker","label":"Artist - Song","kind":"song_audible","detected_at_unix_ms":1796670000000}}
```

The reply echoes the ID/target and includes the receiver's result:

```json
{"bus_reply":1,"id":"producer-uuid-1","target":"youtube-stream-stamper","status":0}
```

Status values: **0 accepted**, **1 retry later**, **2 rejected**, **3 receiver
missing**. IDs and targets must be nonempty, at most 128 bytes, with no embedded
NUL; the entire request is limited to 16 KiB and payload must be a JSON object.
Producers must match the reply ID/target and treat timeout as unacknowledged.
Reuse the same ID and payload on retry. New logical events need new IDs.

Plugins opt in through `obs_message_bus_get_ack_receiver`, a separate additive
versioned C descriptor in the shared header. The bus discovers it at post-load
and invokes its callback on the UI thread. Requests are **targeted**, not also
rebroadcast through the best-effort path, so broadcast listeners cannot
accidentally cause an acceptance reply. Unknown/older receivers do not produce
false queue acknowledgements. Existing broadcast ABI remains unchanged.

The receiver owns its acceptance and deduplication policy. Stamper returns
accepted only after saving the event to all currently eligible active outputs,
with at least one required. Idle/paused-only recording or disk failure returns
retry. Marker-schema/pattern rejection returns rejected. Stamper retains the
first per-output timestamp and request ID so retries after a lost reply or
partial save do not append duplicates during the session. Receiver acceptance is
not a YouTube-upload acknowledgement. There is no transactional broker journal
or cross-restart exactly-once guarantee.

REQ/REP is independent of PUSH/PULL and PUB/SUB. The REP endpoint can use TCP or
IPC and can be disabled by leaving it blank. Replies are sent nonblocking and
held over to the next UI tick if backpressured. Up to 16 request operations are
handled per tick. See [VJDeckTCP](../WebDJ/VJDeckTCP/README.md) for the song-marker
client, audibility detection, retry policy, and ACK-controlled cooldown.

## Build

Windows x64: install OBS 32.2.2+, Visual Studio C++ tools, CMake 3.24+, and a
current bootstrapped vcpkg that supports your Visual Studio version.

```powershell
.\build.ps1 -VcpkgRoot C:\path\to\vcpkg
& 'C:\Program Files\CMake\bin\ctest.exe' --test-dir build -C RelWithDebInfo --output-on-failure
.\scripts\check-dll.ps1
```

The build uses the vcpkg manifest for NNG and nlohmann JSON. The supplied static-MD triplet embeds
NNG while using OBS's dynamic MSVC runtime, so no NNG DLL needs installation.
Qt Widgets and Network come from OBS's matching Qt SDK instead of building a second frontend Qt
with vcpkg. The script sets up headers/imports/Qt independently in `.deps`.
Pass `-ObsDeps ../YoutubeStreamStamper/.deps` to reuse the existing workspace SDK,
or point to another matching SDK directory. Stamper is not needed to build the bus.
`VCPKG_ROOT` is honored; otherwise the script checks a workspace-local
`.deps/vcpkg-master`, then the user's `vcpkg` directory.

Build artifacts: `build/RelWithDebInfo/obs-message-bus.dll` and
`message-bus-send.exe`. Close OBS and run `build-install.ps1`. After building,
the script requests administrator approval in a new PowerShell window and copies
the DLL to `C:\Program Files\obs-studio\64bit` by default. OBS's standard plugin
directory is `obs-plugins\64bit` under its installation root.
These scripts do not install Qt over OBS's runtime.

For packaged SDKs, configure CMake with the vcpkg toolchain and paths to libobs,
obs-frontend-api, and Qt. `-DBUILD_PLUGIN=OFF` builds core tests/tools without OBS
or Qt. The manifest follows the chosen vcpkg checkout's port versions.

Example external marker from PowerShell:

```powershell
.\build\RelWithDebInfo\message-bus-send.exe 'tcp://127.0.0.1:4456' '{"event":"marker","label":"Boss defeated"}'
```

This tool reports queue acceptance, not receipt or disk persistence. The old
Stamper raw TCP/UDP/Qt-local-socket protocol and `stamper_get_api` are removed.
Migrate native producers to the descriptor API and external producers to NNG.

## Validation

CTest checks C compilation of both ABIs, descriptor rejection, payload ownership,
size/queue bounds, concurrent publishing and shutdown, native fan-out and
deferred republishing, NNG TCP/IPC PUSH/PULL, NNG PUB/SUB, subscription drainage,
UDP, OSC, HTTP, and cross-process shared memory. It does not start OBS.
For a live smoke test: install both DLLs, check the bus discovery log, start a
recording, send the marker above, and inspect Stamper's output JSON. Repeat with
a native sender, simultaneous stream/recording, pause/resume, and OBS shutdown.
YouTube authentication/upload requires your account and is tested separately.
