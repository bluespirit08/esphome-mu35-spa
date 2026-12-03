# ESPHome controller for MU-35 spa boards (KS-01 panel)

Control a hot tub / spa with an **MU-35** main board and a **KS-01** panel completely from **Home Assistant**.
You need one ESP32 in the panel cable.

Search terms: MU-35, NO.141208001, J3928A, KS-01, B-20135, J3927A, YS-20135D, Chinese spa controller,
hot tub, whirlpool, Jacuzzi, ESPHome, Home Assistant.

![status](https://img.shields.io/badge/status-working%20in%20daily%20use-brightgreen)

| MU-35 main board | KS-01 panel |
|---|---|
| <img src="docs/images/mu35-board.jpg" width="320"> | <img src="docs/images/ks01-panel-front.jpg" width="240"> |

## What it does

- **Control:** power, jets, bubble, ozone, light (off / colour cycle / fixed colour), setpoint 5–40 °C
  and the circulation pump.
- **Read back:** **water temperature** in °C and the state of the board: heating, ready,
  no flow, no water, sensor error.
- **Safety on the ESP itself**, so it also works without Home Assistant:
  - **Circulation pump forced on while the board heats**, with a 2 min run-on. The MU-35 does *not*
    do this on its own, and without flow there is no heating and no frost protection.
  - Ozone only while the pump runs, never together with a jet, 30 min maximum.
  - Jet maximum 59 min.
- **Standalone mode:** if the panel is unplugged or broken, the ESP generates the panel telegrams
  itself. The spa keeps running and stays controllable from HA.
- **The panel keeps working.** The last change wins, whether it was made on the panel or in HA.
- Optional **Home Assistant package** with operating modes (Standby / Running / Running-Eco / Afterrun),
  filter and ozone times, frost-protection notifications and a dashboard card.

## How it works

The ESP sits **in the red wire** (panel → board). The wire is cut. Every byte from the panel is forwarded
by an interrupt in ~1 ms, and a few bits are rewritten on the way. The **green wire** (board → panel)
is only tapped and read. Details: [docs/protocol.md](docs/protocol.md).

```
KS-01 panel ──red──► ESP32 ──red──► MU-35
            ◄──────green (tapped)──────
```

<img src="docs/images/installation.jpg" width="400">

*The ESP32-C3 and the level shifter on the MU-35 panel connector.*

## Quick start

1. Build the hardware: ESP32-C3 + BSS138 level shifter, see [docs/hardware.md](docs/hardware.md).
2. Copy [example/spa-controller.yaml](example/spa-controller.yaml) into your ESPHome config and set the secrets.
   The component is pulled directly from this repo:
   ```yaml
   external_components:
     - source: github://bluespirit08/esphome-mu35-spa
       components: [mu35_spa]
   ```
3. Flash it, then check the log. The temperature should match the panel display.
4. Optional: [home-assistant/spa_package.yaml](home-assistant/spa_package.yaml) (modes, frost protection)
   and [home-assistant/spa_card.yaml](home-assistant/spa_card.yaml) (dashboard card).

## Component options

```yaml
mu35_spa:
  id: spa
  panel_rx_pin: 20          # red wire from the panel
  board_tx_pin: 21          # red wire to the MU-35
  baud_rate: 10417          # default
  jet_max_minutes: 59       # default
  ozone_max_minutes: 30     # default
  pump_overrun_minutes: 2   # default
```

The component uses **UART1** directly. The YAML may contain only **one** `uart:` bus, the one for the green wire.

## Does it fit my spa?

Probably yes if:
- the main board says **MU-35** and the panel **KS-01**, and
- the panel cable has 4 wires: yellow GND, black +5 V, red, green.

Then check the bus with a logic analyser or an ESP set to 10 417 baud 8N1. The red wire should show
`… 55 55 AA AA` every 185 ms. The green wire, read inverted, should show `55 55 AB 15 7B …`.

Other boards from the same family may differ. Issues with logs from other models are welcome.

## Documentation

- [Protocol](docs/protocol.md): bytes, bits, states, temperature encoding
- [Hardware](docs/hardware.md): wiring, level shifter, calibrating with fixed resistors
- [Lessons learned](docs/lessons-learned.md): what cost the most time

## Disclaimer

This is a hobby project, provided **as is** and without any warranty. A spa combines water and mains
voltage. Working on it is at your own risk. A wrong configuration can stop heating and frost protection,
so check your installation. Not affiliated with any manufacturer.

## License

[MIT](LICENSE)
