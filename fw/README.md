# c4gw firmware: ESP32 "Ping2 clone" for Komfovent C4

Runs on the c4gw rev E/F PCB (rev E needs rollover adapters on both jacks) (ESP32 30-pin DevKit). Targets **ESP-IDF v6.1** (builds cleanly, no warnings in project code; 17 % free per OTA slot).

## How it works
- **bus task**: the only code that touches the C4 side (UART1: TX 26, RX 25, RTS 27).
  Serializes all requests; requests from the panel always go before Home Assistant's.
- **panel task**: answers the C4 panel (UART2: TX 17, RX 16, RTS 4). Every panel frame is
  forwarded verbatim to the C4 and the C4's reply relayed back; no register knowledge needed.
  Replies that would arrive after `C4GW_PANEL_DEADLINE_MS` are dropped (the panel retries).
- **Modbus TCP** on port 502: MBAP -> RTU -> C4 -> back. The C4 leaves ~0.5 % of requests
  unanswered at random, so an unanswered TCP request is retried up to 2 times (`tcp_retry`
  in `/status`); only then does the client get exception 0x0B (gateway target failed to
  respond, counted in `tcp_no_reply`). Without the retry, every miss made the HA integration
  mark all entities unavailable for one poll.
- RTS is driven by the UART in hardware RS-485 mode (DE and /RE of the MAX3485).
- 19200 8E1 on both segments; 1 kHz FreeRTOS tick for ~3 ms frame-gap detection.
- The relay starts before Wi-Fi, so the wall panel keeps working with Wi-Fi down.


## Bypass relay (rev D, GPIO18)
- Boot: the relay stays OFF (panel wired to the unit); the ESP32 only listens. When ready it waits
  for a >=150 ms quiet gap after a panel poll, energises the relay (GW LED on) and starts relaying.
- If 20 consecutive panel transactions get no answer from the unit, it drops back to bypass and
  retries after 60 s. `/status` shows `"mode"` and `"bypass_events"`.
- Before an OTA restart it switches to bypass first; any reset/crash releases the relay too.
- Engages only after a full 150 ms of silence on the shared bus; continuous traffic -> stays in
  bypass and retries 5 s later.
- Liveness (rev E): the bus and panel tasks stamp heartbeats (panel reads are bounded to 500 ms).
  The supervisor toggles GPIO13 (TPS3828 WDI) every 250 ms only while all heartbeats are fresh
  (stale = 1.5 s). A stalled task -> bypass after ~1.5-2.15 s; the external watchdog (0.9-2.5 s
  timeout) resets the ESP32 ~2.6-4.3 s after the stall and it boots back into bypass.
- If a stalled task still holds a transmit lock when bypass is needed (400 ms shared deadline),
  its DE/RE pin is taken from the UART and held low before the relay closes; never reconnect
  with a possibly enabled driver.
- Mode changes are serialised with both transmit paths (unit TX and panel TX mutexes held for the
  whole frame incl. uart_wait_tx_done): the relay never moves while a transceiver drives the bus. `CONFIG_ESP_TASK_WDT_PANIC=y` as a second layer.
- While bypassed, Modbus TCP requests get exception 0x0B (the ESP32 must not drive the shared bus).

## Design rule: one owner per UART
Only the task that owns a UART reads or flushes it (unit UART: bus task in gateway mode, the
supervisor's engage() only while bypassed and under the unit TX lock; panel UART: panel task
only). A non-owner calling uart_flush_input() on a UART whose owner is blocked in
uart_read_bytes() waits on the driver's RX mutex and can starve forever behind a
higher-priority owner (this was the task-watchdog reset on first hardware test).

## Host tests
    python3 test/host_tests.py
Extracts the real `engage()`, `gateway_bypass()` and `force_drivers_off()` from `main/gateway.c`,
builds pthread harnesses with gcc and runs the takeover, concurrency and lock-timeout scenarios.

## Toolchain
ESP-IDF **v6.1**, e.g. via Espressif's installation manager on macOS:

    brew install libgcrypt glib pixman sdl2 libslirp dfu-util cmake python
    brew tap espressif/eim && brew install eim
    eim install -i v6.1

Notes for v6.x: the default C library is now Picolibc (all format strings use plain 32-bit
types, so it behaves the same as Newlib); all `sdkconfig.defaults` options still apply unchanged.
The code itself needed no API changes; it should also still build on v5.3.x.

## Build & first flash (USB, DevKit off the PCB)
    idf.py set-target esp32
    idf.py menuconfig        # "C4 Modbus gateway": Wi-Fi SSID/password, OTA token
    idf.py build flash monitor

Wi-Fi credentials and the OTA token live in `sdkconfig` (git-ignored); don't commit it.

## Updates over Wi-Fi
    curl -H "X-OTA-Token: <token>" --data-binary @build/c4gw.bin http://<ip>/update

Rollback is enabled: a new image that never gets an IP address is reverted on the next reboot.

## Bring-up
1. `curl http://<ip>/status` shows counters: `panel_req`, `unit_ok`, `unit_timeout`,
   `panel_late`, `max_panel_latency_ms`, `max_unit_reply_ms`, ...
2. Enable `C4GW_LOG_FRAMES` in menuconfig to log every transaction with hex dumps; this
   also shows the panel's poll pattern (which registers, how often).
3. `../tools/c4_probe.py <ip> 254` reads the main C4 registers through the gateway.
   If 254 doesn't answer, use the address the C4 reports in register 1006.
4. Point the komfovent_c4 Home Assistant integration at `<ip>:502` with the same unit id.

Healthy signs: `panel_late` and `panel_no_reply` stay at 0 (or near it) while HA polls,
and `max_panel_latency_ms` stays well under the deadline.

## License
MIT, see `LICENSE`.
