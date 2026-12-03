# Hardware

> ⚠️ The MU-35 board carries **mains voltage** (pumps, heater ~2 kW). Disconnect the spa from mains
> before opening it. Work on the low-voltage panel cable only. You do this at your own risk.

## The boards

| KS-01 panel | KS-01 panel PCB (B-20135, J3927A) |
|---|---|
| ![KS-01 panel](images/ks01-panel-front.jpg) | ![KS-01 PCB](images/ks01-panel-pcb.jpg) |

| MU-35 main board (NO.141208001, J3928A) | MU-35 sensor inputs and panel cable |
|---|---|
| ![MU-35](images/mu35-board.jpg) | ![MU-35 connectors](images/mu35-connectors.jpg) |

The panel cable (yellow, black, red, green) plugs into the MU-35. On the right of the
second photo you can see the sensor connector **TEMP / WF / WL** and **LAMP/LED**.

## Parts

| Part | Note |
|---|---|
| ESP32-C3 Super Mini | any ESP32 with a free UART1 works; pins below are for the C3 |
| 4-channel level shifter, **BSS138** type | the bus is 5 V, the ESP32 is **not** 5 V tolerant |
| a few wires / connector | to cut the red wire without damaging the original cable |

## Wiring

<img src="images/installation.jpg" width="480">

*Reference installation (bench setup): the panel cable enters the MU-35 connector. The red wire is cut,
and both ends go to the level shifter (small board in the middle) and the ESP32-C3 Super Mini
(bottom right). The green wire is tapped. The ribbon cable on the left goes to the pumps.*

```
             KS-01 panel                                   MU-35 board
   yellow GND ───────────────────────────────┬──────────────── GND
   black  +5V ───────────────────────────────┼──┬───────────── +5V
   red   (panel TX) ──► LS HV1 ─ LV1 ──► GPIO20 (RX)            │
                                                                │
                        GPIO21 (TX) ──► LV2 ─ HV2 ──────────► red (MU-35 RX)
   green (MU-35 TX) ─────────────────────────┬───────────────── green
                        GPIO4  (RX) ◄── LV3 ─ HV3
                                       LS: HV = +5V, LV = 3V3, GND common
```

- **Red is cut.** The panel side goes to the ESP RX pin, and the ESP TX pin goes to the MU-35 side.
  Never bridge the red wire while the ESP is connected, because GPIO21 drives it.
- **Green is not cut**, only tapped. The panel keeps receiving the MU-35 directly.
- The ESP is powered from the bus: black +5 V goes to the ESP 5V pin and to the level shifter HV,
  yellow GND is common to everything. USB is not needed, updates go over the air (OTA).
- GPIO21 is the boot UART TX of the ESP32-C3. During a reboot a few bytes of ROM output reach the MU-35.
  This was harmless in practice: after a reboot the MU-35 is back to normal within ~20 s.

## Sensor inputs of the MU-35

| Input | Meaning | Note |
|---|---|---|
| TEMP | NTC 50 kΩ / B3950 | open → error "0", G9 `59` |
| WL | water level switch | open → G9 `D9` |
| WF | flow / pressure switch at the heater | opens without a running pump → the MU-35 does not heat |

On a bench (board removed) WL and WF have to be bridged, otherwise the MU-35 does not run.
A lamp or a meter on the relay outputs is very useful when you test.

## Calibrating with fixed resistors

To check the temperature decoding you do not need a thermometer. Replace the NTC by fixed resistors
(table in [protocol.md](protocol.md#33-temperature-g7)) and compare the panel display with the decoded value.
