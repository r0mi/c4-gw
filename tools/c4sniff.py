#!/usr/bin/env python3
"""Passively sniff the C4 RS-485 bus (19200 8E1) through a USB-RS485 adapter.

Prints every Modbus RTU frame it can find by CRC: read requests, read responses
(with the register they answer) and writes, e.g. from the wall panel's buttons.
Never transmits.

usage: c4sniff.py <serial-port>     (e.g. /dev/cu.usbserial-XXXX; needs pyserial)
"""
import serial, sys, time, struct
def crc(b):
    c = 0xFFFF
    for x in b:
        c ^= x
        for _ in range(8): c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c
if len(sys.argv) != 2:
    sys.exit(__doc__.strip().splitlines()[-1])
s = serial.Serial(sys.argv[1], 19200, parity='E', timeout=0.05)
buf, t0, last_req = b'', time.time(), None
while True:
    buf += s.read(256)
    found = True
    while found and len(buf) >= 4:
        found = False
        for n in range(4, min(len(buf), 256) + 1):
            if crc(buf[:n-2]) == int.from_bytes(buf[n-2:n], 'little'):
                f, buf, found = buf[:n], buf[n:], True
                addr, fn = f[0], f[1]
                if fn in (3, 4) and n == 8:            # read request
                    reg, cnt = struct.unpack('>HH', f[2:6]); last_req = reg
                    print(f"{time.time()-t0:8.3f} REQ  a={addr} fn={fn} reg={reg+1} n={cnt}")
                elif fn in (3, 4) and n == 5 + f[2]:   # read response
                    vals = struct.unpack(f'>{f[2]//2}H', f[3:-2])
                    print(f"{time.time()-t0:8.3f} RSP  a={addr} from reg {last_req+1}: {vals}")
                elif fn in (6, 16):                    # writes, e.g. from panel buttons
                    print(f"{time.time()-t0:8.3f} WRITE a={addr} fn={fn} {f.hex(' ')}")
                else:
                    print(f"{time.time()-t0:8.3f} ???  {f.hex(' ')}")
                break
    if len(buf) > 300: buf = buf[1:]                  # resync on junk
