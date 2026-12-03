#!/usr/bin/env python3
"""Read the Komfovent C4 through the gateway over Modbus TCP (no dependencies).

usage: c4_probe.py <gateway-ip> [unit-id]     (unit id: try 254, then what reg 1006 says)
Register numbers are the 1-based ones from the C4 documentation; the wire
address is number - 1.
"""
import socket, struct, sys

def read_holding(sock, uid, first_reg, count, tid=[0]):
    tid[0] = (tid[0] + 1) & 0xFFFF
    pdu = struct.pack('>BHH', 3, first_reg - 1, count)
    sock.sendall(struct.pack('>HHHB', tid[0], 0, len(pdu) + 1, uid) + pdu)
    hdr = sock.recv(7, socket.MSG_WAITALL)
    _, _, length, _ = struct.unpack('>HHHB', hdr)
    body = sock.recv(length - 1, socket.MSG_WAITALL)
    if body[0] & 0x80:
        raise RuntimeError(f'Modbus exception 0x{body[1]:02X}' +
                           (' (C4 did not answer)' if body[1] == 0x0B else ''))
    return list(struct.unpack(f'>{body[1] // 2}H', body[2:]))

def s16(v):
    return v - 0x10000 if v & 0x8000 else v

if __name__ == '__main__':
    host = sys.argv[1]
    uid = int(sys.argv[2]) if len(sys.argv) > 2 else 254
    with socket.create_connection((host, 502), timeout=3) as s:
        g = read_holding(s, uid, 1000, 14)
        v = read_holding(s, uid, 1100, 17)
        t = read_holding(s, uid, 1200, 6)
    print(f"power={'on' if g[0] else 'off'} season={'winter' if g[1] else 'summer'} "
          f"time={g[2] >> 8:02d}:{g[2] & 0xFF:02d} modbus_addr={g[6]}")
    print(f"warnings=0x{g[7]:04X} stop_flags=0x{g[8]:04X} stop_code={g[9]} recuperator={g[10]}%")
    print(f"level manual={v[0]} current={v[1]} mode={'auto' if v[2] else 'manual'} "
          f"fans={'running' if v[14] else 'stopped'} supply={v[15]}% exhaust={v[16]}%")
    print(f"supply air={s16(t[0]) / 10:.1f} C setpoint={t[1] / 10:.1f} C")
