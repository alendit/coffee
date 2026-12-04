"""Read assets and inspection source directly from the selected app image."""

try:
    import coffee_release as _release
except ImportError:
    _release = None

if _release is not None:
    import deflate as _deflate


def available():
    return _release is not None


def open_asset(path):
    if _release is None:
        raise OSError("embedded release is unavailable")
    return _release.open(path)


def source_bytes(filename, maximum):
    # Inspection is on demand. Deflate reads the native flash stream directly,
    # and the caller's source limit bounds the uncompressed allocation.
    with open_asset("controller/" + filename + ".z") as compressed:
        with _deflate.DeflateIO(compressed, _deflate.ZLIB) as source:
            return source.read(maximum + 1)
