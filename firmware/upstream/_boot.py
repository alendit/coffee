"""Mount existing configuration without ever formatting it."""
import esp32
import gc
import micropython
import os
import sys
import vfs

micropython.alloc_emergency_exception_buf(256)
sys.path.insert(0, ".frozen")
vfs.mount(esp32.Partition.find(esp32.Partition.TYPE_DATA, label="vfs")[0], "/flash")
os.chdir("/flash")
sys.path.append("/flash/libs")
gc.collect()
gc.threshold(56 * 1024)
