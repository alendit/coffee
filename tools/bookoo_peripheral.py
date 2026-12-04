#!/usr/bin/env python3
"""Run a bounded CoreBluetooth peripheral that exercises Coffee's Bookoo GATT owner."""

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import signal
import sys
import time

import objc
from CoreBluetooth import (
    CBATTErrorInvalidOffset,
    CBATTErrorReadNotPermitted,
    CBATTErrorSuccess,
    CBATTErrorWriteNotPermitted,
    CBAdvertisementDataLocalNameKey,
    CBAdvertisementDataServiceUUIDsKey,
    CBAttributePermissionsReadable,
    CBAttributePermissionsWriteable,
    CBCharacteristicPropertyNotify,
    CBCharacteristicPropertyRead,
    CBCharacteristicPropertyWrite,
    CBCharacteristicPropertyWriteWithoutResponse,
    CBManagerStatePoweredOff,
    CBManagerStatePoweredOn,
    CBManagerStateUnauthorized,
    CBManagerStateUnsupported,
    CBMutableCharacteristic,
    CBMutableService,
    CBPeripheralManager,
    CBUUID,
)
from Foundation import NSDate, NSData, NSDefaultRunLoopMode, NSRunLoop, NSObject


SERVICE_UUID = "0FFE"
WEIGHT_UUID = "FF11"
COMMAND_UUID = "FF12"
LOCAL_NAME = "BOOKOO-DIAG"
INTERVAL_SECONDS = 0.100
MAX_SECONDS = 600


def build_weight_frame(weight_cg=1234, flow_cg_s=0, timer_ms=0):
    """Build the production 20-byte Bookoo 0x03/0x0b weight frame."""
    if not 0 <= abs(weight_cg) <= 0xFFFFFF:
        raise ValueError("weight_cg magnitude must fit in 24 bits")
    if not 0 <= abs(flow_cg_s) <= 0xFFFF:
        raise ValueError("flow_cg_s magnitude must fit in 16 bits")
    if not 0 <= timer_ms <= 0xFFFFFF:
        raise ValueError("timer_ms must fit in 24 bits")

    frame = bytearray(20)
    frame[0:2] = b"\x03\x0b"
    frame[2:5] = timer_ms.to_bytes(3, "big")
    frame[5] = 1  # grams
    frame[6] = ord("-" if weight_cg < 0 else "+")
    frame[7:10] = abs(weight_cg).to_bytes(3, "big")
    frame[10] = ord("-" if flow_cg_s < 0 else "+")
    frame[11:13] = abs(flow_cg_s).to_bytes(2, "big")
    frame[13] = 100  # battery percent
    frame[17] = 0  # smoothing byte
    checksum = 0
    for byte in frame[:-1]:
        checksum ^= byte
    frame[-1] = checksum
    return bytes(frame)


def validate_weight_frame(frame):
    if len(frame) != 20 or frame[:2] != b"\x03\x0b":
        return False
    if frame[5] not in (1, 2) or frame[6] not in (ord("+"), ord("-")):
        return False
    if frame[10] not in (ord("+"), ord("-")) or frame[13] > 100:
        return False
    checksum = 0
    for byte in frame:
        checksum ^= byte
    return checksum == 0


class PeripheralDelegate(NSObject):
    def initWithProbe_(self, probe):
        self = objc.super(PeripheralDelegate, self).init()
        if self is None:
            return None
        self.probe = probe
        return self

    def peripheralManagerDidUpdateState_(self, manager):
        self.probe.manager_state_changed(manager)

    def peripheralManager_didAddService_error_(self, manager, service, error):
        self.probe.service_added(manager, error)

    def peripheralManagerDidStartAdvertising_error_(self, manager, error):
        self.probe.advertising_started(error)

    def peripheralManager_central_didSubscribeToCharacteristic_(
            self, manager, central, characteristic):
        self.probe.subscribed(central, characteristic)

    def peripheralManager_central_didUnsubscribeFromCharacteristic_(
            self, manager, central, characteristic):
        self.probe.unsubscribed(central, characteristic)

    def peripheralManagerIsReadyToUpdateSubscribers_(self, manager):
        self.probe.ready_to_update()

    def peripheralManager_didReceiveReadRequest_(self, manager, request):
        self.probe.read_request(manager, request)

    def peripheralManager_didReceiveWriteRequests_(self, manager, requests):
        self.probe.write_requests(manager, requests)


class BookooPeripheralProbe:
    def __init__(self, stream, seconds):
        self.stream = stream
        self.seconds = seconds
        self.started = time.monotonic()
        self.deadline = self.started + seconds
        self.stop_requested = False
        self.fatal_error = False
        self.manager = None
        self.service = None
        self.weight_characteristic = None
        self.command_characteristic = None
        self.service_request_pending = False
        self.advertising_request_pending = False
        self.advertising = False
        self.subscribers = set()
        self.ready_for_updates = True
        self.pending_sequence = None
        self.sent_count = 0
        self.next_due = self.started
        self.frame = build_weight_frame()
        if not validate_weight_frame(self.frame):
            raise RuntimeError("generated Bookoo frame failed its offline check")

    def log(self, event, **fields):
        record = {
            "time_utc": datetime.now(timezone.utc).isoformat(
                timespec="milliseconds").replace("+00:00", "Z"),
            "elapsed_ms": int((time.monotonic() - self.started) * 1000),
            "event": event,
        }
        record.update(fields)
        self.stream.write(json.dumps(record, sort_keys=True) + "\n")
        self.stream.flush()

    @staticmethod
    def _error_text(error):
        return None if error is None else str(error)

    @staticmethod
    def _uuid_string(characteristic):
        return characteristic.UUID().UUIDString().upper()

    @staticmethod
    def _central_id(central):
        return central.identifier().UUIDString()

    def _fail(self, event, error=None, **fields):
        fields.setdefault("error", self._error_text(error))
        self.log(event, **fields)
        self.fatal_error = True

    def manager_state_changed(self, manager):
        self.manager = manager
        state = manager.state()
        self.log("manager_state", state=int(state))
        if state == CBManagerStatePoweredOn:
            if (not self.service_request_pending and
                    not self.advertising_request_pending and
                    not self.advertising):
                self.service_request_pending = True
                manager.addService_(self.service)
        else:
            self.advertising = False
            self.advertising_request_pending = False
            self.service_request_pending = False
            self.subscribers.clear()
            self.pending_sequence = None
            self.ready_for_updates = True
            if state in (CBManagerStatePoweredOff,
                         CBManagerStateUnauthorized,
                         CBManagerStateUnsupported):
                self._fail("manager_unavailable", state=int(state))

    def service_added(self, manager, error):
        self.service_request_pending = False
        if error is not None:
            self._fail("service_add_error", error)
            return
        if self.advertising_request_pending:
            return
        self.advertising_request_pending = True
        advertisement = {
            CBAdvertisementDataLocalNameKey: LOCAL_NAME,
            CBAdvertisementDataServiceUUIDsKey: [self.service.UUID()],
        }
        manager.startAdvertising_(advertisement)
        self.log("advertising_requested", name=LOCAL_NAME,
                 service_uuid=SERVICE_UUID)

    def advertising_started(self, error):
        self.advertising_request_pending = False
        if error is not None:
            self._fail("advertising_error", error)
            return
        self.advertising = True
        self.log("advertising_started", name=LOCAL_NAME,
                 service_uuid=SERVICE_UUID)

    def subscribed(self, central, characteristic):
        central_id = self._central_id(central)
        characteristic_uuid = self._uuid_string(characteristic)
        if characteristic_uuid == WEIGHT_UUID:
            self.subscribers.add(central_id)
            self.next_due = time.monotonic()
        self.log("subscribed", central=central_id,
                 characteristic=characteristic_uuid)

    def unsubscribed(self, central, characteristic):
        central_id = self._central_id(central)
        characteristic_uuid = self._uuid_string(characteristic)
        if characteristic_uuid == WEIGHT_UUID:
            self.subscribers.discard(central_id)
            if not self.subscribers:
                self.pending_sequence = None
                self.ready_for_updates = True
        self.log("unsubscribed", central=central_id,
                 characteristic=characteristic_uuid)

    def ready_to_update(self):
        self.ready_for_updates = True
        self.log("subscribers_ready")

    def read_request(self, manager, request):
        characteristic_uuid = self._uuid_string(request.characteristic())
        offset = request.offset()
        if characteristic_uuid != WEIGHT_UUID:
            result = CBATTErrorReadNotPermitted
            sent = b""
        elif offset < 0 or offset > len(self.frame):
            result = CBATTErrorInvalidOffset
            sent = b""
        else:
            sent = self.frame[offset:]
            request.setValue_(NSData.dataWithBytes_length_(sent, len(sent)))
            result = CBATTErrorSuccess
        manager.respondToRequest_withResult_(request, result)
        self.log("read_request", characteristic=characteristic_uuid,
                 offset=offset, result=int(result), payload_hex=sent.hex())

    def write_requests(self, manager, requests):
        for request in requests:
            characteristic_uuid = self._uuid_string(request.characteristic())
            value = request.value()
            payload = b"" if value is None else bytes(value)
            manager.respondToRequest_withResult_(
                request, CBATTErrorWriteNotPermitted)
            self.log("write_rejected", characteristic=characteristic_uuid,
                     payload_hex=payload.hex(),
                     result=int(CBATTErrorWriteNotPermitted))

    def send_if_due(self):
        now = time.monotonic()
        if (not self.advertising or not self.subscribers or
                not self.ready_for_updates or now < self.next_due):
            return
        if self.pending_sequence is None:
            self.pending_sequence = self.sent_count + 1
        payload = NSData.dataWithBytes_length_(self.frame, len(self.frame))
        accepted = self.manager.updateValue_forCharacteristic_onSubscribedCentrals_(
            payload, self.weight_characteristic, None)
        if not accepted:
            self.ready_for_updates = False
            self.log("backpressure", sequence=self.pending_sequence,
                     payload_hex=self.frame.hex())
            return
        sequence = self.pending_sequence
        self.sent_count = sequence
        self.pending_sequence = None
        self.next_due = now + INTERVAL_SECONDS
        self.log("notify_sent", sequence=sequence, payload_hex=self.frame.hex())

    def run(self):
        run_loop = NSRunLoop.currentRunLoop()
        try:
            service_uuid = CBUUID.UUIDWithString_(SERVICE_UUID)
            weight_uuid = CBUUID.UUIDWithString_(WEIGHT_UUID)
            command_uuid = CBUUID.UUIDWithString_(COMMAND_UUID)
            self.weight_characteristic = CBMutableCharacteristic.alloc().initWithType_properties_value_permissions_(
                weight_uuid,
                CBCharacteristicPropertyNotify | CBCharacteristicPropertyRead,
                None,
                CBAttributePermissionsReadable)
            self.command_characteristic = CBMutableCharacteristic.alloc().initWithType_properties_value_permissions_(
                command_uuid,
                CBCharacteristicPropertyWrite |
                CBCharacteristicPropertyWriteWithoutResponse |
                CBCharacteristicPropertyNotify,
                None,
                CBAttributePermissionsWriteable)
            self.service = CBMutableService.alloc().initWithType_primary_(
                service_uuid, True)
            self.service.setCharacteristics_([
                self.weight_characteristic, self.command_characteristic])
            delegate = PeripheralDelegate.alloc().initWithProbe_(self)
            self.manager = CBPeripheralManager.alloc().initWithDelegate_queue_options_(
                delegate, None, None)
            self.log("started", service_uuid=SERVICE_UUID,
                     notify_uuid=WEIGHT_UUID, command_uuid=COMMAND_UUID,
                     interval_ms=int(INTERVAL_SECONDS * 1000),
                     seconds=self.seconds, payload_hex=self.frame.hex())
            while not self.stop_requested and not self.fatal_error:
                now = time.monotonic()
                if now >= self.deadline:
                    break
                self.send_if_due()
                now = time.monotonic()
                wake_at = self.deadline
                if (self.advertising and self.subscribers and
                        self.ready_for_updates):
                    wake_at = min(wake_at, self.next_due)
                wait = min(1.0, max(0.0, wake_at - now))
                run_loop.runMode_beforeDate_(
                    NSDefaultRunLoopMode,
                    NSDate.dateWithTimeIntervalSinceNow_(wait))
        finally:
            if self.manager is not None:
                try:
                    self.manager.stopAdvertising()
                except Exception as error:
                    self.log("cleanup_error", operation="stop_advertising",
                             error=repr(error))
                try:
                    self.manager.removeAllServices()
                except Exception as error:
                    self.log("cleanup_error", operation="remove_services",
                             error=repr(error))
                self.log("stopped", sent=self.sent_count,
                         pending=self.pending_sequence)
        return 1 if self.fatal_error else 0


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=60,
                        help="run duration, from 0 through 600 seconds")
    parser.add_argument("--output", type=Path, required=True,
                        help="new JSONL file path; an existing file is rejected")
    args = parser.parse_args(argv)
    if not 0 < args.seconds <= MAX_SECONDS:
        parser.error("--seconds must be greater than 0 and at most 600")
    return args


def main(argv=None):
    args = parse_args(argv)
    try:
        stream = args.output.open("x", encoding="utf-8", buffering=1)
    except FileExistsError:
        print("output already exists: %s" % args.output, file=sys.stderr)
        return 2
    except OSError as error:
        print("cannot create output %s: %s" % (args.output, error),
              file=sys.stderr)
        return 2

    probe = BookooPeripheralProbe(stream, args.seconds)
    previous_handler = signal.getsignal(signal.SIGINT)
    signal.signal(signal.SIGINT, lambda signum, frame: setattr(
        probe, "stop_requested", True))
    try:
        try:
            return probe.run()
        except Exception as error:
            probe.log("probe_error", error=repr(error))
            print("peripheral probe failed: %s" % error, file=sys.stderr)
            return 1
    finally:
        signal.signal(signal.SIGINT, previous_handler)
        stream.close()


if __name__ == "__main__":
    sys.exit(main())
