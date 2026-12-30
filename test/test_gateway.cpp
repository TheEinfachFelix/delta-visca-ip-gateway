// Host test of the gateway core. Run with test/run.sh
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <gateway/camera.hpp>
#include <map>
#include <string>

using namespace gateway;

static int checks = 0;

static std::string hex(const Bytes& data) {
  std::string out;
  char buffer[4];
  for (auto b : data) {
    snprintf(buffer, sizeof(buffer), "%02x ", b);
    out += buffer;
  }
  if (!out.empty())
    out.pop_back();
  return out;
}

static Bytes bytes(const char* text) {
  Bytes out;
  char* end;
  for (auto v = strtol(text, &end, 16); end != text; v = strtol(text, &end, 16)) {
    out.push_back(uint8_t(v));
    text = end;
  }
  return out;
}

static void expect(const std::string& what, const std::string& got, const std::string& wanted) {
  checks++;
  if (got == wanted)
    return;
  printf("FAILED %s\n  got    '%s'\n  wanted '%s'\n", what.c_str(), got.c_str(), wanted.c_str());
  exit(1);
}

static uint32_t now = 0;

struct FakeBus : Bus {
  bool connected = true;
  std::map<std::string, std::string> answers; // request -> answer, default is a completion
  std::function<std::string(const std::string&)> model; // asked first, "" for no opinion
  std::string sent;
  uint32_t count = 0, waited = 0;
  bool spoken = false;

  bool has_spoken(uint32_t) override {
    return spoken;
  }

  std::optional<Bytes> exchange(uint32_t, const Bytes& frame, uint32_t timeout, bool inquiry) override {
    count++;
    spoken = false;
    sent += (sent.empty() ? "" : " | ") + hex(frame);
    if (connected) {
      if (auto modelled = model ? model(hex(frame)) : ""; !modelled.empty())
        return bytes(modelled.c_str());
      auto it     = answers.find(hex(frame));
      auto answer = bytes(it != answers.end() ? it->second.c_str() : inquiry ? "90 50 02 ff" : "90 50 ff");
      if (!answer.empty())
        return answer;
    }
    now += timeout;
    waited += timeout;
    return std::nullopt;
  }
};

// white balance as measured: only even levels can be set, the automatic moves by one level at a time
struct FakeWhiteBalance {
  int level = 21, wanted = 29, polls = 0, overshoot = 0;
  bool automatic = true;

  void move() {
    level += level < wanted ? 1 : level > wanted ? -1 : 0;
  }
  std::string operator()(const std::string& frame) {
    if (frame.starts_with("81 01 04 75")) {
      auto b = bytes(frame.c_str());
      level  = std::min(31, 2 * (b[6] << 4 | b[7]));
    } else if (frame == "81 01 04 35 00 ff") {
      automatic = true;
      polls     = 0;
    } else if (frame == "81 01 04 35 06 ff") {
      automatic = false;
      if (overshoot > 0 && overshoot--)
        move();
    } else if (frame == "81 09 04 35 ff") {
      return automatic ? "90 50 00 ff" : "90 50 06 ff";
    } else if (frame == "81 09 04 75 ff") {
      if (automatic && ++polls == 2)
        move();
      return hex({0x90, 0x50, 0, 0, uint8_t(level >> 4), uint8_t(level & 15), 0xFF});
    } else {
      return "";
    }
    return "90 50 ff";
  }
};

struct FakeStore : PresetStore {
  std::map<uint32_t, Preset> data;
  std::optional<Preset> load(uint32_t port, uint8_t index) override {
    auto it = data.find(port << 8 | index);
    return it == data.end() ? std::nullopt : std::make_optional(it->second);
  }
  bool save(uint32_t port, uint8_t index, const Preset& preset) override {
    data[port << 8 | index] = preset;
    return true;
  }
};

struct Rig {
  FakeBus bus;
  FakeStore store;
  Camera camera{0, bus, store, [] { return now; }};

  Rig() {
    run("81 09 04 00 ff");
  }
  std::string run(const char* message) {
    std::string out;
    bus.sent.clear();
    camera.handle(bytes(message), [&](const Bytes& b) { out += (out.empty() ? "" : " | ") + hex(b); });
    return out;
  }
  void check(const char* message, const char* to_camera, const char* to_controller) {
    auto out = run(message);
    expect(std::string(message) + " -> camera", bus.sent, to_camera);
    expect(std::string(message) + " -> controller", out, to_controller);
  }
};

int main() {
  const char* done     = "90 41 ff | 90 51 ff";
  const char* rejected = "90 60 02 ff";

  { // framing
    auto raw = bytes("01 10 00 05 00 00 01 02 81 09 04 00 ff");
    auto p   = parse_packet(raw.data(), raw.size());
    expect("payload", hex(p->payload), "81 09 04 00 ff");
    expect("sequence", std::to_string(p->sequence), "258");
    expect("reply", hex(build_packet(PacketType::Reply, 0xFFFFFFFF, bytes("90 50 ff"))),
           "01 11 00 03 ff ff ff ff 90 50 ff");
    raw[3] = 6;
    expect("wrong length", parse_packet(raw.data(), raw.size()) ? "accepted" : "dropped", "dropped");
    raw = bytes("01 11 00 03 00 00 00 01 90 50 ff");
    expect("looped reply", parse_packet(raw.data(), raw.size()) ? "accepted" : "dropped", "dropped");
    expect("too short", parse_packet(raw.data(), 8) ? "accepted" : "dropped", "dropped");
  }

  { // which serial frames count as an answer
    auto answer = [](const char* f, bool inquiry) { return std::string(is_answer(bytes(f), inquiry) ? "yes" : "no"); };
    expect("ack", answer("90 41 ff", false), "no");
    expect("completion", answer("90 50 ff", false), "yes");
    expect("late completion", answer("90 50 ff", true), "no");
    expect("data", answer("90 50 02 ff", true), "yes");
    expect("error", answer("90 60 02 ff", true), "yes");
    expect("ir key", answer("90 07 7d 01 04 00 05 01 ff", false), "no");
  }

  { // connecting: probe, then IR off
    Rig r;
    expect("init", r.bus.sent,
           "81 09 04 00 ff | 81 01 06 09 03 ff | 81 01 06 08 03 ff | 81 09 04 00 ff");
  }

  { // passed through
    Rig r;
    for (auto m : {"81 01 04 07 24 ff", "81 01 04 07 00 ff", "81 01 04 08 21 ff", "81 01 04 38 02 ff", "81 01 04 39 03 ff",
                   "81 01 04 35 00 ff", "81 01 04 33 02 ff", "81 01 04 61 03 ff", "81 01 04 66 02 ff", "81 01 04 00 03 ff",
                   "81 01 06 01 0e 0e 01 03 ff", "81 01 06 01 01 01 03 03 ff"})
      r.check(m, m, done);
    r.check("81 09 04 39 ff", "81 09 04 39 ff", "90 50 02 ff");
  }

  { // translated
    Rig r;
    r.check("81 01 06 01 18 14 02 01 ff", "81 01 06 01 0f 0f 02 01 ff", done);
    r.check("81 01 04 4c 00 00 00 01 ff", "81 01 04 4c 00 00 00 0f ff", done);
    r.check("81 01 04 4c 00 00 00 0d ff", "81 01 04 4c 00 00 02 04 ff", done);
    r.check("81 09 04 4c ff", "", "90 50 00 00 00 0d ff");
    r.check("81 01 04 48 00 00 00 00 ff", "81 01 04 48 01 00 00 00 ff", done);
    r.check("81 01 04 48 0c 00 00 00 ff", "81 01 04 48 01 02 04 00 ff", done);
    r.bus.answers["81 09 04 48 ff"] = "90 50 01 02 04 00 ff";
    r.check("81 09 04 48 ff", "81 09 04 48 ff", "90 50 0c 00 00 00 ff");
    r.bus.answers["81 09 04 35 ff"] = "90 50 06 ff";
    r.check("81 09 04 35 ff", "81 09 04 35 ff", "90 50 05 ff");
    r.check("81 01 06 04 ff", "81 01 06 05 ff", done);
    r.check("81 01 06 08 02 ff", "81 01 06 09 02 ff", done); // never enable the IR output
    r.check("81 09 06 08 ff", "", "90 50 02 ff");
    r.check("81 01 7e 01 0a 00 02 ff", "81 01 33 01 01 ff", done);
    r.check("81 01 7e 01 0a 00 03 ff", "81 01 33 01 00 ff", done);
  }

  { // rejected without reaching the camera, including every one the capture contained
    Rig r;
    for (auto m : {"81 01 06 06 10 ff", "81 01 7e 01 02 00 01 ff", "81 09 00 02 ff",
                   "81 09 04 4a ff", "81 01 34 01 ff", "81 01 42 ff", "81 01 50 a2 00 ff", "81 21 ff ff"})
      r.check(m, "", rejected);
    r.check("81 ff", "", "");
    r.check("90 50 02 ff", "", "");
  }

  { // white balance: red selects one of 32 levels
    Rig r;
    FakeWhiteBalance camera;
    r.bus.model = std::ref(camera);
    auto set = [&](int red) {
      char message[40];
      snprintf(message, sizeof(message), "81 01 04 43 00 00 %02x %02x ff", red >> 4, red & 15);
      expect("red", r.run(message), done);
    };
    auto wait = [&](int ms) {
      for (int i = 0; i < ms; i += 100) {
        now += 100;
        r.camera.tick();
      }
    };
    auto state = [&] { return std::to_string(camera.level) + (camera.automatic ? " auto" : " manual"); };

    r.check("81 01 04 35 05 ff", "81 01 04 35 06 ff", done);
    expect("keeps the colours", state(), "21 manual");
    r.check("81 09 04 43 ff", "81 09 04 75 ff", "90 50 00 00 05 02 ff");
    r.check("81 01 04 43 00 00 0f 0f ff", "81 01 04 75 00 00 00 00 ff", done);
    r.check("81 01 04 43 00 00 00 00 ff", "81 01 04 75 00 00 01 00 ff", done);
    expect("coldest", state(), "31 manual");

    // every level is reached, whichever way the automatic wants to go
    for (int wanted : {0, 7, 8, 29, 31})
      for (int overshoot : {0, 1}) {
        camera.wanted = wanted;
        for (int level = 0; level <= 31; level++) {
          camera.overshoot = overshoot;
          set(255 - (level * 255 + 15) / 31);
          wait(2000);
          expect("level", state(), std::to_string(level) + " manual");
        }
      }

    // a moving slider sends one command, resting within a level none, and its value does not jump
    set(255);
    r.check("81 01 04 43 00 00 0f 06 ff", "81 01 04 75 00 00 00 00 ff", done);
    r.check("81 01 04 43 00 00 0f 05 ff", "", done);
    r.check("81 09 04 43 ff", "81 09 04 75 ff", "90 50 00 00 0f 05 ff");
    wait(2000);
    expect("odd", state(), "1 manual");
    r.check("81 01 04 43 00 00 0f 04 ff", "", done);
    r.check("81 09 04 43 ff", "81 09 04 75 ff", "90 50 00 00 0f 04 ff");
    r.check("81 01 04 03 03 ff", "81 01 04 75 00 00 00 01 ff", done);
    r.check("81 01 04 03 00 ff", "81 01 04 75 00 00 00 08 ff", done);

    // the camera cannot leave an even level: give up, but in manual mode
    r.bus.answers["81 09 04 75 ff"] = "90 50 00 00 00 04 ff";
    r.bus.model = [&](const std::string& f) { return f == "81 09 04 75 ff" ? "" : camera(f); };
    set(214);
    wait(3000);
    expect("gave up", state(), "4 manual");
    r.bus.sent.clear();
    wait(3000);
    expect("quiet", r.bus.sent, "");
    r.bus.model = std::ref(camera);

    // the user switches to automatic before the odd level is reached
    set(214);
    r.run("81 01 04 35 00 ff");
    wait(3000);
    expect("automatic stays", camera.automatic ? "auto" : "manual", "auto");
    set(206);
    wait(3000);
    expect("automatic stays with a new value", camera.automatic ? "auto" : "manual", "auto");

    // blue is shown as tint, which the camera does not have
    r.check("81 09 04 44 ff", "", "90 50 00 00 08 00 ff");
    r.check("81 01 04 44 00 00 02 0a ff", "", done);
    r.check("81 01 04 04 02 ff", "", done);
    set(17);
    r.check("81 09 04 44 ff", "", "90 50 00 00 02 0b ff");

    // one push: wait until the automatic has settled
    r.bus.model = nullptr;
    r.check("81 01 04 35 03 ff", "81 01 04 35 00 ff", done);
    r.check("81 01 04 10 05 ff", "81 01 04 35 00 ff", done);
    auto kept = [&](int ms) {
      r.bus.sent.clear();
      wait(ms);
      return r.bus.sent.find("81 01 04 35 06 ff") != std::string::npos ? "kept" : "measuring";
    };
    for (auto level : {"90 50 00 00 01 01 ff", "90 50 00 00 01 03 ff", "90 50 00 00 01 05 ff"}) {
      r.bus.answers["81 09 04 75 ff"] = level;
      expect("settling", kept(2000), "measuring");
    }
    expect("settled", kept(1500), "kept");
    r.run("81 01 04 35 03 ff");
    r.run("81 01 04 35 00 ff");
    expect("cancelled by automatic", kept(5000), "measuring");
  }

  { // iris: the automatic exposure must not start with a closed iris
    Rig r;
    r.check("81 09 04 4b ff", "", "90 50 00 00 01 09 ff");
    r.check("81 01 04 39 00 ff", "81 01 04 39 00 ff", done);
    r.check("81 01 04 4b 00 00 01 09 ff", "81 01 04 4b 01 00 03 02 ff", done);
    r.check("81 01 04 4b 00 00 00 05 ff", "81 01 04 4b 01 00 01 00 ff", done);
    r.check("81 09 04 4b ff", "", "90 50 00 00 00 05 ff");
    r.check("81 01 04 39 00 ff", "81 01 04 4b 01 00 03 02 ff | 81 01 04 39 00 ff", done);
    r.check("81 09 04 4b ff", "", "90 50 00 00 01 09 ff");

    // the same while the iris is still moving
    r.bus.answers["81 01 04 4b 01 00 01 00 ff"] = "";
    r.check("81 01 04 4b 00 00 00 05 ff", "81 01 04 4b 01 00 01 00 ff", done);
    r.check("81 01 04 39 00 ff", "", done);
    r.bus.spoken = true;
    r.bus.sent.clear();
    r.camera.tick();
    expect("open, then automatic", r.bus.sent, "81 01 04 4b 01 00 03 02 ff | 81 01 04 39 00 ff");
  }

  { // camera errors are passed on
    Rig r;
    r.bus.answers["81 01 04 07 22 ff"] = "90 60 41 ff";
    r.check("81 01 04 07 22 ff", "81 01 04 07 22 ff", "90 41 ff | 90 61 41 ff");
    r.bus.answers["81 01 04 4c 00 00 02 04 ff"] = "90 60 41 ff";
    r.check("81 01 04 4c 00 00 00 0d ff", "81 01 04 4c 00 00 02 04 ff", "90 41 ff | 90 61 41 ff");
    r.check("81 09 04 4c ff", "", "90 50 00 00 00 01 ff");
  }

  { // presets
    Rig r;
    r.check("81 01 04 3f 02 01 ff", "", "90 60 41 ff");
    r.bus.answers["81 09 06 12 ff"] = "90 50 01 02 03 04 05 06 07 08 ff";
    r.bus.answers["81 09 04 47 ff"] = "90 50 00 0b 04 05 ff";
    r.bus.answers["81 09 04 48 ff"] = "90 50 01 01 00 00 ff";
    r.check("81 01 04 3f 01 01 ff", "81 09 06 12 ff | 81 09 04 47 ff | 81 09 04 48 ff", done);
    r.check("81 01 04 3f 02 01 ff", "81 01 06 20 01 02 03 04 05 06 07 08 00 0b 04 05 01 01 00 00 ff", done);
  }

  { // the camera is deaf while it drives to a zoom target and must be left alone
    Rig r;
    expect("before", r.run("81 09 04 39 ff"), "90 50 02 ff");
    r.bus.connected = false;
    r.check("81 01 04 47 00 0b 04 05 ff", "81 01 04 47 00 0b 04 05 ff", done);
    for (int i = 0; i < 100; i++, now += 20) {
      r.check("81 09 04 39 ff", "", "90 50 02 ff");
      r.camera.tick();
    }
    // the stop replaces the start, the last preset position wins
    r.check("81 01 06 01 05 05 01 03 ff", "", done);
    r.check("81 01 04 38 03 ff", "", done);
    r.check("81 01 06 01 05 05 03 03 ff", "", done);
    r.check("81 01 04 47 00 00 00 00 ff", "", done);
    r.check("81 01 04 47 00 00 00 01 ff", "", done);
    r.check("81 01 04 3f 01 01 ff", "", "90 41 ff | 90 61 41 ff"); // positions are not known now

    r.bus.connected = true;
    r.bus.spoken    = true;
    r.bus.answers["81 01 04 47 00 00 00 01 ff"] = "";
    r.bus.sent.clear();
    r.camera.tick();
    expect("deferred", r.bus.sent, "81 01 04 38 03 ff | 81 01 06 01 05 05 03 03 ff | 81 01 04 47 00 00 00 01 ff");
    r.check("81 09 04 39 ff", "", "90 50 02 ff"); // moving again
    r.bus.spoken = true;
    r.check("81 09 04 39 ff", "81 09 04 39 ff", "90 50 02 ff");
  }

  { // unplugged during a movement
    Rig r;
    r.bus.connected = false;
    r.run("81 01 04 47 00 00 00 00 ff");
    now += 6000;
    for (int i = 0; i < 3; i++)
      expect("silent", r.run("81 09 04 39 ff"), "");
    expect("offline", r.camera.is_online() ? "yes" : "no", "no");
  }

  { // one push autofocus returns to manual, unless the operator chose a mode meanwhile
    Rig r;
    r.check("81 01 04 18 01 ff", "81 01 04 38 02 ff", done);
    r.bus.sent.clear();
    now += 1000;
    r.camera.tick();
    expect("too early", r.bus.sent, "");
    now += 1000;
    r.camera.tick();
    r.camera.tick();
    expect("manual again", r.bus.sent, "81 01 04 38 03 ff");
    r.run("81 01 04 18 01 ff");
    r.run("81 01 04 38 02 ff");
    r.bus.sent.clear();
    now += 5000;
    r.camera.tick();
    expect("cancelled", r.bus.sent, "");
  }

  { // unplugged and plugged in again
    Rig r;
    r.bus.connected = false;
    for (int i = 0; i < 3; i++)
      expect("silent", r.run("81 09 04 00 ff"), "");
    expect("offline", r.camera.is_online() ? "yes" : "no", "no");
    r.check("81 09 04 4c ff", "", ""); // cached values must not hide the failure
    r.bus.waited = 0;
    for (int i = 0; i < 100; i++, now += 100)
      r.run("81 09 04 00 ff");
    expect("bus kept free", r.bus.waited <= 5 * 80 ? "yes" : std::to_string(r.bus.waited), "yes");
    r.bus.connected = true;
    now += 2000;
    expect("back", r.run("81 09 04 00 ff"), "90 50 02 ff");
  }

  { // several empty ports: at most one probe per 500 ms, and every port gets its turn
    FakeBus bus;
    FakeStore store;
    bus.connected = false;
    auto clock    = [] { return now; };
    Camera cameras[]{{0, bus, store, clock}, {1, bus, store, clock}, {2, bus, store, clock}, {3, bus, store, clock}};
    auto poll     = [&] {
      for (auto& c : cameras)
        c.handle(bytes("81 09 04 00 ff"), [](const Bytes&) {});
    };
    uint32_t most = 0;
    for (int i = 0; i < 100; i++, now += 50) {
      bus.waited = 0;
      poll();
      most = std::max(most, bus.waited);
    }
    expect("one probe per round", std::to_string(most), "80");
    bus.connected = true;
    for (int i = 0; i < 100; i++, now += 50)
      poll();
    for (auto& c : cameras)
      expect("found", c.is_online() ? "yes" : "no", "yes");
  }

  printf("%d checks passed\n", checks);
}
