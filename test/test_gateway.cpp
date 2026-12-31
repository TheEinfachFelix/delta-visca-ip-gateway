// Host test of the gateway core. Run with test/run.sh
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <gateway/camera.hpp>
#include <gateway/inbox.hpp>
#include <map>
#include <random>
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
      auto modelled = model ? model(hex(frame)) : "";
      if (!modelled.empty() && modelled != "none") {
        auto answer = bytes(modelled.c_str());
        if (is_answer(answer, inquiry))
          return answer;
      }
      if (!modelled.empty()) {
        now += timeout;
        waited += timeout;
        return std::nullopt;
      }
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

// white balance as measured: only even levels can be set, the automatic moves by one level about every 450 ms
struct FakeWhiteBalance {
  int level = 21, wanted = 29;
  uint32_t steps = 0;
  int kept = -1; // the level just before going back to manual, may win over one set right after it
  uint32_t kept_at = 0;
  bool automatic = true;

  bool stuck       = false;

  void move() {
    if (stuck)
      return;
    level += level < wanted ? 1 : level > wanted ? -1 : 0;
  }
  std::string operator()(const std::string& frame) {
    for (now += 24; steps != now / 450; steps = now / 450)
      if (automatic)
        move();
    if (frame.starts_with("81 01 04 75")) {
      auto b = bytes(frame.c_str());
      if (kept >= 0 && now - kept_at < 100) {
        level = kept;
        return "90 50 ff";
      }
      level  = std::min(31, 2 * (b[6] << 4 | b[7]));
    } else if (frame == "81 01 04 35 00 ff") {
      automatic = true;
    } else if (frame == "81 01 04 35 06 ff") {
      if (automatic) {
        kept    = level;
        kept_at = now;
      }
      automatic = false;
    } else if (frame == "81 09 04 35 ff") {
      return automatic ? "90 50 00 ff" : "90 50 06 ff";
    } else if (frame == "81 09 04 75 ff") {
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
    for (int i = 0; i < 11; i++) // reads everything once
      camera.tick();
    bus.count = 0;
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
           "81 09 04 00 ff | 81 01 06 09 03 ff | 81 01 06 08 03 ff | 81 09 04 00 ff | 81 09 04 33 ff | 81 09 04 35 ff | "
           "81 09 04 38 ff | 81 09 04 39 ff | 81 09 04 47 ff | 81 09 04 48 ff | 81 09 04 61 ff | 81 09 04 66 ff | "
           "81 09 06 12 ff | 81 09 01 33 01 ff");
    // so everything has an answer even if the first thing the camera does is a movement
    r.bus.connected = false;
    r.run("81 01 04 47 00 00 00 00 ff");
    for (auto m : {"04 00", "04 33", "04 35", "04 38", "04 39", "04 43", "04 47", "04 48", "04 4b", "04 4c", "04 61", "04 66", "06 12", "7e 01 0a"})
      expect(m, r.run(("81 09 " + std::string(m) + " ff").c_str()).empty() ? "silent" : "answered", "answered");
    // and the answer is the state that was asked for, although the command has to wait
    r.check("81 01 04 39 00 ff", "", done);
    r.check("81 09 04 39 ff", "", "90 50 00 ff");
    for (std::string on : {"02", "03"}) {
      r.check(("81 01 7e 01 0a 00 " + on + " ff").c_str(), "", done);
      r.check("81 09 7e 01 0a ff", "", ("90 50 " + on + " ff").c_str());
    }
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
    r.check("81 09 04 35 ff", "81 09 04 35 ff", "90 50 20 ff");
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
    wait(1000);
    expect("coldest", state(), "31 manual");

    // every level is reached, whichever way the automatic wants to go
    for (int wanted : {0, 7, 8, 29, 31})
      for (int phase : {0, 150, 300}) {
        camera.wanted = wanted;
        for (int level = 0; level <= 31; level++) {
          now += uint32_t(phase);
          set(255 - (level * 255 + 15) / 31);
          wait(5000);
          expect("mode", r.run("81 09 04 35 ff"), "90 50 05 ff");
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

    // plus and minus move by a level, whether the controller takes over the value it reads ...
    wait(5000);
    for (int i = 0, red = 245, level = camera.level; i < 80; i++) {
      bool warmer = i >= 45; // reaches both ends and stays there
      level       = std::clamp(level + (warmer ? -1 : 1), 0, 31);
      set(std::clamp(red + (warmer ? 1 : -1), 0, 255));
      wait(i % 3 ? 300 : 5000); // also faster than the odd levels are reached
      expect("mode", r.run("81 09 04 35 ff"), "90 50 05 ff");
      auto b = bytes(r.run("81 09 04 43 ff").c_str());
      red    = b[4] << 4 | b[5];
      expect("red after a click", std::to_string(red), std::to_string(255 - (level * 255 + 15) / 31));
      if (i % 3 == 0)
        expect("click", state(), std::to_string(level) + " manual");
    }
    // ... or counts on because it does not read while clicking
    r.run("81 01 04 35 05 ff");
    r.run("81 09 04 43 ff");
    set(100);
    wait(5000);
    for (int i = 1, before = camera.level; i <= 8; i++) {
      set(100 + i);
      wait(i % 2 ? 300 : 5000);
      if (i % 2)
        continue;
      expect("click without reading", state(), std::to_string(before - i) + " manual");
    }
    set(108);
    wait(5000);
    expect("the same value again", state(), "11 manual");

    // dragging slowly from one end to the other must not run ahead
    r.run("81 01 04 35 05 ff");
    set(0);
    wait(1000);
    for (int red = 1; red <= 128; red++) {
      set(red);
      now += 16;
    }
    wait(5000);
    expect("dragged", state(), "15 manual");
    r.check("81 01 04 03 03 ff", "81 01 04 75 00 00 00 08 ff", done);
    r.check("81 01 04 03 02 ff", "81 01 04 75 00 00 00 07 ff", done);
    r.check("81 01 04 03 00 ff", "81 01 04 75 00 00 00 08 ff", done);

    // the camera cannot leave an even level: give up, but in manual mode
    camera.stuck = true;
    set(214);
    wait(15000);
    expect("gave up", state(), "4 manual");
    r.bus.sent.clear();
    wait(3000);
    expect("quiet", r.bus.sent, "");
    camera.stuck = false;

    // disturbed just when it shall go back to manual: must not stay in automatic
    int lost    = 0;
    r.bus.model = [&](const std::string& f) {
      return f == "81 01 04 35 06 ff" && lost > 0 && lost-- ? "none" : camera(f);
    };
    for (int count : {1, 2, 3, 4}) {
      set(0);
      set(140);
      lost = count;
      wait(12000);
      r.run("81 09 04 00 ff"); // finds the camera again if it was given up
      wait(12000);
      expect("disturbed", state(), "14 manual");
      set(132);
      lost = 0;
      wait(5000);
      lost = count;
      set(255);
      set(132);
      wait(12000);
      r.run("81 09 04 00 ff");
      wait(12000);
      expect("disturbed at an odd level", state(), "15 manual");
      lost = 0;
    }
    r.bus.model = std::ref(camera);

    // the user switches to automatic before the odd level is reached
    set(214);
    r.run("81 01 04 35 00 ff");
    wait(3000);
    expect("automatic stays", camera.automatic ? "auto" : "manual", "auto");
    set(206);
    wait(3000);
    expect("automatic stays with a new value", camera.automatic ? "auto" : "manual", "auto");

    // as recorded from Middle Control: it sets the mode again and again and counts on without taking over what it reads
    r.run("81 01 04 35 00 ff");
    r.run("81 01 04 35 20 ff");
    r.run("81 01 04 20 00 00 ff");
    wait(3000);
    for (int i = 1; i <= 31; i++) {
      if (i % 3 == 0) {
        expect("mode", r.run("81 09 04 35 ff"), "90 50 20 ff");
        r.run("81 09 04 20 ff");
      }
      if (i % 5 == 0)
        r.run("81 01 04 35 20 ff");
      char message[40];
      snprintf(message, sizeof(message), "81 01 04 20 %02x %02x ff", i >> 4, i & 15);
      r.run(message);
      wait(i % 7 ? 200 : 1000);
      expect("clicked", r.run("81 09 04 43 ff"), hex([&] {
               int red = 255 - ((31 - i) * 255 + 15) / 31;
               return Bytes{0x90, 0x50, 0, 0, uint8_t(red >> 4), uint8_t(red & 15), 0xFF};
             }()));
    }
    wait(3000);
    expect("warmest", state(), "0 manual");
    r.run("81 01 04 35 05 ff");
    expect("other mode", r.run("81 09 04 35 ff"), "90 50 05 ff");

    // clicks that had to wait and are carried out right after each other are still clicks, a dragged slider is not
    for (uint32_t gap : {150, 20}) {
      r.run("81 01 04 35 20 ff");
      r.run("81 01 04 20 00 00 ff");
      wait(3000);
      for (uint32_t i = 1; i <= 8; i++)
        r.camera.handle(Bytes{0x81, 0x01, 0x04, 0x20, 0, uint8_t(i), 0xFF}, [](const Bytes&) {}, now + i * gap);
      now += 8 * gap;
      wait(5000);
      expect("waited", state(), gap == 150 ? "23 manual" : "26 manual");
    }

    // the automatic has moved on since the level was read last
    r.run("81 01 04 35 05 ff");
    r.run("81 01 04 20 00 00 ff");
    wait(1000);
    camera.wanted = 20;
    r.run("81 01 04 35 00 ff");
    now += 5000;
    r.run("81 01 04 35 05 ff");
    r.run("81 01 04 20 00 00 ff");
    wait(1000);
    expect("after automatic", state(), "31 manual");

    // blue would be shown as tint, which the camera does not have
    for (auto* message : {"81 09 04 44 ff", "81 01 04 44 00 00 02 0a ff", "81 01 04 04 02 ff"})
      r.check(message, "", rejected);

    // colour temperature: the same levels, a click is a level, both ends are reached and the value follows
    r.run("81 01 04 35 20 ff");
    expect("manual", r.run("81 09 04 35 ff"), "90 50 20 ff");
    r.check("81 01 04 20 00 00 ff", "", done); // there already
    r.run("81 01 04 43 00 00 0f 0f ff");       // moved by the other control meanwhile
    wait(1000);
    expect("by red", state(), "0 manual");
    r.check("81 01 04 20 00 00 ff", "81 01 04 75 00 00 01 00 ff", done);
    wait(1000);
    r.check("81 09 04 20 ff", "81 09 04 75 ff", "90 50 00 00 ff");
    for (bool reads : {true, false})
      for (int i = 0, value = 0, level = 31; i < 70; i++) {
        bool warmer = i < 35;
        level       = std::clamp(level + (warmer ? -1 : 1), 0, 31);
        if (reads) {
          auto b = bytes(r.run("81 09 04 20 ff").c_str());
          value  = b[2] << 4 | b[3];
        }
        value = std::clamp(value + (warmer ? 1 : -1), 0, 55);
        char message[40];
        snprintf(message, sizeof(message), "81 01 04 20 %02x %02x ff", value >> 4, value & 15);
        expect("temperature", r.run(message), done);
        wait(5000);
        if (reads || i < 31)
          expect("temperature level", state(), std::to_string(level) + " manual");
        if (!reads && i == 31)
          break;
      }
    r.check("81 01 04 20 03 07 ff", "", done); // already the warmest
    expect("red follows", r.run("81 09 04 43 ff"), "90 50 00 00 0f 0f ff");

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

  { // whatever is set while the camera moves is what it reports, although the camera is silent and gets it later
    const char* settings[][3] = {
      {"04 33", "02", "03"}, {"04 35", "05", "00"}, {"04 35", "20", "00"}, {"04 38", "02", "03"}, {"04 39", "03", "00"},
      {"04 61", "02", "03"}, {"04 66", "02", "03"}, {"04 00", "02", "02"}};
    for (auto& [op, first, second] : settings) {
      Rig r;
      r.bus.connected = false;
      r.run("81 01 04 47 00 00 00 00 ff");
      for (std::string value : {first, second, first}) {
        r.check(("81 01 " + std::string(op) + " " + value + " ff").c_str(), "", done);
        r.check(("81 09 " + std::string(op) + " ff").c_str(), "", ("90 50 " + value + " ff").c_str());
      }
      r.bus.connected = true;
      r.bus.spoken    = true;
      r.bus.sent.clear();
      r.camera.tick();
      std::string raw = std::string(op) == "04 35" ? "06" : first; // the camera's own manual mode
      expect(std::string(op) + " carried out", r.bus.sent.find("81 01 " + std::string(op) + " " + raw + " ff") == std::string::npos ? "no" : "yes", "yes");
    }
  }

  { // a movement as the very first command after connecting
    FakeBus bus;
    FakeStore store;
    Camera camera(0, bus, store, [] { return now; });
    now += 5000;
    auto run = [&](const char* m) {
      std::string out;
      camera.handle(bytes(m), [&](const Bytes& b) { out = hex(b); });
      return out;
    };
    bus.answers["81 01 04 47 00 00 00 00 ff"] = "";
    run("81 01 04 47 00 00 00 00 ff");
    bus.connected = false;
    for (auto m : {"81 09 04 00 ff", "81 09 04 35 ff", "81 09 04 39 ff", "81 09 06 12 ff", "81 09 7e 01 0a ff"})
      expect(m, run(m).empty() ? "silent" : "answered", "answered");
  }

  { // tally can be read back
    Rig r;
    r.bus.answers["81 09 01 33 01 ff"] = "90 50 03 ff";
    r.check("81 09 7e 01 0a ff", "81 09 01 33 01 ff", "90 50 03 ff");
  }

  { // a disturbed command is sent again
    Rig r;
    int lost    = 1;
    r.bus.model = [&](const std::string&) { return lost > 0 && lost-- ? "none" : ""; };
    r.check("81 01 04 07 00 ff", "81 01 04 07 00 ff | 81 01 04 07 00 ff", done);
  }

  { // waiting messages
    Inbox inbox;
    uint32_t sequence = 0;
    auto push         = [&](const char* message, uint64_t peer = 1) {
      return inbox.push({PacketType::Command, bytes(message), peer, {++sequence}});
    };
    auto drain = [&] {
      std::string out;
      while (auto m = inbox.pop()) {
        out += (out.empty() ? "" : " | ") + hex(m->payload) + " #";
        for (auto s : m->sequences)
          out += std::to_string(s) + ",";
      }
      sequence = 0;
      return out;
    };
    // the stop overtakes the older speeds of the same movement, also with a zoom in between
    push("81 01 06 01 05 05 01 03 ff");
    push("81 01 04 07 22 ff");
    push("81 01 06 01 06 05 01 03 ff");
    push("81 01 06 01 03 03 03 03 ff");
    expect("stop", drain(), "81 01 06 01 03 03 03 03 ff #1,3,4, | 81 01 04 07 22 ff #2,");
    // but nothing it could belong to
    push("81 01 06 01 05 05 01 03 ff");
    push("81 01 06 04 ff");
    push("81 01 06 01 03 03 03 03 ff");
    expect("home", drain(), "81 01 06 01 05 05 01 03 ff #1, | 81 01 06 04 ff #2, | 81 01 06 01 03 03 03 03 ff #3,");
    push("81 01 04 47 00 00 01 00 ff");
    push("81 01 04 07 22 ff");
    push("81 01 04 47 00 00 02 00 ff");
    expect("zoom", drain(), "81 01 04 47 00 00 01 00 ff #1, | 81 01 04 07 22 ff #2, | 81 01 04 47 00 00 02 00 ff #3,");
    // every step of the white balance counts, different senders are kept apart
    push("81 01 04 43 00 00 00 01 ff");
    push("81 01 04 43 00 00 00 02 ff");
    push("81 01 04 4b 00 00 00 05 ff", 2);
    push("81 01 04 4b 00 00 00 06 ff", 1);
    expect("separate", drain(), "81 01 04 43 00 00 00 01 ff #1, | 81 01 04 43 00 00 00 02 ff #2, | "
                                "81 01 04 4b 00 00 00 05 ff #3, | 81 01 04 4b 00 00 00 06 ff #4,");
    // inquiries take turns with commands, equal ones are asked once
    push("81 09 04 47 ff");
    push("81 09 04 00 ff");
    push("81 01 04 35 00 ff");
    push("81 01 04 39 00 ff");
    push("81 09 04 47 ff");
    expect("turns", drain(), "81 01 04 35 00 ff #3, | 81 09 04 47 ff #1,5, | 81 01 04 39 00 ff #4, | 81 09 04 00 ff #2,");
    // overflow: inquiries give way, a stop does not get lost
    for (size_t i = 0; i < Inbox::capacity; i++)
      push("81 09 04 47 ff");
    expect("full", push("81 01 04 07 00 ff") ? "taken" : "dropped", "taken");
    expect("first", hex(inbox.pop()->payload), "81 01 04 07 00 ff");
    drain();
    for (size_t i = 0; i < Inbox::capacity; i++)
      push("81 01 04 35 00 ff");
    expect("full of commands", push("81 09 04 47 ff") ? "taken" : "dropped", "dropped");
    // broken messages are passed on, the camera rejects them
    for (auto* message : {"", "81", "81 01", "81 09", "81 01 ff"})
      push(message);
    drain();
  }

  // Random messages, serial errors and pauses: nothing may crash, no message gets two final answers,
  // commands to a working camera get one, and the camera must end up in the state that was asked for last.
  for (uint32_t seed = 1; seed <= 300; seed++) {
    std::mt19937 random(seed);
    auto pick = [&](int n) { return int(random() % uint32_t(n)); };
    Rig r;
    FakeWhiteBalance wb;
    int noise   = 0; // percent
    r.bus.model = [&](const std::string& frame) -> std::string {
      if (pick(100) < noise)
        return pick(2) ? "none" : pick(2) ? "90 60 02 ff" : "90 50 07 ff";
      return wb(frame);
    };
    const uint8_t groups[] = {0x04, 0x04, 0x04, 0x06, 0x7E, 0x00};
    const uint8_t ops[]    = {0x00, 0x03, 0x04, 0x07, 0x08, 0x10, 0x18, 0x33, 0x35, 0x35, 0x38, 0x39, 0x3F, 0x43,
                              0x43, 0x43, 0x44, 0x47, 0x48, 0x4B, 0x4C, 0x01, 0x02, 0x04, 0x05, 0x06, 0x12, 0x7E};
    const int lengths[]    = {0, 1, 1, 2, 4, 4, 4, 6, 10};
    for (int i = 0; i < 400; i++) {
      noise = i / 50 % 2 ? 20 : 0;
      Bytes m{0x81, uint8_t(pick(3) ? 0x01 : 0x09), groups[pick(6)], ops[pick(28)]};
      for (int n = lengths[pick(9)]; n > 0; n--)
        m.push_back(uint8_t(pick(4) ? pick(16) : pick(256)));
      m.push_back(0xFF);
      int finals = 0;
      r.camera.handle(m, [&](const Bytes& b) {
        if (b.size() < 3 || b[0] != 0x90 || b.back() != 0xFF)
          expect("answer to " + hex(m), hex(b), "a VISCA message");
        finals += b[1] >> 4 != 4;
      });
      if (finals > 1 || (finals == 0 && noise == 0 && m[1] == 0x01 && r.camera.is_online()))
        expect("seed " + std::to_string(seed) + ", answers to " + hex(m), std::to_string(finals), "1");
      if (pick(3) == 0)
        r.bus.spoken = true;
      now += uint32_t(pick(pick(10) ? 60 : 3000));
      r.camera.tick();
    }

    noise = 0;
    for (int i = 0; i < 300; i++) {
      now += 100;
      r.bus.spoken = true;
      r.camera.tick();
      if (i % 10 == 0)
        r.run("81 09 04 00 ff");
    }
    expect("online again", r.camera.is_online() ? "yes" : "no", "yes");
    r.run("81 01 04 35 05 ff");
    r.run("81 01 04 43 00 00 00 00 ff"); // the end of the scale is absolute
    r.run("81 01 04 43 00 00 0a 05 ff");
    for (int i = 0; i < 100; i++) {
      now += 100;
      r.camera.tick();
    }
    expect("seed " + std::to_string(seed) + ", final state", std::to_string(wb.level) + (wb.automatic ? " auto" : " manual"),
           "11 manual");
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
    r.check("81 01 04 3f 01 01 ff", "", done); // saved when it has arrived, before it moves on

    r.bus.connected = true;
    r.bus.spoken    = true;
    r.bus.answers["81 01 04 47 00 00 00 01 ff"] = "";
    r.bus.answers["81 09 06 12 ff"]             = "90 50 01 02 03 04 05 06 07 08 ff";
    r.bus.answers["81 09 04 47 ff"]             = "90 50 00 0b 04 05 ff";
    r.bus.answers["81 09 04 48 ff"]             = "90 50 01 01 00 00 ff";
    r.bus.sent.clear();
    r.camera.tick();
    expect("deferred", r.bus.sent, "81 09 06 12 ff | 81 09 04 47 ff | 81 09 04 48 ff | "
                                    "81 01 04 38 03 ff | 81 01 06 01 05 05 03 03 ff | 81 01 04 47 00 00 00 01 ff");
    expect("saved", std::to_string(r.store.data.count(1)), "1");
    r.check("81 09 04 39 ff", "", "90 50 02 ff"); // moving again
    r.bus.spoken = true;
    r.check("81 09 04 39 ff", "81 09 04 39 ff", "90 50 02 ff");
  }

  { // unplugged during a movement
    Rig r;
    r.bus.connected = false;
    r.run("81 01 04 47 00 00 00 00 ff");
    now += 6000;
    for (int i = 0; i < 3; i++) // single missing answers are bridged, but not a missing camera
      expect("bridged", r.run("81 09 04 39 ff"), i < 2 ? "90 50 02 ff" : "");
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
      expect("bridged", r.run("81 09 04 00 ff"), i < 2 ? "90 50 02 ff" : "");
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
