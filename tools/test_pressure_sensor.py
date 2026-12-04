"""Host witness for the production ADS1110 conversion/state-machine code."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.data_plane_test_source import data_plane_source_for_test


NATIVE = ROOT / "firmware" / "native_transport"
SOURCE = NATIVE / "pressure_sensor.c"
TEST = ROOT / "tools" / "native_transport" / "test_pressure_sensor.cpp"
DATA_PLANE = NATIVE / "data_plane.cpp"


def verify_shared_porta_owner():
    source = data_plane_source_for_test(__file__, 'verify_shared_porta_owner')
    pins = (NATIVE / "pump_strength_protocol.h").read_text(encoding="utf-8")
    assert source.count("i2c_new_master_bus(") == 1, \
        "pressure must not create an independent I2C master"
    assert "bus_config.sda_io_num = static_cast<gpio_num_t>(\n            COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO);" in source
    assert "bus_config.scl_io_num = static_cast<gpio_num_t>(\n            COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO);" in source
    assert "#define COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO 2" in pins
    assert "#define COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO 1" in pins
    assert "#define COFFEE_PUMP_STRENGTH_UART_TX_GPIO 1" in pins
    assert "#define COFFEE_PUMP_STRENGTH_UART_RX_GPIO 2" in pins
    owner_start = source.index("struct PumpDimmerIo {")
    owner_end = source.index("bool pump_strength_boot_probe(", owner_start)
    owner = source[owner_start:owner_end]
    assert "i2c_master_bus_add_device(i2c_bus, &pressure_config" in owner
    assert "device_address = COFFEE_PRESSURE_ADC_ADDRESS" in owner
    end_start = owner.index("bool end_i2c()")
    end_end = owner.index("bool begin_mode(", end_start)
    end_i2c = owner[end_start:end_end]
    pressure_release = end_i2c.index("i2c_master_bus_rm_device(pressure_device)")
    bus_release = end_i2c.index("i2c_del_master_bus(i2c_bus)")
    assert pressure_release < bus_release, \
        "pressure client must be released before its shared bus"
    assert "i2c_master_transmit(pressure_device, &configuration" in owner
    task_start = source.index("void pump_strength_task(void *) {")
    task_end = source.index("void telemetry_task(void *context) {", task_start)
    task = source[task_start:task_end]
    assert "pump_strength_pressure_step(io, &pressure)" in task
    assert "pump_strength_wait_for_work(io, &pressure" in task
    assert "if (!io.i2c_ready || !has_target)" in task, \
        "pump work must run before ADC I2C transactions"


def main():
    verify_shared_porta_owner()
    with tempfile.TemporaryDirectory(prefix="coffee-pressure-test-") as directory:
        executable = Path(directory) / "test_pressure_sensor"
        c_compiler = os.environ.get("CC", "cc")
        cxx_compiler = os.environ.get("CXX", "c++")
        object_file = Path(directory) / "pressure_sensor.o"
        subprocess.run([
            c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), "-c", str(SOURCE), "-o", str(object_file),
        ], check=True)
        subprocess.run([
            cxx_compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), str(TEST), str(object_file), "-o", str(executable),
        ], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
