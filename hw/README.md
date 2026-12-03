# C4 Modbus gateway (ESP32 "Ping2 clone") - rev F

Rev F = rev E with the **RJ-45 jack pinout corrected**. Everything else (parts, placement, firmware)
is unchanged. 2-layer, 100 x 62 mm, four M3 holes in a 92 x 54 mm pattern.

## Why rev F
Revs B-E assumed the AHU cable was a rollover and mirrored the jack pinout. Your first power-up
proved the cables are straight: the board's pin 3 met +19 V and pin 6 met GND. D3 then conducted
backwards through F1, which tripped (heat under the jack) and loaded the C4 supply (15.5 V).
Rev F goes back to the C4 socket's own pinout on **both J1 and J2**:

| Pin | Signal |
|---|---|
| 3 | **+19 V** (from the C4) |
| 4 | **A** |
| 5 | **B** |
| 6 | **GND** |
| 1, 2, 7, 8 | not connected |

Pins 3 and 6 still pass straight J1 <-> J2; A/B are relayed by the ESP32 or joined by K1 in bypass.

## Using a rev E board (adapters)
A rev E board works if **both** jacks get a pin-mirroring adapter, so that every pin n becomes 9-n:
1<->8, 2<->7, 3<->6, 4<->5. Either:
- two screw-terminal RJ-45 breakouts per jack, wired crosswise (1-8, 2-7, 3-6, 4-5), or
- a short flat 8-core cable crimped with both plugs the same way round (a "rollover";
  a Cisco console cable is one).
Put one adapter between the AHU cable and J1, and one between J2 and the panel cable.
**Verify before connecting the AHU:** through the adapter, the AHU cable's +19 V position must reach
F1's input pad and its GND position the board's GND (TP3). Check with a meter, unpowered.

## Files
- `kicad/` - KiCad project (schematic + board + project symbol library). This is the source;
  everything in `fab/` is exported from it.
- `c4gw-revF-BOM.csv` - bill of materials
- `fab/revF/c4gw-revF-gerbers.zip` - JLCPCB, all defaults
- `fab/revF/` - schematic PDF, assembly drawings (top/bottom), renders

A new revision gets its own `fab/revX/` folder with fresh exports, and a `hw-revX` tag on
the commit they were exported from.

## Verification (rev F)
- DRC: 0 unconnected pads; no copper, clearance, hole, thermal or keep-out errors (remaining:
  "library not in table" warnings that resolve in a normal KiCad install, silkscreen at the jack edges).
- Pad nets vs rev E: only J1/J2 pins 3-6 and the SM712 pin roles differ, as intended.
- Schematic vs board: all 27 nets match, every footprint linked.
- A/B pairs re-routed by hand, length-matched: 18.19 mm each; no signal vias; 154 stitching vias.

## JLCPCB manufacturability audit (2-layer, 1 oz)
```
Track width (min)                        0.300  limit 0.127  OK
Via drill (min)                          0.400  limit 0.300  OK
Via annular ring (min)                   0.200  limit 0.130  OK
PTH annular ring (min, rec. 0.25)        0.250  limit 0.250  OK
Hole-to-hole, different nets (min)       1.392  limit 0.500  OK
Copper to board edge (min)               0.597  limit 0.300  OK
Copper clearance (min, DRC-verified)     0.250  limit 0.127  OK
Silk text height (min)                   1.000  limit 1.000  OK
Silk text stroke (min)                   0.160  limit 0.153  OK
Silk line width (min)                    0.160  limit 0.153  OK
```

## Bring-up (always current-limited first)
1. **Jack check, unpowered:** plug your open-ended cable into J1. The wire on plug position 3 must
   reach F1's input pad, position 6 must reach GND (TP3). Do the same on J2.
2. Bench supply 19-20 V, **current limit ~150 mA**, through the jack: + on position 3, - on position 6.
   Expect ~19 V at TP1, ~4.7 V at TP2, a few mA (more with the relay energised).
3. Relay test without DevKit: relay off -> J1 pin 4 <-> J2 pin 4 and J1 pin 5 <-> J2 pin 5 read ~0 ohm.
   Apply 3.3 V from an external supply (- to TP3, + to J6 pin 7 / GPIO18): relay clicks, "GW" lights.
4. Fit ICs and DevKit (flash it off the board or via USB on the board), then connect the real cables.
5. On the real cables: panel works through relay switching, ESP32 reset, power loss, watchdog fault.

## License
Copyright Romi Agar 2026.

This source describes Open Hardware and is licensed under the CERN-OHL-P v2 (see `LICENSE`).
You may redistribute and modify this documentation and make products using it under the
terms of the CERN-OHL-P v2 (https://cern.ch/cern-ohl). This documentation is distributed
WITHOUT ANY EXPRESS OR IMPLIED WARRANTY, INCLUDING OF MERCHANTABILITY, SATISFACTORY QUALITY
AND FITNESS FOR A PARTICULAR PURPOSE. Please see the CERN-OHL-P v2 for applicable conditions.
