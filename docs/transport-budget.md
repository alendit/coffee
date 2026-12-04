# Transport acceptance boundary

The atomic native runtime now compiles for the pinned CoreS3 target. The
credential-free bundle and host witnesses prove build behavior, typed API
limits, bounded queue drops, capture metadata, worker isolation, and image
packaging. The parent owns the physical cutover. No claim is made here about
electrical compatibility, bytes on the Victoria harness, or measured forwarding
latency.

The native UART workers forward independently from MicroPython, SD storage,
display rendering, browser delivery, and analysis. A full capture ring drops
observations and increments its counter without waiting in a forwarding loop.
Generated commands share a bounded per-target serializer; they may delay a
mirrored write to that same UART while their finite write budget is active.
Capture timestamps describe RX reads and TX FIFO enqueue, not wire edges or
transmission completion.

The C witnesses in `tools/native_transport/test_core.c` exercise the production
capture ring and JSONL formatter. They prove intact ordered host-forwarded bytes
after queue saturation and verify drops, command origin, direction, timestamps,
runtime/profile/firmware identity, and schema revision. The pinned ESP-IDF build
also links the restored native FATFS instance beside MicroPython oofatfs using
namespaced FATFS symbols. These are software checks, not physical UART
measurements.

At 9600 baud 8N1, one byte serializes in about 1.04 ms; five and eighteen bytes
take about 5.21 ms and 18.75 ms. These are link serialization calculations,
not peer timeout measurements or allowed proxy delay. Leave the Victoria
forwarding budget unresolved until independently driven and observed hardware
tests establish peer cadence, response times, timeout behavior, and instrument
resolution. Preserve raw unknown bytes in those comparisons; a protocol
decoder is not required to prove byte fidelity.
