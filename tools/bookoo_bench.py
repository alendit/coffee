#!/usr/bin/env python3
"""Host-only BOOKOO capture. Install bleak in a temporary venv; see --help."""
import argparse
import asyncio
import json
from pathlib import Path
import sys
import time

SERVICE = "00000ffe-0000-1000-8000-00805f9b34fb"
NOTIFY = "0000ff11-0000-1000-8000-00805f9b34fb"
COMMAND = "0000ff12-0000-1000-8000-00805f9b34fb"


def decode_weight(packet):
    """Decode one complete 20-byte weight frame, retaining exact centigrams."""
    if len(packet) != 20 or packet[:2] != b"\x03\x0b":
        raise ValueError("not a complete BOOKOO weight frame")
    checksum = 0
    for byte in packet:
        checksum ^= byte
    if checksum:
        raise ValueError("checksum mismatch")
    if packet[6] not in (0x2B, 0x2D) or packet[10] not in (0x2B, 0x2D):
        raise ValueError("invalid weight or flow sign")
    weight = int.from_bytes(packet[7:10], "big")
    flow = int.from_bytes(packet[11:13], "big")
    return {
        "scale_timer_ms": int.from_bytes(packet[2:5], "big"),
        "display_unit_code": packet[5],
        "weight_cg": -weight if packet[6] == 0x2D else weight,
        "flow_cg_s": -flow if packet[10] == 0x2D else flow,
        "battery_percent": packet[13],
        "standby_tenths_min": int.from_bytes(packet[14:16], "big"),
        "buzzer": packet[16], "smoothing": packet[17],
        "reserved_18": packet[18],
    }


def command(code):
    packet = bytearray((3, 10, code, 0, 0, 0))
    for byte in packet[:-1]:
        packet[-1] ^= byte
    return bytes(packet)


async def run(args):
    from bleak import BleakClient, BleakScanner

    found = {}

    def seen(device, adv):
        name = adv.local_name or device.name or ""
        if "BOOKOO" in name.upper() or SERVICE in adv.service_uuids:
            found[device.address] = (device, adv, name)

    async with BleakScanner(seen):
        await asyncio.sleep(args.scan_seconds)
    for address, (_, adv, name) in found.items():
        print(json.dumps({"device": address, "name": name,
                          "rssi": adv.rssi, "services": adv.service_uuids}), flush=True)
    if not args.device:
        return
    if args.device not in found:
        raise RuntimeError("selected device was not discovered; no connection attempted")
    if not args.output:
        raise ValueError("--output is required for capture")
    # Exclusive creation prevents accidentally replacing an earlier capture.
    with Path(args.output).open("x", encoding="utf-8") as output:
        def record(kind, **data):
            if output.closed:
                return
            output.write(json.dumps({"kind": kind, "host_monotonic_ns": time.monotonic_ns(),
                                     "host_unix_ns": time.time_ns(), **data}) + "\n")
            output.flush()

        disconnected = asyncio.Event()
        inputs = asyncio.Queue()
        loop = asyncio.get_running_loop()

        def read_input():
            line = sys.stdin.readline()
            if line:
                inputs.put_nowait(line.strip())
            else:
                loop.remove_reader(sys.stdin)
                inputs.put_nowait("quit")

        count = 0
        latest = None

        def notified(characteristic, data):
            nonlocal count, latest
            raw = bytes(data)
            info = {"handle": characteristic.handle, "hex": raw.hex()}
            try:
                info["weight"] = decode_weight(raw)
            except ValueError as exc:
                info["decode_note"] = str(exc)
            record("notification", **info)
            count += 1
            latest = info
            if count == 1:
                print(json.dumps({"packets": count, **info}), flush=True)

        def lost(_client):
            record("disconnected")
            disconnected.set()

        async with BleakClient(found[args.device][0], disconnected_callback=lost,
                               timeout=15) as client:
            services = [{"uuid": s.uuid, "handle": s.handle,
                         "characteristics": [{"uuid": c.uuid, "handle": c.handle,
                                               "properties": c.properties,
                                               "descriptors": [{"uuid": d.uuid, "handle": d.handle}
                                                               for d in c.descriptors]}
                                              for c in s.characteristics]}
                        for s in client.services]
            record("connected", device=args.device, name=found[args.device][2],
                   services=services, mtu_size=client.mtu_size)
            command_chars = [c for s in client.services if s.uuid == SERVICE
                             for c in s.characteristics if c.uuid == COMMAND]
            if len(command_chars) != 1:
                raise RuntimeError("expected one BOOKOO command characteristic")
            command_char = command_chars[0]
            response = "write" in command_char.properties
            if not response and "write-without-response" not in command_char.properties:
                raise RuntimeError("BOOKOO command characteristic is not writable")
            await client.start_notify(NOTIFY, notified)
            print("Subscribed. Commands: status, tare, mark TEXT, quit. No automatic scale commands.", flush=True)
            loop.add_reader(sys.stdin, read_input)
            deadline = loop.time() + args.seconds
            try:
                while client.is_connected and loop.time() < deadline:
                    next_input = asyncio.create_task(inputs.get())
                    lost_task = asyncio.create_task(disconnected.wait())
                    done, pending = await asyncio.wait(
                        (next_input, lost_task), timeout=max(0, deadline - loop.time()),
                        return_when=asyncio.FIRST_COMPLETED)
                    for task in pending:
                        task.cancel()
                    await asyncio.gather(*pending, return_exceptions=True)
                    if not done or lost_task in done:
                        break
                    action = next_input.result()
                    if action == "quit":
                        break
                    if action == "status":
                        print(json.dumps({"packets": count, "latest": latest}), flush=True)
                    elif action == "tare":
                        payload = command(1)
                        record("tare_requested", hex=payload.hex(), response=response)
                        # One write only; uncertain writes are never repeated here.
                        await client.write_gatt_char(command_char, payload, response=response)
                        record("tare_write_completed", response=response)
                        print("Tare write returned; verify weight in notifications.", flush=True)
                    elif action.startswith("mark "):
                        record("mark", text=action[5:])
                    else:
                        print("Unknown command", flush=True)
            finally:
                loop.remove_reader(sys.stdin)
                record("capture_end", packets=count)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", help="exact discovered address (macOS: host UUID)")
    parser.add_argument("--output", help="new JSONL capture path; never overwritten")
    parser.add_argument("--seconds", type=float, default=300)
    parser.add_argument("--scan-seconds", type=float, default=6)
    args = parser.parse_args()
    if not 0 < args.scan_seconds <= 30 or not 0 < args.seconds <= 600:
        parser.error("scan must be >0 and <=30 seconds; capture >0 and <=600 seconds")

    async def bounded():
        timeout = args.scan_seconds + (args.seconds if args.device else 0) + 30
        await asyncio.wait_for(run(args), timeout=timeout)

    asyncio.run(bounded())


if __name__ == "__main__":
    main()
