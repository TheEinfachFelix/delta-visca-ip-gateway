"""Tests a flashed gateway over the network. Changes nothing on the cameras.

python test/test_device.py 192.168.178.201 [--ports 4] [--bind 192.168.178.43]

--bind selects the PC's network interface, e.g. when a VPN also routes the network.
"""
import argparse, ipaddress, socket, statistics, struct, time

a = argparse.ArgumentParser()
a.add_argument("base"); a.add_argument("--ports", type=int, default=4); a.add_argument("--bind", default="")
a = a.parse_args()
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((a.bind, 0))
hosts = [str(ipaddress.ip_address(a.base) + i) for i in range(a.ports)]
seq = 0
failed = False

def ask(host, kind, payload, timeout=0.6):
    """returns (payload, ms) of the answers up to the final one"""
    global seq
    seq += 1
    t = time.perf_counter()
    s.sendto(struct.pack(">HHI", kind, len(payload), seq) + payload, (host, 52381))
    out = []
    while (left := timeout - (time.perf_counter() - t)) > 0:
        s.settimeout(left)
        try: data, src = s.recvfrom(100)
        except socket.timeout: break
        k, n, q = struct.unpack(">HHI", data[:8])
        if q != seq: continue
        assert src == (host, 52381), f"answer for {host} came from {src}"
        assert n == len(data) - 8
        out.append((k, data[8:], (time.perf_counter() - t) * 1000))
        if data[8] != 0x90 or data[9] >> 4 != 4: break
    return out

def check(name, ok, info=""):
    global failed
    failed |= not ok
    print("ok    " if ok else "FAILED", name, info)

for h in hosts:
    r = ask(h, 0x0200, b"\x01")
    check(f"{h} sequence reset", bool(r) and r[0][:2] == (0x0201, b"\x01"))
for h in hosts:
    ms = [r[0][2] for _ in range(50) if (r := ask(h, 0x0200, b"\x01"))]
    check(f"{h} 50 round trips", len(ms) >= 49, f"{len(ms)} answered, median {statistics.median(ms):.1f} ms, max {max(ms):.1f} ms" if ms else "")

for bad in (b"", b"\x01", b"\x01\x00\x00\x05\x00\x00\x00\x01\x81", b"\xff" * 60, b"\xff" * 1400):
    s.sendto(bad, (hosts[0], 52381))
check("still alive after garbage", bool(ask(hosts[0], 0x0200, b"\x01")))

names = {b"\x04\x00": "power", b"\x04\x47": "zoom", b"\x04\x48": "focus", b"\x04\x35": "white balance",
         b"\x04\x39": "exposure", b"\x04\x38": "focus mode", b"\x06\x12": "pan/tilt"}
for i, h in enumerate(hosts):
    if not ask(h, 0x0110, b"\x81\x09\x04\x00\xff"):
        print(f"--     camera {i + 1}: no camera answers")
        continue
    for op, name in names.items():
        r = ask(h, 0x0110, b"\x81\x09" + op + b"\xff")
        ok = bool(r) and r[0][0] == 0x0111 and r[0][1][:2] == b"\x90\x50"
        check(f"camera {i + 1} {name}", ok, f"{r[0][1].hex(' ')}  {r[0][2]:.0f} ms" if r else "no answer")
raise SystemExit(failed)
