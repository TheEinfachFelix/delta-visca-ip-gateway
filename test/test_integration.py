"""Uses every function of the flashed gateway on real cameras, all cameras at the same time.

python test/test_integration.py 192.168.178.201 [--ports 4] [--bind 192.168.178.43] [--seconds 0]

The cameras move a little (about half a second of slow pan, tilt and zoom) and return to where they were. Picture settings
are changed for some seconds and restored to automatic. Preset 127 is overwritten.
--seconds adds a soak test of that length with the traffic of a controller.
"""
import argparse, ipaddress, random, socket, struct, threading, time

a = argparse.ArgumentParser()
a.add_argument("base"); a.add_argument("--ports", type=int, default=4); a.add_argument("--bind", default="")
a.add_argument("--seconds", type=int, default=0)
a.add_argument("--only", default="", help="names of the tests to run")
a = a.parse_args()
results = []; lock = threading.Lock()

class Failed(Exception): pass

class Camera:
    def __init__(self, number):
        self.number, self.host = number, str(ipaddress.ip_address(a.base) + number - 1)
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); self.socket.bind((a.bind, 0))
        self.sequence = random.randrange(1 << 30); self.count = 0; self.slowest = 0

    def send(self, message):
        data = bytes.fromhex(message)
        self.sequence += 1
        self.socket.sendto(struct.pack(">HHI", 0x110 if data[1] == 9 else 0x100, len(data), self.sequence) + data, (self.host, 52381))
        return self.sequence

    def ask(self, message, timeout=4.0):
        """final answer as hex text, None if there is none"""
        start = time.perf_counter(); sequence = self.send(message); acknowledged = False
        while (left := timeout - (time.perf_counter() - start)) > 0:
            self.socket.settimeout(left)
            try: data = self.socket.recv(300)
            except socket.timeout: break
            if struct.unpack(">I", data[4:8])[0] != sequence: continue
            if data[9] >> 4 == 4: acknowledged = True; continue
            self.count += 1; self.slowest = max(self.slowest, time.perf_counter() - start)
            if data[9] == 0x51 and not acknowledged: raise Failed(f"{message}: completion without ACK")
            return data[8:].hex(" ")
        return None

    def get(self, op):
        # while the camera drives to a position some inquiries stay unanswered, as with a controller
        for _ in range(12):
            answer = self.ask("8109" + op + "ff", 1)
            if answer and answer.startswith("90 50"): return bytes.fromhex(answer)[2:-1]
            time.sleep(0.3)
        raise Failed(f"inquiry {op}: {answer}")

    def do(self, op):
        answer = self.ask("8101" + op + "ff")
        if answer != "90 51 ff": raise Failed(f"command {op}: {answer}")

    def number_of(self, op): return [int("".join(f"{x & 15:x}" for x in d[i:i + 4]), 16) for d in [self.get(op)] for i in range(0, len(d), 4)]

def nibbles(value): return "".join(f"0{c}" for c in f"{value & 0xffff:04x}")
def expect(what, got, wanted):
    if got != wanted: raise Failed(f"{what}: {got} instead of {wanted}")
def near(what, got, wanted, tolerance):
    if any(abs(g - w) > tolerance for g, w in zip(got, wanted)): raise Failed(f"{what}: {got} instead of {wanted}")
def eventually(what, check, seconds=8):
    end = time.time() + seconds
    while True:
        try: return check()
        except Failed:
            if time.time() > end: raise
        time.sleep(0.2)

def offered(c):
    expect("tint", c.ask("8109 0444 ff"), "90 60 02 ff")
    expect("menu", c.ask("8101 0606 02 ff"), "90 60 02 ff")
    c.get("0443")

def white_balance(c):
    c.do("043505"); c.do("0443" + nibbles(255)); time.sleep(0.4)
    red = c.number_of("0443")[0]; seen = [red]
    for i in range(31): # one click on minus after the other, reading in between
        c.do("0443" + nibbles(red - 1)); time.sleep(0.2 if i % 4 else 1.5)
        red = c.number_of("0443")[0]; seen.append(red)
        expect("mode", c.get("0435"), b"\x05")
    expect("levels", seen[:32], [255 - (l * 255 + 15) // 31 for l in range(32)])
    c.do("043500"); time.sleep(0.5)
    expect("automatic", c.get("0435"), b"\x00")

def colour_temperature(c):
    """the way Middle Control uses: clicks from cold to warm and back"""
    kelvin = lambda: (lambda d: d[0] << 4 | d[1])(c.get("0420"))
    c.do("043505"); c.do("04200000"); value = kelvin(); expect("coldest", value, 0); seen = 0
    for step in [1] * 31 + [-1] * 31:
        old = value; value += step
        c.do(f"0420{value >> 4:02x}{value & 15:02x}"); time.sleep(0.2); value = kelvin(); seen += (value - old) * step > 0
    expect("steps", (seen, value), (62, 0)); c.do("043500")

def middle_control_clicks(c):
    """as recorded: about six clicks a second, polling and setting the mode in between, ignoring what it reads"""
    levels = lambda: 31 - round(c.number_of("0443")[0] * 31 / 255)
    c.do("043500"); time.sleep(1); c.do("043520"); c.do("04200000"); time.sleep(1.5)
    expect("coldest", levels(), 31); seen = []
    sent = 0
    for value in range(1, 32):
        if value % 7 == 0:
            c.do("043520"); expect("mode", c.get("0435"), b"\x20"); c.get("0420")
        time.sleep(max(0, sent + 0.16 - time.time())); sent = time.time() # quicker ones would count as dragging
        c.do(f"0420{value >> 4:02x}{value & 15:02x}"); seen.append(levels())
    expect("levels", seen, list(range(30, -1, -1)))
    time.sleep(3); expect("warmest", levels(), 0); c.do("043500")

def one_push_white_balance(c):
    c.do("043505"); c.do("043503"); eventually("kept", lambda: expect("one push mode", c.get("0435"), b"\x05"), 25); c.do("043500")

def exposure(c):
    try:
        c.do("043903"); expect("manual", c.get("0439"), b"\x03")
        for op, values in ("044c", range(1, 14)), ("044b", list(range(0x19, 4, -4)) + [0x19]):
            for value in values:
                c.do(op + nibbles(value)); expect(op, c.number_of(op), [value])
        c.do("044b" + nibbles(5))
    finally: c.do("043900")
    expect("automatic", c.get("0439"), b"\x00"); expect("iris open", c.number_of("044b"), [0x19])

def state_while_moving(c):
    """the camera itself is silent while the iris moves"""
    for on in "02", "03":
        c.do("043500"); c.get("0435")
        c.do("043903"); c.do("044b" + nibbles(5)); c.do("043900"); c.do("7e010a00" + on); c.do("043505")
        expect("white balance", c.ask("8109 0435 ff", 1), "90 50 05 ff")
        for _ in range(5): expect("tally", c.ask("8109 7e010a ff", 1), "90 50 " + on + " ff")
        time.sleep(3.5); expect("tally afterwards", c.ask("8109 7e010a ff", 1), "90 50 " + on + " ff")
        expect("white balance afterwards", c.get("0435"), b"\x05")
    c.do("043500")

def switches(c):
    c.do("043900") # backlight needs the automatic
    for op in "0433", "0461", "0466":
        old = c.get(op)
        for value in (5 - old[0], old[0]) if old[0] in (2, 3) else ():
            c.do(op + f"{value:02x}"); eventually(op, lambda: expect(op, c.get(op), bytes([value])))

def tally(c):
    for value in 2, 3, 2, 3:
        c.do(f"7e010a00{value:02x}"); expect("LED", c.get("7e010a"), bytes([value]))

def still(c, op):
    """position after it has come to rest, movements end with a ramp"""
    def check():
        first = c.number_of(op); time.sleep(0.3); expect("standing still " + op, c.number_of(op), first); return first
    return eventually("still", check, 3)

def zoom_focus_preset(c):
    # the cameras usually stop 2 or 3 beside a zoom position
    time.sleep(3.5) # see pan_tilt
    zoom = still(c, "0447"); c.do("043803"); focus = still(c, "0448")
    c.do("043f017f")
    try:
        c.do("040721"); time.sleep(0.5); c.do("040700"); moved = still(c, "0447")
        if moved == zoom: raise Failed("zoom did not move")
        c.do("040821"); time.sleep(0.3); c.do("040800"); still(c, "0448")
        c.do("043f027f")
        eventually("preset zoom", lambda: near("preset zoom", c.number_of("0447"), zoom, 6))
        eventually("preset focus", lambda: near("preset focus", c.number_of("0448"), focus, 700))
        c.do("0447" + nibbles(zoom[0] + 40)); eventually("zoom", lambda: near("zoom direct", c.number_of("0447"), [zoom[0] + 40], 6))
        c.do("0447" + nibbles(zoom[0])); eventually("zoom", lambda: near("zoom back", c.number_of("0447"), zoom, 6))
    finally: c.do("043802")
    c.do("041801"); eventually("one push focus", lambda: expect("focus mode", c.get("0438"), b"\x03")); c.do("043802")

def back(c, start):
    c.do("06020505" + nibbles(start[0]) + nibbles(start[1]))
    eventually("back", lambda: near("position", c.number_of("0612"), start, 2))

def pan_tilt(c):
    time.sleep(3.5) # an iris from another test may still move, a start and stop meanwhile would cancel each other
    start = still(c, "0612")
    for go in "0203", "0301":
        c.do("06010303" + go); time.sleep(0.4); c.do("060103030303"); moved = still(c, "0612")
        if moved == start: raise Failed("did not move")
        back(c, start)

def burst(c):
    """a fast joystick and slider: every message is answered and the final stop is obeyed"""
    waiting = set(); start = still(c, "0612")
    c.do("043903")
    for i in range(120):
        waiting.add(c.send(("8101 0601 0101 " + ("0103" if i % 20 < 10 else "0203") + "ff", "8101044b" + nibbles(5 + i % 21) + "ff", "81090447ff")[i % 3]))
        time.sleep(0.005)
    waiting.add(c.send("8101 0601 0303 0303 ff"))
    end = time.time() + 6; c.socket.settimeout(0.5)
    while waiting and time.time() < end:
        try: data = c.socket.recv(300)
        except socket.timeout: continue
        if data[9] >> 4 != 4: waiting.discard(struct.unpack(">I", data[4:8])[0])
    expect("unanswered messages", len(waiting), 0)
    still(c, "0612"); c.do("043900"); back(c, start)

def soak(c):
    """polls like Middle Control and changes something now and then"""
    end = time.time() + a.seconds; missing = []; n = 0
    while time.time() < end:
        for op in "0400", "0439", "0435", "0443", "0438", "044b":
            n += 1
            if c.ask("8109" + op + "ff", 2) is None: missing.append((time.strftime("%X"), op, "lost"))
        if random.random() < 0.3: c.do(random.choice(["060103030303", "040700", "7e010a0003", "043802"]))
        time.sleep(max(0, random.uniform(0.2, 1)))
    c.do("7e010a0003")
    if missing: raise Failed(f"{len(missing)} of {n} inquiries unanswered: {missing[:5]}")

def white_balance_levels(c):
    """every level is really reached: the reported value is only that of the level the camera is at after some seconds"""
    c.do("043505")
    for level in 5, 12, 21, 26, 29, 30:
        red = 255 - (level * 255 + 15) // 31
        c.do("0443" + nibbles(red)); time.sleep(3.5); expect("level", c.number_of("0443"), [red])
    c.do("043500")

tests = [offered, tally, state_while_moving, switches, exposure, zoom_focus_preset, pan_tilt, burst, white_balance, white_balance_levels, colour_temperature, middle_control_clicks, one_push_white_balance] + [soak] * (a.seconds > 0)

def run(c):
    exposure_mode, balance_mode, iris, gain = c.get("0439"), c.get("0435"), c.number_of("044b"), c.number_of("044c")
    order = tests[:]
    if a.seconds == 0: random.Random(c.number).shuffle(order) # the cameras do different things at the same time
    for test in order:
        start = time.time()
        try: test(c); error = ""
        except Failed as e: error = str(e)
        with lock:
            results.append(not error); print("FAILED" if error else "ok    ", f"camera {c.number} {test.__name__:24} {time.time() - start:5.1f} s ", error, flush=True)
    try: # as the user had it
        if exposure_mode == b"\x03": c.do("043903"); c.do("044b" + nibbles(iris[0])); c.do("044c" + nibbles(gain[0]))
        if balance_mode in (b"\x05", b"\x20"): c.do("0435" + balance_mode.hex())
    except Failed as e: print("could not restore", c.number, e)
    print(f"       camera {c.number}: {c.count} answers, slowest {c.slowest * 1000:.0f} ms", flush=True)

tests = [t for t in tests if not a.only or t.__name__ in a.only.split(",")]
cameras = [c for c in map(Camera, range(1, a.ports + 1)) if c.ask("81090400ff", 1) or c.ask("81090400ff", 1) or time.sleep(3) or c.ask("81090400ff", 1)]
print("cameras:", *(c.number for c in cameras))
threads = [threading.Thread(target=run, args=(c,)) for c in cameras]
[t.start() for t in threads]; [t.join() for t in threads]
print(f"{sum(results)} of {len(results)} passed"); raise SystemExit(not results or not all(results))
