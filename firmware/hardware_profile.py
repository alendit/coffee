"""Validate the versioned, software-only CoreS3 pin layout."""
import hashlib
import json
try:
    import ubinascii
except ImportError:
    import binascii as ubinascii


SCHEMA_VERSION = 1
# GPIO5 is reserved for the future built-in ADC1_CH4 pressure input.
SAFE_GPIO = frozenset((1, 2, 6, 7, 8, 9, 10, 17, 18))
UART_IDS = frozenset((0, 1))
INTERFACES = ("lcc", "gicar", "external_i2c")
UART_BASIS = "Bianca 9600 8N1 inverted RX/TX; unverified for Victoria"


class ProfileError(ValueError):
    pass


def _integer(value, label):
    if isinstance(value, bool) or not isinstance(value, int):
        raise ProfileError("%s must be an integer" % label)
    return value


def _require_enabled(value, label):
    if not isinstance(value, bool):
        raise ProfileError("%s.enabled must be a boolean" % label)
    if value is not True:
        raise ProfileError("%s must be enabled for the inline proxy" % label)


def validate_profile(profile):
    if not isinstance(profile, dict):
        raise ProfileError("profile must be a JSON object")
    if set(profile) != {"schema_version", "mode", "machine_io_enabled",
                        "uart_basis", "interfaces"}:
        raise ProfileError("profile fields do not match schema_version 1")
    schema_version = _integer(profile.get("schema_version"), "schema_version")
    if schema_version != SCHEMA_VERSION:
        raise ProfileError("unsupported schema_version")
    if profile.get("mode") != "bench":
        raise ProfileError("mode must be bench for the inline proxy")
    if profile.get("uart_basis") != UART_BASIS:
        raise ProfileError("uart_basis must retain the Bianca baseline and Victoria caveat")
    machine_io_enabled = profile.get("machine_io_enabled")
    if not isinstance(machine_io_enabled, bool):
        raise ProfileError("machine_io_enabled must be a boolean")
    if machine_io_enabled is not True:
        raise ProfileError("machine_io_enabled must be true for the inline proxy")
    interfaces = profile.get("interfaces")
    if not isinstance(interfaces, dict) or set(interfaces) != set(INTERFACES):
        raise ProfileError("interfaces must define lcc, gicar, and external_i2c")

    used_pins = {}
    used_uarts = set()

    def pin(value, label):
        gpio = _integer(value, label)
        if gpio not in SAFE_GPIO:
            raise ProfileError("%s GPIO %d is unavailable or reserved" % (label, gpio))
        if gpio in used_pins:
            raise ProfileError("GPIO %d conflicts between %s and %s" %
                               (gpio, used_pins[gpio], label))
        used_pins[gpio] = label

    for name, uart_id in (("lcc", 0), ("gicar", 1)):
        spec = interfaces[name]
        if not isinstance(spec, dict) or spec.get("kind") != "uart":
            raise ProfileError("%s must be a UART profile" % name)
        if set(spec) != {"kind", "enabled", "id", "rx", "tx", "baudrate",
                         "bits", "parity", "stop", "invert_rx", "invert_tx"}:
            raise ProfileError("%s fields do not match the UART profile schema" % name)
        _require_enabled(spec.get("enabled"), name)
        ident = _integer(spec.get("id"), name + ".id")
        if ident not in UART_IDS:
            raise ProfileError("%s UART id is unavailable" % name)
        if ident in used_uarts:
            raise ProfileError("UART id %d is assigned more than once" % ident)
        used_uarts.add(ident)
        if ident != uart_id:
            raise ProfileError("%s UART identity must remain %d in P1" %
                               (name, uart_id))
        baudrate = _integer(spec.get("baudrate"), name + ".baudrate")
        bits = _integer(spec.get("bits"), name + ".bits")
        stop = _integer(spec.get("stop"), name + ".stop")
        if baudrate < 1200 or baudrate > 115200:
            raise ProfileError("%s baudrate must be 1200..115200" % name)
        if bits < 5 or bits > 8:
            raise ProfileError("%s bits must be 5..8" % name)
        if spec.get("parity") not in (None, "even", "odd"):
            raise ProfileError("%s parity must be null, 'even', or 'odd'" % name)
        if stop not in (1, 2):
            raise ProfileError("%s stop must be 1 or 2" % name)
        if not isinstance(spec.get("invert_rx"), bool) or \
                not isinstance(spec.get("invert_tx"), bool):
            raise ProfileError("%s inversion settings must be booleans" % name)
        pin(spec.get("rx"), name + ".rx")
        pin(spec.get("tx"), name + ".tx")
        if spec["rx"] == spec["tx"]:
            raise ProfileError("%s RX and TX must use different GPIOs" % name)

    spec = interfaces["external_i2c"]
    if not isinstance(spec, dict) or spec.get("kind") != "i2c":
        raise ProfileError("external_i2c must be an I2C profile")
    if set(spec) != {"kind", "enabled", "sda", "scl", "frequency"}:
        raise ProfileError("external_i2c fields do not match the I2C profile schema")
    if spec.get("enabled") is not False:
        raise ProfileError("external_i2c must remain disabled in P3")
    frequency = _integer(spec.get("frequency"), "external_i2c.frequency")
    if frequency < 10000 or frequency > 400000:
        raise ProfileError("external_i2c frequency must be 10000..400000 Hz")
    pin(spec.get("sda"), "external_i2c.sda")
    pin(spec.get("scl"), "external_i2c.scl")
    if spec["sda"] == spec["scl"]:
        raise ProfileError("external_i2c SDA and SCL must use different GPIOs")
    return profile


def decode_profile(raw):
    try:
        profile = json.loads(raw.decode())
    except Exception as exc:
        raise ProfileError("profile is not valid UTF-8 JSON: %s" % exc)
    return validate_profile(profile)


def profile_revision(raw):
    return ubinascii.hexlify(hashlib.sha256(raw).digest()).decode()


def load_profile(path):
    with open(path, "rb") as source:
        raw = source.read()
    profile = decode_profile(raw)
    return profile, profile_revision(raw)
