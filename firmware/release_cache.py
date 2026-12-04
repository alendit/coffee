"""Retain only confirmed current and predecessor application releases."""
import os


RELEASE_ROOT = "/flash/releases"
MAIN_CONFIRMED_PHASE = 6
ROLLBACK_CONFIRMED_PHASE = 10

_ID_BYTES = 64
_DIRECTORY_MODE = 0x4000
_MARKER_PREFIX = ".retention-"
_MARKER_MAGIC = "COFFEE_RELEASE_RETENTION_V1"
_MAX_MARKER_BYTES = 192
_MAX_MARKER_GENERATION = 9999999999


def _valid_release_id(value):
    if not isinstance(value, str) or len(value) != _ID_BYTES:
        return False
    for char in value:
        if char not in "0123456789abcdef":
            return False
    return True


def _release_path(root, release_id):
    return root + "/" + release_id


def _is_directory(path):
    try:
        return (os.stat(path)[0] & _DIRECTORY_MODE) != 0
    except OSError:
        return False


def _release_directories(root, entries):
    releases = []
    for name in entries:
        if _valid_release_id(name) and _is_directory(_release_path(root, name)):
            releases.append(name)
    return releases


def _marker_generation(name):
    if not isinstance(name, str) or not name.startswith(_MARKER_PREFIX):
        return None
    suffix = name[len(_MARKER_PREFIX):]
    if len(suffix) != 10:
        return None
    for char in suffix:
        if char not in "0123456789":
            return None
    generation = int(suffix)
    return generation if generation > 0 else None


def _read_marker(root, name):
    generation = _marker_generation(name)
    if generation is None:
        return None
    try:
        with open(root + "/" + name, "r") as source:
            content = source.read(_MAX_MARKER_BYTES + 1)
    except OSError:
        return None
    if len(content) > _MAX_MARKER_BYTES:
        return None
    fields = content.split("\n")
    if len(fields) != 5 or fields[4] != "" or \
            fields[0] != _MARKER_MAGIC or \
            fields[1] != "%010d" % generation or \
            not _valid_release_id(fields[2]) or \
            not _valid_release_id(fields[3]):
        return None
    return (generation, fields[2], fields[3])


def _latest_marker(root, entries):
    latest = None
    for name in entries:
        marker = _read_marker(root, name)
        if marker is not None and (latest is None or marker[0] > latest[0]):
            latest = marker
    return latest


def _write_marker(root, entries, current_release_id, previous_release_id):
    latest = _latest_marker(root, entries)
    generation = latest[0] + 1 if latest is not None else 1
    existing = set(entries)
    while generation <= _MAX_MARKER_GENERATION:
        name = _MARKER_PREFIX + ("%010d" % generation)
        if name not in existing:
            break
        generation += 1
    else:
        return None, "marker_generation_exhausted"

    content = "%s\n%010d\n%s\n%s\n" % (
        _MARKER_MAGIC, generation, current_release_id, previous_release_id)
    try:
        with open(root + "/" + name, "w") as destination:
            destination.write(content)
            destination.flush()
    except OSError:
        return None, "marker_write_failed"

    verified = _read_marker(root, name)
    if verified != (generation, current_release_id, previous_release_id):
        return None, "marker_verification_failed"

    # Commit the new marker before removing any prior marker files. If an old
    # marker cannot be removed, readers still choose the highest valid version.
    for old_name in entries:
        if old_name != name and _marker_generation(old_name) is not None:
            try:
                os.remove(root + "/" + old_name)
            except OSError:
                pass
    return verified, None


def _remove_tree(path):
    for name in os.listdir(path):
        if name in ("", ".", "..") or "/" in name or "\\" in name:
            raise OSError("invalid release entry")
        child = path + "/" + name
        if _is_directory(child):
            _remove_tree(child)
        else:
            os.remove(child)
    os.rmdir(path)


def _result(state, reason, current=None, previous=None, deleted=None,
            failed=None):
    return {
        "state": state,
        "reason": reason,
        "current_release_id": current,
        "previous_release_id": previous,
        "deleted": [] if deleted is None else deleted,
        "failed": [] if failed is None else failed,
    }


def retain_confirmed_releases(current_release_id, candidate_release_id,
                              previous_release_id, journal_phase):
    """Keep an exact confirmed pair; safely skip when rollback history is lost."""
    if not _valid_release_id(current_release_id):
        return _result("skipped", "invalid_current_release")

    if journal_phase == MAIN_CONFIRMED_PHASE:
        if candidate_release_id != current_release_id:
            return _result("skipped", "confirmed_candidate_mismatch")
        if not _valid_release_id(previous_release_id):
            return _result("skipped", "previous_release_unavailable")
        keep_current = current_release_id
        keep_previous = previous_release_id
    elif journal_phase == ROLLBACK_CONFIRMED_PHASE:
        if previous_release_id != current_release_id:
            return _result("skipped", "restored_release_mismatch")
        keep_current = current_release_id
        keep_previous = None
    else:
        return _result("skipped", "boot_confirmation_not_committed")

    try:
        entries = os.listdir(RELEASE_ROOT)
    except OSError:
        return _result("failed", "release_directory_unavailable")

    marker = _latest_marker(RELEASE_ROOT, entries)
    if journal_phase == ROLLBACK_CONFIRMED_PHASE:
        if marker is None or marker[1] != current_release_id:
            return _result("skipped", "rollback_history_unavailable")
        keep_previous = marker[2]

    releases = _release_directories(RELEASE_ROOT, entries)
    if keep_current not in releases or keep_previous not in releases:
        return _result("skipped", "retained_release_directory_unavailable",
                       keep_current, keep_previous)

    if journal_phase == MAIN_CONFIRMED_PHASE and \
            (marker is None or marker[1] != keep_current or
             marker[2] != keep_previous):
        marker, error = _write_marker(
            RELEASE_ROOT, entries, keep_current, keep_previous)
        if marker is None:
            return _result("failed", error, keep_current, keep_previous)

    retained = (keep_current, keep_previous)
    deleted = []
    failed = []
    for release_id in releases:
        if release_id in retained:
            continue
        try:
            _remove_tree(_release_path(RELEASE_ROOT, release_id))
            deleted.append(release_id)
        except OSError:
            failed.append(release_id)

    if failed:
        return _result("partial", "release_delete_failed", keep_current,
                       keep_previous, deleted, failed)
    return _result("cleaned", None, keep_current, keep_previous, deleted)


def _poc_slot_release_id(slot):
    if not isinstance(slot, dict):
        return False, None
    size = slot.get("size")
    sha256 = slot.get("sha256")
    release_id = slot.get("release_id")
    if isinstance(size, bool) or not isinstance(size, int):
        return False, None
    if size == 0 and sha256 is None and release_id is None:
        return True, None
    if size <= 0 or \
            not _valid_release_id(sha256) or not _valid_release_id(release_id):
        return False, None
    return True, release_id


def retain_poc_confirmed_releases(current_release_id, poc_status):
    """Prune caches only for the POC's confirmed GOOD slot identities."""
    if not isinstance(poc_status, dict) or \
            poc_status.get("lookup") != "present":
        return _result("skipped", "poc_status_unavailable")
    if poc_status.get("state") != "GOOD":
        return _result("skipped", "poc_state_not_good")
    if not _valid_release_id(current_release_id):
        return _result("skipped", "invalid_current_release")

    good_slot = poc_status.get("good_slot")
    slots = poc_status.get("slots")
    if isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
            good_slot not in (0, 1) or \
            not isinstance(slots, (list, tuple)) or len(slots) != 2:
        return _result("skipped", "invalid_slot_metadata")

    good_valid, good_release_id = _poc_slot_release_id(slots[good_slot])
    if not good_valid or good_release_id != current_release_id:
        return _result("skipped", "good_release_mismatch")

    other_valid, other_release_id = _poc_slot_release_id(slots[good_slot ^ 1])
    if not other_valid:
        return _result("skipped", "invalid_other_slot")
    if other_release_id is None:
        other_release_id = current_release_id

    return retain_confirmed_releases(
        current_release_id, current_release_id, other_release_id,
        MAIN_CONFIRMED_PHASE)
