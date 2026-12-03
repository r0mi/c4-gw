#!/usr/bin/env python3
"""Read and write Modbus registers from the Komfovent C4 through a USB-RS485 adapter,
sharing the bus with the wall panel (which polls about once per second).

Register specs (wire addresses, 0-based, the same numbers HA's modbus `address` uses):
  1000            one register
  1000-1013       inclusive range
  1000+14         start + count   (also 1000:14)
  0x2A93+10       hex works too
  several specs, or comma-separated: 999-1012,1099+17,10899+10

Examples:
  c4rw.py -p /dev/cu.usbserial-1410 999-1012 1099+17 1199+6
  c4rw.py -p /dev/cu.usbserial-1410 --one-based 1000+14
  c4rw.py -p /dev/cu.usbserial-1410 --fn 4 0-20

If a block read is rejected (e.g. exception 02, illegal address), the block is
re-read one register at a time so you can see exactly which registers exist.

Writes (function 06, single register), each verified by reading it back:
  c4rw.py -p /dev/cu.usbserial-1410 -u 20 --write 1099=2
  c4rw.py -p /dev/cu.usbserial-1410 -u 20 --one-based --write 1100=2 --write 1201=215
Values may be negative (stored as 16-bit two's complement) or hex. You are asked to
confirm before anything is written unless --yes is given.
"""
import argparse
import re
import struct
import sys
import time

import serial

EXCEPTIONS = {
    1: "illegal function",
    2: "illegal data address (register does not exist)",
    3: "illegal data value",
    4: "slave device failure",
    6: "slave busy",
}


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def crc_ok(frame):
    return len(frame) >= 4 and crc16(frame[:-2]) == int.from_bytes(frame[-2:], "little")


def build_read(unit, fn, start, count):
    body = struct.pack(">BBHH", unit, fn, start, count)
    return body + struct.pack("<H", crc16(body))


def build_write(unit, reg, value):
    body = struct.pack(">BBHH", unit, 6, reg, value)
    return body + struct.pack("<H", crc16(body))


def parse_write(spec, one_based):
    try:
        r, v = spec.split("=", 1)
        reg, value = int(r, 0), int(v, 0)
    except ValueError:
        sys.exit(f"bad --write spec {spec!r}, expected REG=VALUE")
    if one_based:
        reg -= 1
    if not 0 <= reg <= 0xFFFF or not -0x8000 <= value <= 0xFFFF:
        sys.exit(f"--write out of range: {spec!r}")
    return reg, value & 0xFFFF


def parse_specs(specs, one_based):
    out = []
    for spec in specs:
        for part in filter(None, (p.strip() for p in spec.split(","))):
            try:
                if re.fullmatch(r"[0-9a-fA-Fx]+-[0-9a-fA-Fx]+", part):
                    a, b = (int(x, 0) for x in part.split("-"))
                    count = b - a + 1
                elif "+" in part or ":" in part:
                    a, n = re.split(r"[+:]", part, maxsplit=1)
                    a, count = int(a, 0), int(n, 0)
                else:
                    a, count = int(part, 0), 1
            except ValueError:
                sys.exit(f"bad register spec: {part!r}")
            if one_based:
                a -= 1
            if a < 0 or count < 1 or a + count > 0x10000:
                sys.exit(f"register spec out of range: {part!r}")
            out.append((a, count))
    return out


class Bus:
    def __init__(self, port, baud, parity, verbose):
        self.s = serial.Serial(port, baud, bytesize=8, parity=parity, stopbits=1, timeout=0.02)
        self.verbose = verbose

    def wait_idle(self, idle_s, max_wait=5.0):
        """Return once the line has been quiet for idle_s (the panel just finished)."""
        deadline = time.monotonic() + max_wait
        quiet_since = time.monotonic()
        while time.monotonic() < deadline:
            if self.s.read(256):
                quiet_since = time.monotonic()
            elif time.monotonic() - quiet_since >= idle_s:
                return True
        return False

    def read_regs(self, unit, fn, start, count, timeout):
        """One read transaction. Returns ('ok', [values]) | ('exc', code) | ('none', reason)."""
        req = build_read(unit, fn, start, count)
        want = 5 + 2 * count
        self.s.reset_input_buffer()
        self.s.write(req)
        self.s.flush()
        buf = b""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            buf += self.s.read(256)
            for i in range(len(buf)):
                if buf[i] != unit or i + 1 >= len(buf):
                    continue
                f = buf[i + 1]
                # Another master's read request on the bus: the panel talked over us.
                if f in (3, 4) and i + 8 <= len(buf) and crc_ok(buf[i:i + 8]) and buf[i:i + 8] != req:
                    return ("none", "collision with panel")
                if f == fn and i + want <= len(buf) and buf[i + 2] == 2 * count \
                        and crc_ok(buf[i:i + want]):
                    return ("ok", list(struct.unpack(f">{count}H", buf[i + 3:i + want - 2])))
                if f == (fn | 0x80) and i + 5 <= len(buf) and crc_ok(buf[i:i + 5]):
                    return ("exc", buf[i + 2])
        return ("none", "timeout" if not buf else f"no valid reply ({buf.hex(' ')})")

    def write_reg(self, unit, reg, value, timeout):
        """One fn-06 transaction. The C4 acknowledges by echoing the request."""
        req = build_write(unit, reg, value)
        self.s.reset_input_buffer()
        self.s.write(req)
        self.s.flush()
        buf = b""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            buf += self.s.read(256)
            for i in range(len(buf)):
                if buf[i] != unit or i + 1 >= len(buf):
                    continue
                f = buf[i + 1]
                if f in (3, 4) and i + 8 <= len(buf) and crc_ok(buf[i:i + 8]):
                    return ("none", "collision with panel")
                if f == 6 and i + 8 <= len(buf) and buf[i:i + 8] == req:
                    return ("ok", value)
                if f == 0x86 and i + 5 <= len(buf) and crc_ok(buf[i:i + 5]):
                    return ("exc", buf[i + 2])
        return ("none", "timeout" if not buf else f"no valid reply ({buf.hex(' ')})")

    def write_with_retry(self, unit, reg, value, timeout, retries, idle_s):
        return self._retry(lambda: self.write_reg(unit, reg, value, timeout), retries, idle_s)

    def read_with_retry(self, unit, fn, start, count, timeout, retries, idle_s):
        return self._retry(lambda: self.read_regs(unit, fn, start, count, timeout), retries, idle_s)

    def _retry(self, op, retries, idle_s):
        last = ("none", "not attempted")
        for attempt in range(retries):
            if not self.wait_idle(idle_s):
                last = ("none", "bus never went idle")
                continue
            last = op()
            if last[0] != "none":
                return last
            if self.verbose:
                print(f"  retry {attempt + 1}: {last[1]}", file=sys.stderr)
        return last


def fmt(addr, v):
    s16 = v - 0x10000 if v & 0x8000 else v
    hi, lo = v >> 8, v & 0xFF
    hints = []
    if hi <= 24 and lo < 60 and v >= 0x100:
        hints.append(f"{hi:02d}:{lo:02d}?")
    if -600 <= s16 <= 1200 and s16 not in (0, 1):
        hints.append(f"{s16 / 10:.1f}?")
    return (f"{addr:6d}  {addr + 1:6d}  {v:6d}  {s16:7d}  0x{v:04X}  "
            f"{' '.join(hints)}").rstrip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("regs", nargs="*", help="register specs to read (see above)")
    ap.add_argument("-w", "--write", action="append", default=[], metavar="REG=VALUE",
                    help="write one register with function 06 (repeatable), then read it back")
    ap.add_argument("-y", "--yes", action="store_true", help="don't ask before writing")
    ap.add_argument("-p", "--port", required=True, help="serial device, e.g. /dev/cu.usbserial-1410")
    ap.add_argument("-u", "--unit", type=int, default=254, help="slave address (default 254)")
    ap.add_argument("--fn", type=int, choices=(3, 4), default=3, help="3 = holding (default), 4 = input")
    ap.add_argument("--one-based", action="store_true", help="specs are 1-based document numbers")
    ap.add_argument("--baud", type=int, default=19200)
    ap.add_argument("--parity", choices=("E", "N", "O"), default="E")
    ap.add_argument("--block", type=int, default=20, help="max registers per request (default 20)")
    ap.add_argument("--timeout", type=float, default=0.3, help="reply timeout, s (default 0.3)")
    ap.add_argument("--retries", type=int, default=4)
    ap.add_argument("--idle", type=float, default=0.15,
                    help="quiet time before transmitting, s (default 0.15; panel polls ~1/s)")
    ap.add_argument("--no-singles", action="store_true",
                    help="don't re-read a rejected block register by register")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()

    if not a.regs and not a.write:
        ap.error("give register specs to read and/or --write REG=VALUE")
    writes = [parse_write(w, a.one_based) for w in a.write]
    reads = parse_specs(a.regs, a.one_based)

    bus = Bus(a.port, a.baud, a.parity, a.verbose)
    if writes:
        print(f"About to write to unit {a.unit}:")
        for reg, val in writes:
            print(f"  wire {reg} (1-based {reg + 1}) = {val} (0x{val:04X})")
        if not a.yes and input("Proceed? [y/N] ").strip().lower() != "y":
            sys.exit("aborted, nothing written")
        for reg, val in writes:
            kind, res = bus.write_with_retry(a.unit, reg, val, a.timeout, a.retries, a.idle)
            if kind == "exc":
                print(f"write {reg}: exception {res:02d} ({EXCEPTIONS.get(res, '?')})")
                continue
            if kind != "ok":
                print(f"write {reg}: no acknowledgement ({res}); reading back anyway")
            k2, r2 = bus.read_with_retry(a.unit, 3, reg, 1, a.timeout, a.retries, a.idle)
            if k2 == "ok":
                ok = "verified" if r2[0] == val else f"MISMATCH (device kept {r2[0]})"
                print(f"write {reg} = {val}: {'acknowledged' if kind == 'ok' else 'no ack'}, "
                      f"read back {r2[0]} -> {ok}")
            else:
                print(f"write {reg} = {val}: read-back failed ({r2})")
        if not reads:
            return

    print("  wire   1-based     dec      s16     hex  hints (time? / tenths?)")
    for start, count in reads:
        for off in range(0, count, a.block):
            s, n = start + off, min(a.block, count - off)
            kind, res = bus.read_with_retry(a.unit, a.fn, s, n, a.timeout, a.retries, a.idle)
            if kind == "ok":
                for i, v in enumerate(res):
                    print(fmt(s + i, v))
            elif kind == "exc" and n > 1 and not a.no_singles:
                print(f"  -- block {s}+{n}: exception {res:02d} ({EXCEPTIONS.get(res, '?')}),"
                      f" reading singly")
                for r in range(s, s + n):
                    k1, r1 = bus.read_with_retry(a.unit, a.fn, r, 1, a.timeout, a.retries, a.idle)
                    if k1 == "ok":
                        print(fmt(r, r1[0]))
                    elif k1 == "exc":
                        print(f"{r:6d}  {r + 1:6d}  -- exception {r1:02d} ({EXCEPTIONS.get(r1, '?')})")
                    else:
                        print(f"{r:6d}  {r + 1:6d}  -- no reply: {r1}")
            elif kind == "exc":
                print(f"{s:6d}  {s + 1:6d}  -- exception {res:02d} ({EXCEPTIONS.get(res, '?')})"
                      + (f" for {n} registers" if n > 1 else ""))
            else:
                print(f"{s:6d}  {s + 1:6d}  -- no reply for {n} register(s): {res}")


if __name__ == "__main__":
    main()
