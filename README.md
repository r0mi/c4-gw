# c4-gw: Modbus TCP gateway for the Komfovent C4

An ESP32 board that sits in the RS-485 cable between a Komfovent C4 air handling unit and
its C4 PLUS wall panel, and adds Modbus TCP over Wi-Fi (a "Ping2 clone"). The wall panel
keeps working as before; Home Assistant (or any Modbus TCP client) reads and writes the
unit through the gateway.

```
 C4 PLUS panel ──RJ-45 J2──┐            ┌──RJ-45 J1── C4 unit
                           │   c4gw     │
                           │  ESP32 +   │   +19 V / GND pass straight through
                           │  2× RS-485 │   A/B: relayed by the ESP32, or joined
                           │  + relay   │   by the bypass relay if it is off/faulty
                           └─────┬──────┘
                                 │ Wi-Fi, Modbus TCP :502, HTTP /status, OTA /update
                          Home Assistant (komfovent_c4 integration)
```

- The ESP32 is the only master on the unit side. It serialises panel and TCP requests,
  with the panel going first, so the two never collide.
- If the ESP32 resets, crashes or loses the unit, a relay joins panel and unit directly
  (bypass), so the panel keeps reaching the unit.
- The C4 leaves about 0.5 % of requests unanswered at random. The panel retries on its own;
  the gateway retries TCP requests (up to 2 times) so HA does not see the misses.

## Layout

| Path | What |
|---|---|
| [`fw/`](fw/) | ESP-IDF firmware: build, flash, OTA, bring-up, design notes |
| [`hw/`](hw/) | KiCad project (`hw/kicad/`), BOM, fabrication outputs per revision (`hw/fab/revX/`), bring-up checklist |
| [`tools/`](tools/) | Host scripts: `c4_probe.py` (read the unit through the gateway over TCP), `c4rw.py` (read/write over a USB-RS485 adapter), `c4sniff.py` (passive bus sniffer) |

## Quick start

1. Build the board: [`hw/README.md`](hw/README.md) (rev F; rev E needs pin-mirroring adapters).
2. Flash the firmware: [`fw/README.md`](fw/README.md). Wi-Fi credentials and the OTA token
   are set in `idf.py menuconfig` and stay in the git-ignored `fw/sdkconfig`.
3. Check `http://<gateway-ip>/status`: `mode` should be `gateway`, and `panel_no_reply`,
   `tcp_no_reply` and `panel_late` should stay at or near 0.
4. In Home Assistant, add the [komfovent_c4](https://github.com/rkapsi/komfovent_c4)
   integration with host `<gateway-ip>`, port 502 and the unit's Modbus address
   (register 1006).

## Host tools

    python3 -m venv .venv
    .venv/bin/pip install -r tools/requirements.txt
    .venv/bin/python tools/c4sniff.py /dev/cu.usbserial-XXXX

## Versions

Tags: `hw-revX` for board revisions, `fw-vX.Y` for firmware releases. ESP-IDF stamps the
firmware with `git describe --match "fw-v*"` minus the `fw-` prefix, so `/status` shows e.g.
`v1.1` on a tag, `v1.1-3-gabc1234` three commits later, `-dirty` with uncommitted changes.

## License

| Part | License |
|---|---|
| `hw/` (KiCad sources, BOM, fabrication outputs) | [CERN-OHL-P-2.0](hw/LICENSE) |
| `fw/` | [MIT](fw/LICENSE) |
| `tools/` | [MIT](tools/LICENSE) |

Komfovent and C4 are trademarks of their owner; this project is not affiliated with Komfovent.
