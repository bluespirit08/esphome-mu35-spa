# MU-35 / KS-01 bus protocol

Reverse engineered in December 2026 on a spa with label **YS-20135D**, main board **MU-35**
(NO.141208001, J3928A) and panel **KS-01 / B-20135** (J3927A). All values were measured;
open questions are marked as such.

## 1 · Physical layer

The panel cable has four wires:

| Wire | Function | Direction |
|---|---|---|
| Yellow | GND | – |
| Black | +5 V | – |
| **Red** | panel → MU-35 | panel transmits |
| **Green** | MU-35 → panel | MU-35 transmits |

- 5 V TTL, push-pull.
- **Both wires: 10 417 baud, 8N1.** The bit time is 96.00 µs, probably 16 MHz / 1536.
    - No parity bit.
    - Not 9600 baud! At 9600 baud the bytes look stable and consistent, but they are wrong.
- Red and green are **asynchronous**: no handshake and no polling. Each side sends at its own pace.
- The green line has to be read **inverted** (`inverted: true` in ESPHome).

## 2 · Red: panel → MU-35

### 2.1 Telegram

11 bytes without gaps (~9.6 ms). One telegram **every 185.0 ms**. On a key press the panel
inserts an extra telegram immediately (50–70 ms after the previous one).

```
R0  R1  R2  R3  R4  R5  R6  R7  R8  R9  R10
E1  18  0A  26  13  0B  1B  55  55  AA  AA     <- on, circulation pump on, setpoint 19 °C
```

There is **no checksum**.

| Byte | Meaning |
|---|---|
| **R0** | power, circulation pump, jets, bubble (2.2) |
| **R1** | light, ozone, audio source (2.3) |
| R2 | `0A` normal · `00` command frame / input active (back to `0A` ~5 s after the last key) · `02`/`01` radio channel +/− · `28` only in the init |
| R3 | constant `26` |
| **R4** | **setpoint in °C** (hex): `05` = 5 °C … `28` = 40 °C. The panel allows 7–40 °C |
| R5 | last pressed key (LED code). **Not needed by the MU-35.** |
| R6 | `(R1 & 0xF8) | 0x03` |
| R7–R10 | trailer `55 55 AA AA` |

### 2.2 R0

| Value / bit | Meaning |
|---|---|
| `E1` | on, circulation pump on |
| `C1` | on, circulation pump off |
| `80` | off (standby) |
| `00` / `61` | **command frame** together with R2 = `00`: `00` when switching off, `61` when switching on and for every setpoint step. Then the normal value follows |
| 0x02 | Jet 1 |
| 0x04 | Jet 2 |
| 0x08 | Jet 3 |
| 0x10 | Bubble (air blower) |
| 0x20 | **circulation pump** (confirmed at the relay output) |

The bits are **states**: a bit stays set as long as the pump should run. They combine freely (`EF` = all jets).

> ⚠️ **The MU-35 does not start the circulation pump when it heats.** It only switches the heater
> relay. In a real installation the flow/pressure switch then stays open and the spa does not heat,
> which also breaks frost protection. The controller therefore forces bit 0x20 while the MU-35 reports
> heat demand.

### 2.3 R1

| Bit / nibble | Meaning |
|---|---|
| upper nibble | audio source: `1` off · `5` radio · `3` TV/AUX · `9` Bluetooth |
| 0x08 | display blink rhythm (~2 s) |
| 0x04 | light colour cycle |
| **0x02** | **ozone** |
| **0x01** | **light on** |

Light cycle per key press: off → `0x05` (colour cycle) → `0x01` (fixed colour) → off.

### 2.4 Panel cold start

1. A glitch byte (`FF`, `FE` or `00`), ~70 ms before the init.
2. **Init: 22 bytes in one burst**:
   `01 18 00 26 28 00 1B 55 55 AA AA` + `81 18 00 26 28 00 1B 55 55 AA AA`
3. **927.7 ms later** the first normal telegram. The panel then sends its stored values, often with ozone on.

The MU-35 waits for this init before it accepts the panel.

### 2.5 Panel operation

| Action | Red |
|---|---|
| Jet / bubble | set or clear the bit in R0 |
| Light / ozone | R1 bits |
| Setpoint | °C key → R2 = `00`; for each +/− one `61` frame with the new R4, then `E1` |
| Power off | `E1` → **`00`** (R2 `00`) → `80` |
| Power on | `80` → **`61`** (R2 `00`) → `E1` |
| Timer mode | **long** press on T/ON or T/OFF toggles the panel's timer mode. T/OFF: bit 0x20 always set. T/ON: the panel switches 0x20 by its own clock and also turns ozone on during the filter run |
| T1 / T2 times | stay inside the panel and are **not** transmitted |

## 3 · Green: MU-35 → panel

### 3.1 Telegram

15 bytes, cyclic:

```
G0  G1  G2  G3  G4  G5  G6  G7  G8  G9  G10 … G14
55  55  AB  15  7B  3D  7D  6E  FF  99  FF  …  FF     <- 35 °C, ready
```

| Byte | Meaning |
|---|---|
| G2–G4 | constant `AB 15 7B` |
| G5, G6 | radio info (`64 7E`, `3D 7D` after radio use) |
| **G7** | **water temperature**, encoded (3.3) |
| **G8** | `FF` = **status telegram**. About every 18 s an **extra telegram** with G8 ≠ `FF` arrives (e.g. `F1`, `F2`, `1F`, `23`, `88`). In it, G7 and G9 have a different meaning, so **ignore it** |
| **G9** | **state of the MU-35** (3.2) |
| G10–G14 | filler `FF` |

### 3.2 State (G9, status telegrams only)

| G9 | State |
|---|---|
| `81` | **heating** |
| `99` | **ready**, no heat demand |
| `C9` | heat demand, **no flow** (pump off or flow switch open) |
| `8F` | heat demand, pump on, no flow |
| `9F` | no flow, no heat demand |
| `D9` | no water (level switch open); also standby and start-up |
| `89` | briefly during start-up |
| `19` / `59` | **temperature sensor open** (G7 = `00`). The display shows error "0" |

- **Heat demand:** `(G9 & 0x90) == 0x80`, which is true for `81`, `C9`, `8F` and `89`.
- Treat the values as a **state table**, not as single bits. No consistent bit scheme was found.
- **Heating control of the MU-35:** heating starts when setpoint ≥ actual + 2 K and stops when setpoint ≤ actual.
- Above about 44 °C the display shows **"OH"** (overheat). G9 stays `99`, G7 becomes `B4`.

### 3.3 Temperature (G7)

The sensor is an **NTC 50 kΩ @ 25 °C, B ≈ 3950**. It was calibrated by plugging fixed resistors into the TEMP input and reading the panel display:

| Resistor | NTC calc. | Display | G7 | Formula |
|---|---|---|---|---|
| 180 kΩ | −1.3 °C | 00 | `FF` | 0 ✓ |
| 75 kΩ | 16.1 °C | 16 | `F7` | 16 ✓ |
| NTC | – | 19 | `76` | 19 ✓ |
| 54.5 kΩ (NTC) | 23.1 °C | 23 | `74` | 23 ✓ |
| 47 kΩ | 26.4 °C | 27 | `72` | 27 ✓ |
| 39 kΩ | 30.7 °C | 31 | `70` | 31 ✓ |
| 39k ‖ 180k | 35.4 °C | 35 | `6E` | 35 ✓ |
| 100 kΩ | 10.2 °C | 10 | `BD` | ✗ (unexplained) |
| 22 kΩ | 44.7 °C | OH | `B4` | – |
| open | – | error 0 | `00` | – |

**Encoding:** G7 is the **inverted temperature, rotated right by one bit**. To decode:

```
T [°C] = NOT( (G7 << 1) | (G7 >> 7) ) & 0xFF
```

For G7 < `0x80` this is simply `T = 255 − 2·G7`. The lowest temperature bit sits in bit 7, so the resolution is 1 °C.
After a change the MU-35 needs 10–30 s until the value is stable (filtering).

## 4 · What the bus does *not* carry

- The pump states. The MU-35 does not report them, so the controller tracks them itself.
- The setpoint on green. It is only sent on red, in R4.
- Clock and timer programmes. They live in the panel.
- The light colours. The panel only sends the light mode.

## 5 · Open questions

- Does the MU-35 accept a 5 °C setpoint, or does it clamp to 7 °C internally?
- What does G7 = `BD` at 10 °C mean?
- What do G5/G6 and the extra telegram (G8 ≠ `FF`) contain?
- R5 key codes in detail.
