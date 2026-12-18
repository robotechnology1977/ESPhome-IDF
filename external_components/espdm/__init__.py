import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import uart, sensor, text_sensor
from esphome.components.esp32 import add_extra_build_file, add_idf_sdkconfig_option
from esphome.const import CONF_ID
from esphome.core import CORE
from pathlib import Path

DEPENDENCIES = ["uart"]

espdm_ns = cg.esphome_ns.namespace("espdm")
DlmsMeter = espdm_ns.class_("DlmsMeter", cg.Component, uart.UARTDevice)

CONF_KEY = "key"
CONF_ACTIVE_POWER_PLUS = "active_power_plus"
CONF_ACTIVE_POWER_MINUS = "active_power_minus"
CONF_ACTIVE_ENERGY_PLUS = "active_energy_plus"
CONF_ACTIVE_ENERGY_MINUS = "active_energy_minus"
CONF_TIMESTAMP = "timestamp"


def validate_key(value):
    """Validate a 16-byte AES key supplied as a 32-char hex string."""
    if not isinstance(value, str):
        raise cv.Invalid("Key must be a 32-character hex string (16 bytes)")
    clean = value.replace(" ", "").replace(":", "").replace("-", "")
    if len(clean) != 32:
        raise cv.Invalid(
            f"Key must be exactly 32 hex characters (16 bytes), got {len(clean)}"
        )
    try:
        return bytes.fromhex(clean)
    except ValueError:
        raise cv.Invalid("Key contains invalid hex characters")


CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DlmsMeter),
            cv.Required(CONF_KEY): validate_key,
            cv.Optional(CONF_ACTIVE_POWER_PLUS): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_ACTIVE_POWER_MINUS): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_ACTIVE_ENERGY_PLUS): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_ACTIVE_ENERGY_MINUS): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_TIMESTAMP): cv.use_id(text_sensor.TextSensor),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(uart.UART_DEVICE_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await uart.register_uart_device(var, config)

    # ESP-IDF's minimal sdkconfig can compile mbedtls without GCM support,
    # which breaks linking against mbedtls_gcm_* used for DLMS decryption.
    if CORE.using_esp_idf:
        add_idf_sdkconfig_option("CONFIG_MBEDTLS_GCM_C", True)
        add_idf_sdkconfig_option("CONFIG_MBEDTLS_CIPHER_MODE_CTR", True)
        add_extra_build_file(
            "src/CMakeLists.txt", Path(__file__).parent / "CMakeLists.txt"
        )

    # Pass the 16-byte AES key as a std::array<uint8_t, 16> initializer
    key_bytes = list(config[CONF_KEY])
    cg.add(var.set_key(key_bytes))

    if CONF_ACTIVE_POWER_PLUS in config and CONF_ACTIVE_POWER_MINUS in config:
        plus = await cg.get_variable(config[CONF_ACTIVE_POWER_PLUS])
        minus = await cg.get_variable(config[CONF_ACTIVE_POWER_MINUS])
        cg.add(var.set_active_power_sensors(plus, minus))

    if CONF_ACTIVE_ENERGY_PLUS in config and CONF_ACTIVE_ENERGY_MINUS in config:
        plus = await cg.get_variable(config[CONF_ACTIVE_ENERGY_PLUS])
        minus = await cg.get_variable(config[CONF_ACTIVE_ENERGY_MINUS])
        cg.add(var.set_active_energy_sensors(plus, minus))

    if CONF_TIMESTAMP in config:
        ts = await cg.get_variable(config[CONF_TIMESTAMP])
        cg.add(var.set_timestamp_sensor(ts))
