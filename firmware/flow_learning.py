"""Post-shot joint Gaussian fit using stable square-root sufficient statistics."""
import math
import struct

# Keep replacement headroom in the machine's six-page (24 KiB) NVS partition.
MAX_SHOTS = 10
DELAYS = 21
SUMMARY_FORMAT = "<I126f"
SUMMARY_BYTES = 508
HEADER_FORMAT = "<4s3fI20H"
HEADER_BYTES = 60
MAX_ARCHIVE_BYTES = HEADER_BYTES + MAX_SHOTS * (65 + SUMMARY_BYTES)


def basis(settings):
    return tuple(settings["flow_curve_cg_s"] or [0] * 10) + tuple(
        settings["pressure_curve_mbar"] or [0] * 10)


def empty(settings):
    return {"prior": (settings["drive_exponent"],
                       settings["pressure_coefficient_per_bar"],
                       settings["delay_ms"]),
            "basis": basis(settings), "shots": []}


def summary_values(blob):
    if not isinstance(blob, (bytes, bytearray)) or len(blob) != SUMMARY_BYTES:
        raise ValueError("invalid flow learning summary length")
    values = struct.unpack(SUMMARY_FORMAT, blob)
    if not 0 <= values[0] <= 65535 or any(
            not math.isfinite(x) for x in values[1:]):
        raise ValueError("invalid flow learning summary")
    for offset in range(1, len(values), 6):
        r = values[offset:offset + 6]
        if min(r[0], r[3], r[5]) < 0:
            raise ValueError("invalid flow learning factor")
    return values


def encode(archive):
    shots = archive["shots"]
    if len(shots) > MAX_SHOTS:
        raise ValueError("flow learning archive exceeds bound")
    header = struct.pack(HEADER_FORMAT, *((b"FLW1",) + archive["prior"] +
                         (len(shots),) + archive["basis"]))
    records = []
    seen = set()
    for shot_id, blob in shots:
        raw_id = shot_id.encode("ascii")
        if not 1 <= len(raw_id) <= 64 or b"\0" in raw_id or shot_id in seen:
            raise ValueError("invalid flow learning shot identity")
        seen.add(shot_id)
        if summary_values(blob)[0] == 0:
            raise ValueError("empty flow learning shot")
        records.append(struct.pack("<65s", raw_id) + blob)
    return header + b"".join(records)


def decode(blob, settings):
    if not isinstance(blob, (bytes, bytearray)) or \
            not HEADER_BYTES <= len(blob) <= MAX_ARCHIVE_BYTES:
        raise ValueError("invalid flow learning archive length")
    header = struct.unpack(HEADER_FORMAT, blob[:HEADER_BYTES])
    magic, n, k, delay, count = header[:5]
    if magic != b"FLW1" or not 0.1 <= n <= 10 or not 0 <= k <= 2 or \
            not 0 <= delay <= 5000 or count > MAX_SHOTS or \
            tuple(header[5:]) != basis(settings) or \
            len(blob) != HEADER_BYTES + count * (65 + SUMMARY_BYTES):
        raise ValueError("invalid flow learning archive header or basis")
    archive = {"prior": (n, k, delay), "basis": tuple(header[5:]), "shots": []}
    for offset in range(HEADER_BYTES, len(blob), 65 + SUMMARY_BYTES):
        raw_id = blob[offset:offset + 65]
        if b"\0" not in raw_id:
            raise ValueError("unterminated flow learning shot identity")
        shot_id = raw_id.split(b"\0", 1)[0].decode("ascii")
        archive["shots"].append((shot_id, bytes(
            blob[offset + 65:offset + 65 + SUMMARY_BYTES])))
    encode(archive)  # Validate identities, finite moments and duplicate admission.
    return archive


def _add_row(factor, row):
    """Givens QR update; arithmetic remains stable with MicroPython floats."""
    for column, at in enumerate((0, 3, 5)):
        norm = math.sqrt(factor[at] ** 2 + row[column] ** 2)
        if norm == 0:
            continue
        cosine, sine = factor[at] / norm, row[column] / norm
        factor[at] = norm
        for next_column in range(column + 1, 3):
            entry = at + next_column - column
            previous = factor[entry]
            factor[entry] = cosine * previous + sine * row[next_column]
            row[next_column] = -sine * previous + cosine * row[next_column]


def fit(archive, settings):
    """Recompute from one fixed prior. Never reuse the previous posterior."""
    shots = archive["shots"][-int(settings["learning_window_shots"]):]
    if not shots:
        return None
    summaries = [summary_values(blob) for _, blob in shots]
    count = sum(values[0] for values in summaries)
    n0, k0, delay0 = archive["prior"]
    noise = settings["log_flow_observation_noise_sd"]
    results = []
    for index in range(DELAYS):
        factor = [0.5, 0.0, n0 * 0.5, 2.0, k0 * 2.0, 0.0]
        for values in summaries:
            r = values[1 + index * 6:7 + index * 6]
            _add_row(factor, [r[0] / noise, r[1] / noise, r[2] / noise])
            _add_row(factor, [0.0, r[3] / noise, r[4] / noise])
            _add_row(factor, [0.0, 0.0, r[5] / noise])
        a, b, response_n, c, response_k, residual = factor
        k = response_k / c
        n = (response_n - b * k) / a
        kk = 1 / c ** 2
        nk = -(b / a) * kk
        nn = 1 / a ** 2 + (b / a) ** 2 * kk
        # Gaussian marginal likelihood from the same QR, without subtracting
        # nearly equal information matrices or residual sums of squares.
        evidence = -(count * math.log(noise) + math.log(a) + math.log(c) +
                     0.5 * residual ** 2)
        results.append((evidence, n, k, nn, nk, kk))
    best = max(range(DELAYS), key=lambda i: (
        results[i][0], -abs(i * 250 - delay0)))
    evidence, n, k, nn, nk, kk = results[best]
    return {"valid": True, "independent_observations": count,
            "delay_observations": count, "completed_shots": len(shots),
            "delay_ms": best * 250,
            "mean_drive_exponent": min(10.0, max(0.1, n)),
            "mean_pressure_coefficient_per_bar": min(2.0, max(0.0, k)),
            "covariance_nn": nn, "covariance_nk": nk, "covariance_kk": kk,
            "delay_log_evidence": [max(-32.0, min(0.0, r[0] - evidence))
                                   for r in results]}


def append(archive, settings, shot_id, summary):
    if archive["basis"] != basis(settings):
        raise ValueError("flow learning basis changed")
    if summary_values(summary)[0] == 0 or any(
            old_id == shot_id for old_id, _ in archive["shots"]):
        return archive, None
    updated = {"prior": archive["prior"], "basis": archive["basis"],
               "shots": (archive["shots"] + [(shot_id, bytes(summary))])[-MAX_SHOTS:]}
    return updated, fit(updated, settings)
