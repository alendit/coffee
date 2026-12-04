"""Read the full native data-plane translation unit for host witnesses."""

from tools.native_source import read_native_source


def data_plane_source_for_test(module_path, test_name):
    """Return the expanded data-plane source for an existing witness."""
    return read_native_source("data_plane.cpp")
