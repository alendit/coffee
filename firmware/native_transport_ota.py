"""OTA, target, resource-history, and job APIs."""

try:
    from .native_transport_core import (
        MAX_LOG_PAGE_BYTES,
        MAX_OTA_IMAGE_BYTES,
        MAX_RESOURCE_LOG_LINE_BYTES,
        NativeTransportError,
        RESOURCE_LOG_NAMES
    )
except ImportError:
    from native_transport_core import (
        MAX_LOG_PAGE_BYTES,
        MAX_OTA_IMAGE_BYTES,
        MAX_RESOURCE_LOG_LINE_BYTES,
        NativeTransportError,
        RESOURCE_LOG_NAMES
    )

import math

class _NativeTransportOtaMixin:
    @staticmethod
    def _ota_identity(value, field):
        if not isinstance(value, str) or len(value) != 64 or \
                any(char not in "0123456789abcdef" for char in value):
            raise NativeTransportError("invalid_ota_%s" % field,
                                       "%s must be 64 lowercase hex digits" % field)
        return value

    def ota_upload_begin(self, transaction_id, size, sha256, release_id):
        self._ota_identity(transaction_id, "transaction_id")
        self._ota_identity(sha256, "sha256")
        self._ota_identity(release_id, "release_id")
        if isinstance(size, bool) or not isinstance(size, int) or \
                not 1 <= size <= MAX_OTA_IMAGE_BYTES:
            raise NativeTransportError("invalid_ota_size",
                                       "firmware size exceeds the main slot")
        try:
            return dict(self._require_driver().ota_upload_begin(
                transaction_id, size, sha256, release_id))
        except Exception as exc:
            raise NativeTransportError("ota_upload_rejected", str(exc))

    def ota_candidate_restore(self, transaction_id, size, sha256, release_id):
        self._ota_identity(transaction_id, "transaction_id")
        self._ota_identity(sha256, "sha256")
        self._ota_identity(release_id, "release_id")
        if isinstance(size, bool) or not isinstance(size, int) or \
                not 1 <= size <= MAX_OTA_IMAGE_BYTES:
            raise NativeTransportError("invalid_ota_size",
                                       "firmware size exceeds the main slot")
        try:
            return dict(self._require_driver().ota_candidate_restore(
                transaction_id, size, sha256, release_id))
        except Exception as exc:
            raise NativeTransportError("ota_candidate_restore_rejected", str(exc))

    def ota_upload_stream(self, transaction_id, offset, socket_fd, prefix, length):
        self._ota_identity(transaction_id, "transaction_id")
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise NativeTransportError("invalid_ota_offset", "OTA offset must be nonnegative")
        if not isinstance(prefix, bytes) or len(prefix) > 512 or \
                not isinstance(length, int) or isinstance(length, bool) or \
                not 1 <= length <= 1024 * 1024 or len(prefix) > length:
            raise NativeTransportError("invalid_ota_stream", "OTA stream is outside bounds")
        try:
            return dict(self._require_driver().ota_upload_stream(
                transaction_id, offset, socket_fd, prefix, length))
        except Exception as exc:
            raise NativeTransportError("ota_upload_rejected", str(exc))

    def ota_upload_complete(self, transaction_id):
        self._ota_identity(transaction_id, "transaction_id")
        try:
            return dict(self._require_driver().ota_upload_complete(transaction_id))
        except Exception as exc:
            raise NativeTransportError("ota_finalize_rejected", str(exc))

    def ota_status(self, transaction_id=None):
        if transaction_id is not None:
            self._ota_identity(transaction_id, "transaction_id")
        try:
            return dict(self._require_driver().ota_status(transaction_id))
        except Exception as exc:
            raise NativeTransportError("ota_status_failed", str(exc))

    def ota_activate(self, transaction_id, machine_off):
        self._ota_identity(transaction_id, "transaction_id")
        if machine_off is not True:
            raise NativeTransportError(
                "machine_off_required",
                "confirm that the coffee machine is off before activation")
        try:
            return dict(self._require_driver().ota_activate(
                transaction_id, True))
        except Exception as exc:
            raise NativeTransportError("ota_activation_rejected", str(exc))

    def confirm_boot(self, release_id):
        self._ota_identity(release_id, "release_id")
        try:
            job_id = self._require_driver().boot_confirm(release_id)
        except Exception as exc:
            raise NativeTransportError("ota_confirmation_rejected", str(exc))
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise NativeTransportError("ota_confirmation_rejected",
                                       "native confirmation job id is invalid")
        return {"job_id": job_id, "state": "queued"}

    def boot_confirmation_status(self, job_id):
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise NativeTransportError("invalid_ota_job_id",
                                       "confirmation job id must be positive")
        try:
            return dict(self._require_driver().boot_confirm_status(job_id))
        except Exception as exc:
            raise NativeTransportError("ota_confirmation_status_failed", str(exc))

    def set_target(self, temperature_c):
        if isinstance(temperature_c, bool) or \
                not isinstance(temperature_c, (int, float)) or \
                not math.isfinite(float(temperature_c)) or \
                not 0.0 <= float(temperature_c) <= 150.0:
            raise NativeTransportError("invalid_target",
                                       "target temperature must be from 0 to 150 C")
        try:
            job_id = self._require_driver().set_target(float(temperature_c))
        except Exception as exc:
            raise NativeTransportError("target_update_failed", str(exc))
        return {"job_id": job_id, "state": "queued"}

    def set_target_profile(self, temperature_c):
        """Install Python's canonical target before the native plane starts."""
        if isinstance(temperature_c, bool) or \
                not isinstance(temperature_c, (int, float)) or \
                not math.isfinite(float(temperature_c)) or \
                not 0.0 <= float(temperature_c) <= 150.0:
            raise NativeTransportError("invalid_target",
                                       "target temperature must be from 0 to 150 C")
        try:
            result = self._require_driver().set_target_profile(float(temperature_c))
        except Exception as exc:
            raise NativeTransportError("target_profile_failed", str(exc))
        if result is not True:
            raise NativeTransportError("target_profile_failed",
                                       "native target profile was not accepted")
        return {"state": "accepted", "target_temperature_c": float(temperature_c)}

    def set_steam_target_profile(self, temperature_c):
        """Install the raw steam target used by native telemetry/display."""
        if isinstance(temperature_c, bool) or \
                not isinstance(temperature_c, (int, float)) or \
                not math.isfinite(float(temperature_c)) or \
                not 0.0 <= float(temperature_c) <= 150.0:
            raise NativeTransportError("invalid_steam_target",
                "steam target must be from 0 to 150 C")
        try:
            result = self._require_driver().set_steam_target_profile(
                float(temperature_c))
        except Exception as exc:
            raise NativeTransportError("steam_target_profile_failed", str(exc))
        if result is not True:
            raise NativeTransportError("steam_target_profile_failed",
                "native steam target profile was not accepted")
        return {"state": "accepted",
                "steam_target_temperature_c": float(temperature_c)}

    def log_files(self):
        try:
            files = self._require_driver().log_files()
        except Exception as exc:
            raise NativeTransportError("log_catalog_failed", str(exc))
        return [dict(item) for item in files]

    def resource_history_submit(self, line):
        if not isinstance(line, str) or not line.endswith("\n"):
            raise NativeTransportError(
                "invalid_resource_row", "resource row must be one JSONL string")
        if len(line.encode("utf-8")) > MAX_RESOURCE_LOG_LINE_BYTES:
            raise NativeTransportError(
                "invalid_resource_row", "resource row exceeds the configured limit")
        try:
            accepted = self._require_driver().resource_history_submit(line)
        except Exception as exc:
            raise NativeTransportError("resource_history_rejected", str(exc))
        if accepted is not True:
            raise NativeTransportError(
                "resource_history_rejected", "resource row was not admitted")
        return {"state": "queued"}

    def request_log_range(self, filename, offset, length):
        if not isinstance(filename, str) or not (
                filename.startswith("capture-") or
                filename in RESOURCE_LOG_NAMES) or \
                "/" in filename or "\\" in filename or ".." in filename:
            raise NativeTransportError("invalid_log_name", "invalid log filename")
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise NativeTransportError("invalid_log_range", "offset must be nonnegative")
        if isinstance(length, bool) or not isinstance(length, int) or \
                length < 1 or length > MAX_LOG_PAGE_BYTES:
            raise NativeTransportError(
                "invalid_log_range", "length must be from 1 to %d bytes" %
                MAX_LOG_PAGE_BYTES)
        try:
            job_id = self._require_driver().request_log_range(filename, offset, length)
        except Exception as exc:
            raise NativeTransportError("log_range_rejected", str(exc))
        return {"job_id": job_id, "state": "queued"}

    def job(self, job_id):
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise NativeTransportError("invalid_job_id", "job id must be positive")
        try:
            return dict(self._require_driver().job(job_id))
        except Exception as exc:
            raise NativeTransportError("job_lookup_failed", str(exc))
