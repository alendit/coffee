# Networking and bulk transfers

HTTP applications use `HTTPServer`, `HTTPRequest` and `HTTPStream`. Routing,
workspace execution, browser assets and machine state do not inspect sockets.
`connection.py` maps routes to services; `ota_upload.py` owns OTA admission and
storage acknowledgements. Networking changes stay behind these boundaries.

For a large request body, the service calls
`await stream.transfer_to(sink, content_length)`. The sink exposes
`start(socket_fd, prefetched_bytes, length)` and `wait(receipt, length)`.
`body_transfer.py` alone adapts the MicroPython asyncio socket and header buffer.
The sink's wait retains the borrowed socket until the receiver has finished,
including coroutine cancellation. HTTP can then write its response and close.

```mermaid
flowchart LR
    HTTP[HTTP routes] --> OTA[OTA service]
    OTA --> Stream[HTTPStream.transfer_to]
    Stream --> Adapter[Body transport adapter]
    Adapter --> Receive[Native lwIP receiver]
    Receive --> Buffers[Two 64 KiB PSRAM buffers]
    Buffers --> SD[Storage owner]
    SD --> Ack[Sync once per HTTP body]
    Ack --> OTA
```

The native `network_stream` module contains TCP receive, bounded buffer handoff
and producer lifetime. It does not know HTTP routes, OTA transactions, files or
checksums. The existing storage owner consumes its blocks and writes the file.
The receiver runs independently of the MicroPython interpreter, allowing the
next buffer to fill while SD writes the previous one. UART forwarding retains
its separate native owner. No large buffers live on task stacks.

Each 1 MiB HTTP body is one native storage job and one synchronization, replacing
64 Python/native round trips and 64 synchronizations. Only the completed body
advances the acknowledged offset. A truncated body fails that transaction;
start a new transaction rather than reconstructing partial buffers. This is a
deliberately simple local-network transfer policy. The final candidate is read
back in 64 KiB blocks and checked against the image SHA-256 before staging.

## Reuse research, 16 October 2026

MicroPython's ESP32 sockets already use ESP-IDF/lwIP, the native TCP/IP stack.
Replacing that stack is unnecessary. The reusable HTTP options evaluated were:

| Option | Evidence and fit |
|---|---|
| [MicroPython asyncio](https://github.com/micropython/micropython/blob/v1.27.0/extmod/asyncio/stream.py) | Canonical async TCP streams, already used for control requests. Its Python body loop does not provide a native SD pipeline. |
| [Microdot](https://github.com/miguelgrinberg/microdot/blob/main/src/microdot/microdot.py) | Maintained HTTP framework with streaming bodies, implemented on asyncio. Useful HTTP machinery; its source does not establish a native bulk receive/storage acceleration for this application. |
| [MicroWebSrv2 / XAsyncSockets](https://github.com/jczic/MicroWebSrv2) | Asynchronous sockets and reusable buffers in Python, with optional Python worker threads. Its documented performance claims are not a CoreS3 OTA-to-SD benchmark. |
| [ESP-IDF HTTP server](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-reference/protocols/esp_http_server.html) | Native HTTP implementation and upload examples. Adopting it for the whole server would also require bridging the live Python request handlers; it is not a drop-in MicroPython replacement. |

The selected implementation reuses lwIP socket operations and FreeRTOS queues
for the measured bulk-transfer bottleneck, leaving application HTTP interfaces
intact. No second HTTP listener, host relay or legacy upload path is introduced.
Host tests exercise the production producer with fragmented real sockets, slow
consumption, early EOF, sink abandonment and repeated reuse. Storage tests
exercise production admission and consumption with failed writes/sync, queue
rejection, and acknowledgement after the single body synchronization.

## Hardware acceptance

Version `20261016141040` (tagged commit `aafdb87`) installed through OTA and
reached confirmed boot. All 107 host tests pass. The browser connects and shows
the version; generic MCP arbitrary Python execution also succeeds.

| Full 8,917,520-byte upload | Transfer | Transfer + verification | Native writes |
|---|---:|---:|---:|
| Normal Wi-Fi power saving | 264.42 s, 32.9 KiB/s | 304.64 s | 137 |
| Power saving disabled, temporary probe | 239.95 s, 36.3 KiB/s | 279.42 s | 137 |

Both stored images matched their SHA-256. Runtime identity stayed unchanged
through both tests; internal heap minimum was 39,923 bytes, with no storage,
display or supervision errors. These results do **not** establish a throughput
improvement over the prior 48.4 KiB/s run: the link conditions were poor.

The board reported RSSI of -83 dBm. A temporary authenticated receive-only probe
(no SD writes) took 23.85 and 30.43 seconds per MiB. A further receive-only test
sampled the Mac's `TCP_CONNECTION_INFO`: by 30.21 seconds it recorded 277,920
retransmitted bytes, while the advertised receive window was still 32,768 bytes.
The congestion window repeatedly shrank, reaching 1,440 bytes. This points to
packet loss on the link rather than SD acknowledgements exhausting the receiver
window. It does not identify whether the radio path, interference or driver
causes that loss. A stronger-link repeat is needed to establish pipeline speed.

The temporary receive handler and power configuration were restored. No image
was activated during the benchmarks. The machine was off, so UART forwarding
latency under machine traffic remains unmeasured. Compact evidence is in
`evidence/OTA/20261016-native-network/summary.json`.
