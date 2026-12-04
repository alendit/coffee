"""Persist an explicitly selected scale and publish its native workspace API."""
try:
    import ujson as _json
except ImportError:
    import json as _json


SETTINGS_VERSION = 1
SETTINGS_VERSION_KEY = "scale_ver"
SETTINGS_BLOB_KEY = "scale_blob"
SETTINGS_BLOB_MAX_BYTES = 80
MAX_ACTION_RECEIPTS = 16


class ScaleActionError(Exception):
    def __init__(self, code, message):
        self.code = str(code)
        self.args = (str(message),)


class ScaleStorageError(Exception):
    def __init__(self, code, uncertain=False):
        self.code = str(code)
        self.uncertain = bool(uncertain)
        self.args = (self.code,)


def _valid_address(address):
    if not isinstance(address, str) or len(address) != 17:
        return False
    for index, char in enumerate(address):
        if index in (2, 5, 8, 11, 14):
            if char != ":":
                return False
        elif char not in "0123456789abcdefABCDEF":
            return False
    return True


def _valid_selection(record):
    return isinstance(record, dict) and set(record) == {
        "address", "address_type"} and _valid_address(record.get("address")) and \
        isinstance(record.get("address_type"), int) and \
        not isinstance(record.get("address_type"), bool) and \
        record["address_type"] in (0, 1)


class ScaleSelectionStorage:
    """One small versioned NVS blob in the existing Coffee namespace."""

    def __init__(self, nvs_factory=None):
        self._nvs_factory = nvs_factory

    def _new_handle(self):
        if self._nvs_factory is not None:
            return self._nvs_factory()
        import esp32
        return esp32.NVS("coffee")

    def load_record(self):
        try:
            handle = self._new_handle()
        except OSError:
            return {"state": "absent"}
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        try:
            version = handle.get_i32(SETTINGS_VERSION_KEY)
        except OSError:
            try:
                buffer = bytearray(SETTINGS_BLOB_MAX_BYTES)
                handle.get_blob(SETTINGS_BLOB_KEY, buffer)
            except OSError:
                return {"state": "absent"}
            except Exception as exc:
                return {"state": "corrupt", "error": type(exc).__name__}
            return {"state": "corrupt", "error": "missing_version"}
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        if version != SETTINGS_VERSION:
            return {"state": "corrupt", "error": "unsupported_version"}
        try:
            buffer = bytearray(SETTINGS_BLOB_MAX_BYTES)
            length = handle.get_blob(SETTINGS_BLOB_KEY, buffer)
            if isinstance(length, bool) or not isinstance(length, int) or \
                    length <= 0 or length > len(buffer):
                return {"state": "corrupt", "error": "invalid_blob_length"}
            record = _json.loads(bytes(buffer[:length]).decode())
            if not _valid_selection(record):
                return {"state": "corrupt", "error": "invalid_selection"}
            return {"state": "valid", "record": record}
        except OSError:
            return {"state": "corrupt", "error": "missing_blob"}
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}

    def save_record(self, record):
        if not _valid_selection(record):
            raise ScaleStorageError("invalid_selection")
        record = {"address": record["address"],
                  "address_type": int(record["address_type"])}
        encoded = _json.dumps(record).encode()
        if not encoded or len(encoded) > SETTINGS_BLOB_MAX_BYTES:
            raise ScaleStorageError("selection_blob_limit")
        before = self.load_record()
        if before.get("state") == "valid" and before.get("record") == record:
            return {"state": "saved", "unchanged": True}
        try:
            handle = self._new_handle()
            handle.set_blob(SETTINGS_BLOB_KEY, encoded)
            handle.set_i32(SETTINGS_VERSION_KEY, SETTINGS_VERSION)
            handle.commit()
        except Exception as exc:
            after = self.load_record()
            if after.get("state") == "valid" and after.get("record") == record:
                return {"state": "saved", "reconciled": True}
            unchanged = after.get("state") == before.get("state") and \
                after.get("record") == before.get("record") and \
                after.get("error") == before.get("error")
            raise ScaleStorageError(type(exc).__name__, not unchanged)
        after = self.load_record()
        if after.get("state") == "valid" and after.get("record") == record:
            return {"state": "saved"}
        raise ScaleStorageError("selection_readback_mismatch", True)


class ScaleService:
    """Thin Python workspace facade; all discovery and decoding stay native."""

    def __init__(self, native, storage=None, error=None, runtime_id=None):
        self.native = native
        self.storage = storage if storage is not None else ScaleSelectionStorage()
        self.runtime_id = runtime_id
        self._selection = None
        self._selection_state = "absent"
        self._storage_error = None
        self._native_error = str(error) if error is not None else None
        self._tare_visible_id = 0
        self._action_receipts = []
        if native is None:
            self._selection_state = "unavailable"
            return
        try:
            selection = self.storage.load_record()
            self._selection_state = selection.get("state", "corrupt")
            self._storage_error = selection.get("error")
            if self._selection_state == "valid":
                self._selection = dict(selection["record"])
                native.configure(self._selection["address"],
                                 self._selection["address_type"])
        except Exception as exc:
            self._selection_state = "corrupt"
            self._storage_error = type(exc).__name__

    def status(self):
        if self.native is None:
            return {"state": "unavailable", "stage": "native_import",
                    "error": self._native_error, "connected": False,
                    "selected_device": self._selection,
                    "selection_storage": {"state": self._selection_state,
                                           "error": self._storage_error},
                    "tare": {"request_id": 0, "state": "none"}}
        result = self.native.status()
        tare = result.get("tare", {})
        if tare.get("state") in ("verified", "unknown"):
            self._tare_visible_id = tare.get("request_id", 0)
        result["selection_storage"] = {
            "state": self._selection_state,
            "error": self._storage_error,
        }
        result["remembered_device"] = (dict(self._selection)
                                        if self._selection is not None else None)
        return result

    def start(self):
        if self.native is None:
            raise RuntimeError("native scale owner is unavailable")
        return self.native.start()

    def scan(self):
        if self.native is None:
            raise RuntimeError("native scale owner is unavailable")
        return self.native.scan()

    def select(self, candidate_id, scan_generation):
        if self.native is None:
            raise RuntimeError("native scale owner is unavailable")
        selected = self.native.select(candidate_id, scan_generation)
        record = {"address": selected["address"],
                  "address_type": selected["address_type"]}
        self._selection = record
        self._selection_state = "volatile"
        self._storage_error = None
        try:
            saved = self.storage.save_record(record)
        except ScaleStorageError as exc:
            self._storage_error = exc.code
            self._selection_state = "outcome_unknown" if exc.uncertain else "write_failed"
            saved = {"state": self._selection_state}
        except Exception as exc:
            self._storage_error = type(exc).__name__
            self._selection_state = "outcome_unknown"
            saved = {"state": self._selection_state}
        else:
            self._selection_state = "valid"
        return {"accepted": True, "selected_device": record,
                "persisted": saved.get("state") == "saved",
                "selection_storage": {"state": self._selection_state,
                                      "error": self._storage_error}}

    def tare(self):
        if self.native is None:
            raise RuntimeError("native scale owner is unavailable")
        return self.native.tare(self._tare_visible_id)

    def _diagnostic(self, name, *args):
        if self.native is None:
            return {"available": False, "reason": "native_owner_unavailable"}
        operation = getattr(self.native, name, None)
        if not callable(operation):
            return {"available": False,
                    "reason": "diagnostics_build_disabled"}
        return operation(*args)

    def link_diagnostics(self):
        """Read the bounded link event ring on explicit request."""
        return self._diagnostic("link_diagnostics")

    def att_trace_arm(self, duration_seconds):
        """Capture ATT traffic from the next connection for 1 to 45 seconds."""
        return self._diagnostic("att_trace_arm", duration_seconds)

    def att_trace_status(self):
        """Read compact metadata for the current ATT trace capture."""
        return self._diagnostic("att_trace_status")

    def att_trace_page(self, capture_id, cursor=0):
        """Read one detached ATT record page as bounded PDU hex."""
        return self._diagnostic("att_trace_page", capture_id, cursor)

    def att_trace_stop(self):
        """Freeze the active ATT trace capture."""
        return self._diagnostic("att_trace_stop")

    @staticmethod
    def _valid_identity(value, maximum):
        if not isinstance(value, str) or not 1 <= len(value) <= maximum:
            return False
        for character in value:
            code = ord(character)
            if not (48 <= code <= 57 or 65 <= code <= 90 or
                    97 <= code <= 122 or character in "-_"):
                return False
        return True

    def _find_action_receipt(self, client_id, request_id):
        for receipt in self._action_receipts:
            if receipt["client_id"] == client_id and \
                    receipt["request_id"] == request_id:
                return receipt
        return None

    def action(self, runtime_id, client_id, request_id, action,
               candidate_id=None, scan_generation=None):
        """Apply one typed scale operation once and retain a bounded receipt."""
        if not isinstance(runtime_id, str) or not runtime_id or \
                runtime_id != self.runtime_id:
            raise ScaleActionError("stale_runtime", "scale action targets another runtime")
        if not self._valid_identity(client_id, 64):
            raise ScaleActionError("invalid_client_id", "client id is invalid")
        if not self._valid_identity(request_id, 96):
            raise ScaleActionError("invalid_request_id", "request id is invalid")
        if action not in ("start", "scan", "select", "tare"):
            raise ScaleActionError("invalid_action", "scale action is unsupported")
        if action == "select":
            if isinstance(candidate_id, bool) or not isinstance(candidate_id, int) or \
                    not 0 <= candidate_id < 8:
                raise ScaleActionError("invalid_candidate", "candidate id is invalid")
            if isinstance(scan_generation, bool) or \
                    not isinstance(scan_generation, int) or \
                    not 0 <= scan_generation <= 0xffffffff:
                raise ScaleActionError("invalid_scan_generation",
                                       "scan generation is invalid")
        elif candidate_id is not None or scan_generation is not None:
            raise ScaleActionError("invalid_action_fields",
                                   "only selection accepts a candidate")

        fingerprint = (action, candidate_id, scan_generation)
        previous = self._find_action_receipt(client_id, request_id)
        if previous is not None:
            if previous["fingerprint"] != fingerprint or \
                    previous["runtime_id"] != runtime_id:
                raise ScaleActionError("request_id_conflict",
                                       "scale request id was used for another action")
            result = dict(previous["receipt"])
            result["duplicate"] = True
            return result

        if self.native is None:
            raise ScaleActionError("scale_unavailable", "native scale owner is unavailable")
        if action == "select":
            state = self.status()
            candidates = state.get("candidates", [])
            if state.get("scan_generation") != scan_generation or \
                    not any(item.get("candidate_id") == candidate_id and
                            item.get("scan_generation") == scan_generation
                            for item in candidates):
                raise ScaleActionError("stale_candidate",
                                       "candidate is no longer available in this scan")

        record = {"runtime_id": runtime_id, "client_id": client_id,
                  "request_id": request_id, "fingerprint": fingerprint,
                  "receipt": None}
        self._action_receipts.append(record)
        if len(self._action_receipts) > MAX_ACTION_RECEIPTS:
            self._action_receipts.pop(0)
        try:
            if action == "start":
                value = self.start()
            elif action == "scan":
                value = self.scan()
            elif action == "select":
                value = self.select(candidate_id, scan_generation)
            else:
                value = self.tare()
            receipt = {"state": "completed", "runtime_id": runtime_id,
                       "client_id": client_id, "request_id": request_id,
                       "action": action, "result": value}
        except Exception as exc:
            # The HTTP caller may have lost the response after native admission.
            # Preserve the identity and never invoke the same action again.
            receipt = {"state": "unknown", "runtime_id": runtime_id,
                       "client_id": client_id, "request_id": request_id,
                       "action": action, "error": type(exc).__name__}
        record["receipt"] = receipt
        return dict(receipt)

    def reconcile_action(self, runtime_id, client_id, request_id):
        if not isinstance(runtime_id, str) or runtime_id != self.runtime_id:
            raise ScaleActionError("stale_runtime", "scale request targets another runtime")
        if not self._valid_identity(client_id, 64):
            raise ScaleActionError("invalid_client_id", "client id is invalid")
        if not self._valid_identity(request_id, 96):
            raise ScaleActionError("invalid_request_id", "request id is invalid")
        receipt = self._find_action_receipt(client_id, request_id)
        if receipt is None or receipt.get("receipt") is None:
            return {"state": "not_found", "client_id": client_id,
                    "request_id": request_id}
        # Return only this scale-scoped receipt, never a generic workspace job.
        return dict(receipt["receipt"])
