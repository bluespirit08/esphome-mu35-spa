# Lessons learned

These cost the most time. Most of them apply to any reverse engineering of a serial bus.

1. **Measure the baud rate, don't assume it.** For months the bus was read at 9600 baud. The bytes
   were stable and self-consistent, but wrong. A framing-error counter (77 % at 9600) and the bit time
   measured from the edges (96.00 µs) revealed the real rate of 10 417 baud.
   *"Decoded consistently" does not mean "decoded correctly".*
2. **A UART repeater rebuilds the bits at its own rate.** At the wrong rate the receiver rejects the
   copy. An edge-by-edge copy (GPIO interrupt) proved this in one step.
3. **A GPIO edge ISR is not good enough for continuous operation.** WiFi and flash access delay the
   interrupt by up to ~70 µs. The corrupted bits randomly switched relays. The hardware UART at the
   correct rate is clean.
4. **Stabilise first, then measure.** Measurements on an unstable system give random results.
5. **Test single functions slowly, announced, both on and off.** The observations of the person at the
   spa (symbol, LED, relay click) belong to every test.
6. **Read ESP32-C3 logs through the native API**, not via USB-JTAG.
7. **Test on the removed board with a lamp on the relay outputs.** Only this showed that the MU-35 does
   not start the circulation pump when it heats.
8. **Record status bytes as a state table, not as bit hypotheses.** "Bit 0x40 = no flow" matched one
   test and was disproved by the next one.
9. **Think through the safety logic for "no flow" too.** With the pump off there is no pressure, so the
   board reports `C9` instead of `81`. Logic that starts the pump only on `81` never starts it.
10. **Don't rebuild the panel's logic.** Define your own simple operating modes in Home Assistant.
11. **Use signed arithmetic with timestamps written by an ISR.** `now − last_rx` underflowed because
    the ISR updated `last_rx` after `now` had been read. This caused a false standalone mode.
12. **Calibrate with fixed resistors instead of a thermometer.** Determine the sensor type from one
    measurement, pick resistors by calculation and read the display. Eight points took 20 minutes.
13. **Look at all data points together before calling outliers "noise".** The "corrupted" temperature
    bytes were a bit rotation.
14. **Watch out for a second telegram type.** An extra telegram every 18 s caused false
    "heat demand off/on" events until only status telegrams (G8 = `FF`) were evaluated.
