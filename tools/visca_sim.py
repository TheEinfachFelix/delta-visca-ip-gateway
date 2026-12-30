"""Simulated Cisco/Tandberg PrecisionHD 1080p 12x behind a VISCA-over-IP gateway.

Logs every datagram and answers as the camera manual describes: unknown commands get a
syntax error. The gateway part (Sony header, sequence number, RESET, optional ACK) is what
the firmware will have to do later.

  python visca_sim.py [--bind 127.0.0.1] [--seconds 60] [--log capture.jsonl]
                      [--no-ack] [--version-reply] [--baud 9600] [--think-ms 5] [--gateway]
"""
import argparse
import json
import select
import socket
import struct
import time

CMD, INQ, REPLY, SETTING, CTRL, CTRL_REPLY = 0x0100, 0x0110, 0x0111, 0x0120, 0x0200, 0x0201


def nib(value, count):
    return bytes((value >> (4 * i)) & 0xF for i in reversed(range(count)))


def unnib(data):
    value = 0
    for b in data:
        value = value << 4 | (b & 0xF)
    return value


class Camera:
    """Command set from the Cisco PrecisionHD camera guide (D14640.17)."""

    def __init__(self, version_reply=False, gateway=False):
        self.version_reply = version_reply
        self.gateway = gateway  # emulate what the camera lacks: iris/gain inquiry, presets
        self.iris, self.gain, self.presets = 25, 15, {}
        self.pan = self.tilt = self.zoom = 0
        self.focus = 4300
        # opcode prefix -> stored one-byte mode
        self.modes = {"0400": 2, "0435": 0, "0439": 0, "0433": 3, "0461": 3, "0466": 3,
                      "0451": 2, "0438": 2, "0608": 3, "0609": 3}

    def handle(self, body):
        """body: message without address byte and terminator. Returns bytes after 0x90."""
        h = body.hex()
        if h.startswith("09"):
            data = self.inquiry(h[2:])
            return b"\x60\x02" if data is None else b"\x50" + data
        if h.startswith("01") and self.command(h[2:], body[1:]):
            return b"\x50"
        return b"\x60\x02"

    def inquiry(self, op):
        if op in self.modes and op != "0609":
            return bytes([self.modes[op]])
        if op == "0002" and self.version_reply:
            return bytes.fromhex("00000000000002")
        if self.gateway and op in ("044b", "044c"):
            return nib(self.iris if op == "044b" else self.gain, 4)
        return {"0447": nib(self.zoom, 4), "0448": nib(self.focus, 4),
                "0612": nib(self.pan & 0xFFFF, 4) + nib(self.tilt & 0xFFFF, 4),
                "0422": bytes.fromhex("50000000"), "0475": nib(0, 4), "0452": nib(4, 4),
                "0623": nib(0, 4), "0423": b"SIM"}.get(op)

    def command(self, op, raw):
        if op == "0001":
            return True
        if len(raw) == 3 and op[:4] in self.modes:
            self.modes[op[:4]] = raw[2]
            return True
        if len(raw) == 3 and op[:4] in ("0407", "0408"):
            return True
        if len(raw) == 6 and op[:4] in ("0447", "0448", "044b", "044c", "0475", "0452"):
            if op[:4] == "0447":
                self.zoom = unnib(raw[2:])
            elif op[:4] == "0448":
                self.focus = unnib(raw[2:])
            elif op[:4] == "044b":
                self.iris = unnib(raw[2:])
            elif op[:4] == "044c":
                self.gain = unnib(raw[2:])
            return True
        if self.gateway and len(raw) == 4 and op[:4] == "043f":
            if raw[2] == 1:
                self.presets[raw[3]] = (self.pan, self.tilt, self.zoom)
            elif raw[2] == 2 and raw[3] in self.presets:
                self.pan, self.tilt, self.zoom = self.presets[raw[3]]
            return True
        if len(raw) == 6 and op[:4] == "0601":
            return True
        if len(raw) == 2 and op == "0605":
            self.pan = self.tilt = 0
            return True
        if len(raw) == 12 and op[:4] == "0602":
            self.pan, self.tilt = unnib(raw[4:8]), unnib(raw[8:12])
            return True
        return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=52381)
    ap.add_argument("--seconds", type=float, default=0, help="0 = until Ctrl+C")
    ap.add_argument("--log", default="capture.jsonl")
    ap.add_argument("--no-ack", action="store_true", help="omit the ACK, like the camera itself")
    ap.add_argument("--version-reply", action="store_true", help="answer CAM_VersionInq")
    ap.add_argument("--baud", type=int, default=0, help="simulate serial timing, 0 = instant")
    ap.add_argument("--think-ms", type=float, default=5, help="assumed camera processing time")
    ap.add_argument("--gateway", action="store_true",
                    help="also answer iris/gain inquiries and presets, as the firmware should")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((args.bind, args.port))
    cam, start = Camera(args.version_reply, args.gateway), time.time()
    print(f"listening on {args.bind}:{args.port}", flush=True)

    with open(args.log, "a", encoding="utf8") as log:
        while not args.seconds or time.time() - start < args.seconds:
            if not select.select([sock], [], [], 0.2)[0]:
                continue
            try:
                pkt, addr = sock.recvfrom(2048)
            except ConnectionResetError:  # Windows reports a closed peer port here
                continue
            out, framed = [], False
            kind = seq = None
            payload = pkt
            if len(pkt) >= 8:
                kind, length, seq = struct.unpack("!HHI", pkt[:8])
                framed = kind in (CMD, INQ, SETTING, CTRL) and length == len(pkt) - 8
                if framed:
                    payload = pkt[8:]
            if framed and kind == CTRL:
                if payload == b"\x01":
                    out.append((CTRL_REPLY, b"\x01"))
            elif len(payload) >= 3 and payload[-1] == 0xFF and payload[0] & 0xF0 == 0x80:
                answer = cam.handle(payload[1:-1])
                if args.baud:  # one shared UART: strictly one exchange after the other
                    time.sleep((len(payload) + len(answer) + 2) * 10 / args.baud + args.think_ms / 1000)
                if payload[1] == 0x01 and answer[0] == 0x50 and not args.no_ack:
                    out.append((REPLY, b"\x90\x41\xff"))
                    answer = b"\x51"
                out.append((REPLY, b"\x90" + answer + b"\xff"))
            if not framed and payload[0] & 0xF0 != 0x80:
                continue  # our own reply looped back: on 127.0.0.1 the client may share our port
            for k, body in out:
                sock.sendto(struct.pack("!HHI", k, len(body), seq) + body if framed else body, addr)
            log.write(json.dumps({"t": round(time.time() - start, 4), "from": f"{addr[0]}:{addr[1]}",
                                  "type": f"{kind:04x}" if framed else "raw", "seq": seq if framed else None,
                                  "rx": payload.hex(" "), "tx": [b.hex(" ") for _, b in out]}) + "\n")
            log.flush()


if __name__ == "__main__":
    main()
