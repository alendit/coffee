"""Redacted Home Assistant wake webhook configuration and one-shot worker."""
try:
    import ujson as _json
except ImportError:
    import json as _json

try:
    import _thread
except ImportError:
    _thread = None


WAKE_VERSION = 1
WAKE_VERSION_KEY = "wake_cfg_ver"
WAKE_BLOB_KEY = "wake_cfg_blob"
WAKE_BLOB_MAX_BYTES = 640
MAX_WAKE_URL_BYTES = 512
MAX_WAKE_RECEIPTS = 16


class WakeConfigError(Exception):
    def __init__(self, code):
        self.code = str(code)
        self.args = (self.code,)


def _valid_local_host(host):
    lowered = host.lower().rstrip(".")
    if lowered in ("localhost", "homeassistant") or lowered.endswith(".local"):
        return True
    if lowered.startswith("[") and lowered.endswith("]"):
        address = lowered[1:-1]
        if not all(char in "0123456789abcdef:" for char in address):
            return False
        return address == "::1" or address.startswith(("fc", "fd", "fe80:"))
    parts = lowered.split(".")
    if len(parts) != 4:
        return False
    try:
        octets = [int(part) for part in parts]
    except ValueError:
        return False
    if any(part < 0 or part > 255 for part in octets):
        return False
    return octets[0] in (10, 127) or \
        octets[0] == 192 and octets[1] == 168 or \
        octets[0] == 172 and 16 <= octets[1] <= 31


def parse_wake_url(url):
    if not isinstance(url, str) or not url or len(url.encode("utf-8")) > \
            MAX_WAKE_URL_BYTES:
        raise WakeConfigError("invalid_url")
    if any(ord(char) <= 32 or ord(char) >= 127 or char in "\\#" for char in url):
        raise WakeConfigError("invalid_url")
    if url.startswith("http://"):
        scheme, default_port, remainder = "http", 80, url[7:]
    elif url.startswith("https://"):
        raise WakeConfigError("https_unsupported")
    else:
        raise WakeConfigError("invalid_url")
    slash = remainder.find("/")
    query = remainder.find("?")
    ends = [value for value in (slash, query) if value >= 0]
    authority_end = min(ends) if ends else len(remainder)
    authority = remainder[:authority_end]
    target = remainder[authority_end:] or "/"
    if not authority or "@" in authority:
        raise WakeConfigError("invalid_url")
    if authority.startswith("["):
        closing = authority.find("]")
        if closing < 0:
            raise WakeConfigError("invalid_url")
        host = authority[:closing + 1]
        suffix = authority[closing + 1:]
        if suffix:
            if not suffix.startswith(":"):
                raise WakeConfigError("invalid_url")
            port_text = suffix[1:]
        else:
            port_text = ""
    else:
        if authority.count(":") > 1:
            raise WakeConfigError("invalid_url")
        if ":" in authority:
            host, port_text = authority.rsplit(":", 1)
        else:
            host, port_text = authority, ""
    if not host or not _valid_local_host(host):
        raise WakeConfigError("nonlocal_url")
    if port_text:
        if not port_text.isdigit():
            raise WakeConfigError("invalid_url")
        port = int(port_text)
    else:
        port = default_port
    if not 1 <= port <= 65535 or not target.startswith("/") or \
            "\r" in target or "\n" in target:
        raise WakeConfigError("invalid_url")
    return {"scheme": scheme, "host": host.strip("[]"),
            "port": port, "target": target}


class WakeSettingsStorage:
    """Small versioned NVS record; public callers only receive redaction."""

    def __init__(self, nvs_factory=None):
        self._nvs_factory = nvs_factory

    def _new_handle(self):
        if self._nvs_factory is not None:
            return self._nvs_factory()
        import esp32
        return esp32.NVS("coffee")

    def load(self):
        try:
            handle = self._new_handle()
            version = handle.get_i32(WAKE_VERSION_KEY)
            if version != WAKE_VERSION:
                return {"state": "corrupt"}
            buffer = bytearray(WAKE_BLOB_MAX_BYTES)
            length = handle.get_blob(WAKE_BLOB_KEY, buffer)
            if not _valid_length(length):
                return {"state": "corrupt"}
            value = _json.loads(bytes(buffer[:length]).decode())
            if not isinstance(value, dict) or set(value) != {"method", "url"} or \
                    value.get("method") != "POST" or not isinstance(
                        value.get("url"), str):
                return {"state": "corrupt"}
            if value["url"]:
                parse_wake_url(value["url"])
            return {"state": "valid", "record": value}
        except OSError:
            return {"state": "absent"}
        except Exception:
            return {"state": "corrupt"}

    def save(self, method, url):
        if method != "POST" or not isinstance(url, str):
            raise WakeConfigError("invalid_config")
        if url:
            parse_wake_url(url)
        record = {"method": method, "url": url}
        blob = _json.dumps(record).encode("utf-8")
        if not blob or len(blob) > WAKE_BLOB_MAX_BYTES:
            raise WakeConfigError("invalid_config")
        try:
            handle = self._new_handle()
            handle.set_blob(WAKE_BLOB_KEY, blob)
            handle.set_i32(WAKE_VERSION_KEY, WAKE_VERSION)
            handle.commit()
        except Exception:
            after = self.load()
            if after.get("state") != "valid" or after.get("record") != record:
                raise WakeConfigError("storage_write_failed")
        return {"state": "saved"}


def _valid_length(value):
    return isinstance(value, int) and not isinstance(value, bool) and \
        1 <= value <= WAKE_BLOB_MAX_BYTES


class WakeService:
    """Accept one authenticated request and perform one bounded HTTP call."""

    def __init__(self, runtime_id, storage=None, thread_module=None):
        self.runtime_id = runtime_id
        self.storage = storage or WakeSettingsStorage()
        self._thread = thread_module or _thread
        self._record = {"method": "POST", "url": ""}
        self._storage_state = "absent"
        self._storage_error = None
        loaded = self.storage.load()
        self._storage_state = loaded.get("state", "corrupt")
        if self._storage_state == "valid":
            self._record = dict(loaded["record"])
        elif self._storage_state == "corrupt":
            self._storage_error = "configuration_corrupt"
        self._lock = self._thread.allocate_lock() if self._thread is not None else None
        self._pending = None
        self._service_started = False
        self._worker_started = False
        self._state = "idle"
        self._last_result = None
        self._receipts = []

    def _acquire(self):
        if self._lock is not None:
            self._lock.acquire()

    def _release(self):
        if self._lock is not None:
            self._lock.release()

    def start(self):
        if self._service_started:
            return True
        if self._thread is None:
            self._state = "unavailable"
            return False
        self._service_started = True
        self._state = "idle"
        return True

    def configure(self, method, url):
        result = self.storage.save(method, url)
        self._acquire()
        try:
            self._record = {"method": method, "url": url}
            self._storage_state = "valid"
            self._storage_error = None
        finally:
            self._release()
        return result

    def status(self):
        self._acquire()
        try:
            return {"configured": bool(self._record.get("url")),
                    "method": self._record.get("method", "POST"),
                    "state": self._state,
                    "last_result": self._last_result,
                    "storage_state": self._storage_state,
                    "storage_error": self._storage_error}
        finally:
            self._release()

    def _find_receipt(self, request_id):
        for item in reversed(self._receipts):
            if item["request_id"] == request_id:
                return item
        return None

    def request(self, runtime_id, request_id):
        if runtime_id != self.runtime_id:
            raise WakeConfigError("stale_runtime")
        if not isinstance(request_id, str) or not 1 <= len(request_id) <= 96:
            raise WakeConfigError("invalid_request_id")
        self._acquire()
        try:
            previous = self._find_receipt(request_id)
            if previous is not None:
                return dict(previous)
            if not self._record.get("url"):
                raise WakeConfigError("wake_not_configured")
            if not self._service_started or self._thread is None or \
                    self._worker_started or self._pending is not None or \
                    self._state == "running":
                raise WakeConfigError("wake_busy")
            receipt = {"request_id": request_id, "state": "queued"}
            self._receipts.append(receipt)
            while len(self._receipts) > MAX_WAKE_RECEIPTS:
                self._receipts.pop(0)
            self._pending = {"receipt": receipt,
                             "config": dict(self._record)}
            self._state = "queued"
            self._worker_started = True
            job = self._pending
            admitted_receipt = dict(receipt)
        finally:
            self._release()
        try:
            self._thread.start_new_thread(self._worker, ())
        except Exception:
            self._acquire()
            try:
                if self._pending is job and self._worker_started:
                    self._pending = None
                    self._worker_started = False
                    receipt["state"] = "failed"
                    receipt["error"] = "worker_unavailable"
                    self._state = "failed"
                    self._last_result = "failed"
            finally:
                self._release()
            raise WakeConfigError("wake_busy")
        return admitted_receipt

    def _worker(self):
        self._acquire()
        try:
            job = self._pending
            if job is None:
                self._worker_started = False
                if self._state == "queued":
                    self._state = "idle"
                return
            self._pending = None
            self._state = "running"
            job["receipt"]["state"] = "running"
        finally:
            self._release()
        try:
            result = self._perform(job["config"])
            if not isinstance(result, dict) or result.get("state") not in (
                    "completed", "failed", "unknown"):
                result = {"state": "failed"}
        except Exception:
            result = {"state": "failed"}
        self._acquire()
        try:
            job["receipt"]["state"] = result["state"]
            if "http_status" in result:
                job["receipt"]["http_status"] = result["http_status"]
            self._state = result["state"]
            self._last_result = result["state"]
            self._worker_started = False
        finally:
            self._release()

    @staticmethod
    def _perform(config):
        parsed = parse_wake_url(config.get("url"))
        import socket
        client = None
        sent = False
        try:
            addresses = socket.getaddrinfo(parsed["host"], parsed["port"],
                                            0, socket.SOCK_STREAM)
            if not addresses:
                return {"state": "failed"}
            client = socket.socket()
            client.settimeout(3)
            client.connect(addresses[0][-1])
            host = parsed["host"]
            host_header = "[%s]" % host if ":" in host else host
            if parsed["port"] != 80:
                host_header = "%s:%d" % (host_header, parsed["port"])
            request = ("POST %s HTTP/1.1\r\nHost: %s\r\n"
                       "Content-Length: 0\r\nConnection: close\r\n\r\n") % \
                (parsed["target"], host_header)
            payload = request.encode("ascii")
            client.sendall(payload)
            sent = True
            response = client.recv(256)
            if isinstance(response, bytes):
                response = response.decode("ascii", "ignore")
            if not isinstance(response, str):
                return {"state": "unknown"}
            first = response.split("\r\n", 1)[0].split()
            status = int(first[1]) if len(first) >= 2 else 0
            return {"state": "completed" if 200 <= status < 300 else "failed",
                    "http_status": status}
        except Exception:
            return {"state": "unknown" if sent else "failed"}
        finally:
            if client is not None:
                try:
                    client.close()
                except Exception:
                    pass
