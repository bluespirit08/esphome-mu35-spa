import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CODEOWNERS = []

CONF_PANEL_RX_PIN = "panel_rx_pin"
CONF_BOARD_TX_PIN = "board_tx_pin"
CONF_BAUD_RATE = "baud_rate"
CONF_OZONE_MAX = "ozone_max_minutes"
CONF_JET_MAX = "jet_max_minutes"
CONF_PUMP_OVERRUN = "pump_overrun_minutes"

mu35_spa_ns = cg.esphome_ns.namespace("mu35_spa")
Mu35Spa = mu35_spa_ns.class_("Mu35Spa", cg.Component)

# Interrupt mirror on UART1: every byte from the panel (red wire) goes straight
# to the MU-35, with the desired state applied. The YAML may contain only ONE
# `uart:` bus (it gets UART0, e.g. for listening on the green wire).
CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(Mu35Spa),
        cv.Required(CONF_PANEL_RX_PIN): cv.int_range(min=0, max=48),
        cv.Required(CONF_BOARD_TX_PIN): cv.int_range(min=0, max=48),
        cv.Optional(CONF_BAUD_RATE, default=10417): cv.int_range(min=1200, max=115200),
        cv.Optional(CONF_OZONE_MAX, default=30): cv.int_range(min=1, max=240),
        cv.Optional(CONF_JET_MAX, default=59): cv.int_range(min=1, max=240),
        cv.Optional(CONF_PUMP_OVERRUN, default=2): cv.int_range(min=0, max=60),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config[CONF_PANEL_RX_PIN], config[CONF_BOARD_TX_PIN]))
    cg.add(var.set_baud(config[CONF_BAUD_RATE]))
    cg.add(var.set_ozone_max_min(config[CONF_OZONE_MAX]))
    cg.add(var.set_jet_max_min(config[CONF_JET_MAX]))
    cg.add(var.set_pump_overrun_min(config[CONF_PUMP_OVERRUN]))
