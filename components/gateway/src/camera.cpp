#include <algorithm>
#include <cstdlib>
#include <gateway/camera.hpp>

namespace gateway {

  constexpr uint32_t answer_timeout   = 300;
  constexpr uint32_t movement_timeout = 100; // do not block the other ports until the target is reached
  constexpr uint32_t probe_timeout    = 80; // cameras answer after about 25 ms
  constexpr uint32_t probe_interval   = 2000;
  constexpr uint32_t probe_gap        = 500; // between two ports
  constexpr uint32_t moving_limit     = 6000; // the longest movement measured took 3.1 s
  constexpr uint32_t one_push_time    = 2000;
  constexpr uint32_t wb_rest          = 150; // slider not moved for this long
  constexpr uint32_t wb_step_limit    = 1200; // the automatic moves about every 500 ms
  constexpr uint32_t wb_max_tries     = 5;
  // the automatic white balance moves by two levels per second, up to 14 s in total
  constexpr uint32_t wb_poll_interval = 500;
  constexpr uint32_t wb_settled       = 2500;
  constexpr uint32_t wb_limit         = 20000;
  constexpr uint32_t max_misses       = 3;

  constexpr uint8_t max_speed = 0x0F; // the camera takes a single nibble

  constexpr uint8_t syntax_error   = 0x02;
  constexpr uint8_t not_executable = 0x41;

  struct Range {
    int32_t min, max;
  };

  // controller (as captured from Middle Control) and camera (Cisco manual, focus as in visca-esp)
  // Measured: 4096 is closed, black up to about 4114, 4146 is fully open. The manual only says 0 to 50. Values below
  // 4096 close the iris as well.
  constexpr Range iris_controller{0x05, 0x19}, iris_camera{4112, 4146};
  // The camera has neither colour temperature nor red and blue gain but 32 white balance levels from warm to cold. Middle
  // Control uses the colour temperature for them. Without it, it needs blue gain as well, which it shows as tint and the
  // camera does not have.
  constexpr Range wb_levels{0, 31};
  // A click on plus or minus changes the value by one. It shall change the colours, so it moves by a whole level. The same small
  // steps in quick succession come from dragging the slider.
  constexpr uint32_t wb_click_time  = 80;
  constexpr uint32_t wb_reads_after = 1500;
  constexpr Range gain_controller{0x01, 0x0D}, gain_camera{15, 36}; // measured, the manual says 12 to 21
  constexpr Range focus_controller{0x0000, 0xC000}, focus_camera{4096, 4672};

  static int32_t map(int32_t value, Range from, Range to) {
    value     = std::clamp(value, from.min, from.max);
    auto span = from.max - from.min;
    return to.min + ((value - from.min) * (to.max - to.min) + span / 2) / span;
  }

  static int32_t from_nibbles(const uint8_t* n) {
    return (n[0] & 0xF) << 12 | (n[1] & 0xF) << 8 | (n[2] & 0xF) << 4 | (n[3] & 0xF);
  }

  static void append_nibbles(Bytes& target, int32_t value) {
    for (int shift = 12; shift >= 0; shift -= 4)
      target.push_back(value >> shift & 0xF);
  }

  static bool starts_with(const Bytes& data, std::initializer_list<uint8_t> prefix) {
    return data.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), data.begin());
  }

  // messages (without address) that may only be answered when a target is reached
  static bool is_movement(const Bytes& body) {
    for (auto prefix : {std::initializer_list<uint8_t>{0x01, 0x04, 0x00}, {0x01, 0x04, 0x47}, {0x01, 0x04, 0x48}, {0x01, 0x04, 0x4B}, {0x01, 0x04, 0x66},
                        {0x01, 0x06, 0x02}, {0x01, 0x06, 0x05}, {0x01, 0x06, 0x20}})
      if (starts_with(body, prefix))
        return true;
    return false;
  }

  // answered by the camera itself
  static const Bytes supported[] = {
    {0x04, 0x00}, // power
    {0x04, 0x33}, // backlight
    {0x04, 0x35}, // white balance mode
    {0x04, 0x38}, // focus mode
    {0x04, 0x39}, // exposure mode
    {0x04, 0x47}, // zoom position
    {0x04, 0x48}, // focus position
    {0x04, 0x61}, // mirror
    {0x04, 0x66}, // flip
    {0x06, 0x12}, // pan/tilt position
    {0x7E, 0x01, 0x0A}, // tally, as call LED
  };

  static Bytes error(uint8_t code) {
    return {0x90, 0x60, code, 0xFF};
  }

  bool is_answer(const Bytes& frame, bool inquiry) {
    if (frame.size() < 3 || frame[0] != 0x90 || frame.back() != 0xFF)
      return false;
    if (frame[1] >> 4 == 6)
      return frame.size() == 4;
    return frame[1] >> 4 == 5 && (!inquiry || frame.size() > 3);
  }

  Camera::Camera(uint32_t port, Bus& bus, PresetStore& presets, Clock clock)
    : _port(port), _bus(bus), _presets(presets), _clock(std::move(clock)) {
  }

  bool Camera::is_online() const {
    return _online;
  }

  bool Camera::ensure_online() {
    if (_online)
      return true;
    // empty ports must not delay the others: one short probe now and then, never several in a row
    if ((_probed && _clock() - _last_probe < probe_interval) ||
        (_bus.last_probe && _clock() - *_bus.last_probe < probe_gap))
      return false;

    _probed     = true;
    auto answer = _bus.exchange(_port, {0x81, 0x09, 0x04, 0x00, 0xFF}, probe_timeout, true);
    _last_probe = _clock();
    if (!answer) {
      _bus.last_probe = _last_probe;
      return false;
    }

    _online = true;
    _misses = 0;
    // with IR camera control enabled every movement gets a speed ramp, IR output sends key codes
    send({0x01, 0x06, 0x09, 0x03});
    send({0x01, 0x06, 0x08, 0x03});
    _ir_rx    = 0x03;
    _wb_level     = -1;
    _red.received = _red.reported = _temperature.received = _temperature.reported = -1;
    _last_answers.clear();
    _preset_to_save.reset();
    _known_answers = 0;
    return _online;
  }

  void Camera::defer(const Bytes& body) {
    // only the latest of each kind counts, e.g. a stop replaces the start of the same movement
    std::erase_if(_deferred, [&](const Bytes& b) { return std::equal(b.begin(), b.begin() + 3, body.begin()); });
    _deferred.push_back(body);
  }

  void Camera::update_moving() {
    if (_moving && (_bus.has_spoken(_port) || _clock() - _moving_start >= moving_limit))
      _moving = false;

    if (!_moving && _online && _preset_to_save) {
      save_preset(*_preset_to_save);
      _preset_to_save.reset();
    }
    while (!_moving && !_deferred.empty()) {
      auto body = _deferred.front();
      _deferred.erase(_deferred.begin());
      if (_online)
        send(body, false, is_movement(body));
    }
  }

  std::optional<Bytes> Camera::send(const Bytes& body, bool inquiry, bool movement) {
    if (_moving) {
      if (inquiry)
        return std::nullopt;
      defer(body);
      return Bytes{0x90, 0x50, 0xFF};
    }

    Bytes frame{0x81};
    frame.insert(frame.end(), body.begin(), body.end());
    frame.push_back(0xFF);

    auto answer = _bus.exchange(_port, frame, movement ? movement_timeout : answer_timeout, inquiry);
    if (!answer && !inquiry && !movement) // a disturbed stop must not be lost, and all of these may be repeated
      answer = _bus.exchange(_port, frame, answer_timeout, inquiry);
    if (answer) {
      _misses = 0;
    } else if (movement) {
      _moving       = true;
      _moving_start = _clock();
      return Bytes{0x90, 0x50, 0xFF};
    } else if (++_misses >= max_misses) {
      _online     = false;
      _last_probe = _clock();
    }
    return answer;
  }

  void Camera::handle(const Bytes& message, const Reply& reply, uint32_t arrived_at) {
    _arrived_at = arrived_at;
    if (message.size() < 4 || message.size() > 16 || (message[0] & 0xF0) != 0x80 || message.back() != 0xFF)
      return;
    if (!ensure_online())
      return;
    update_moving();

    Bytes op(message.begin() + 2, message.end() - 1);
    if (message[1] == 0x09)
      inquiry(op, reply);
    else if (message[1] == 0x01)
      command(op, reply);
    else
      reply(error(syntax_error));
  }

  // Controllers need answers while the camera drives as well, so there must be one of each
  void Camera::read_next_answer() {
    const auto& op = supported[_known_answers++];
    if (!_last_answers.contains(op))
      inquiry(op, [](const Bytes&) {});
  }

  void Camera::tick() {
    update_moving();
    // one at a time, the other cameras share the line
    if (_online && !_moving && _known_answers < std::size(supported))
      read_next_answer();
    if (_one_push_wb && _online && !_moving && _clock() - _wb_poll >= wb_poll_interval) {
      _wb_poll    = _clock();
      auto before = _wb_level;
      bool known  = read_wb_level();
      if (_wb_level != before)
        _wb_change = _clock();
      if (known && (_clock() - _wb_change >= wb_settled || _clock() - _one_push_wb_start >= wb_limit)) {
        _one_push_wb = false;
        if (send({0x01, 0x04, 0x35, 0x06})) // keeps the current level
          _last_answers[{0x04, 0x35}] = {0x90, 0x50, _wb_manual_mode, 0xFF};
      }
    }
    if ((_wb_released || (_wb_refine && _clock() - _wb_target_start >= wb_rest)) && _online && !_moving)
      refine_wb();
    if (_one_push && _clock() - _one_push_start >= one_push_time) {
      _one_push = false;
      if (_online)
        send({0x01, 0x04, 0x38, 0x03});
    }
  }

  std::optional<Bytes> Camera::inquire(const Bytes& op) {
    Bytes body{0x09};
    body.insert(body.end(), op.begin(), op.end());
    return send(body, true);
  }

  void Camera::inquiry(const Bytes& op, const Reply& reply) {
    if (op == Bytes{0x04, 0x4B} || op == Bytes{0x04, 0x4C}) {
      Bytes answer{0x90, 0x50};
      append_nibbles(answer, op[1] == 0x4B ? _iris : _gain);
      answer.push_back(0xFF);
      return reply(answer);
    }
    if (op == Bytes{0x06, 0x08})
      return reply({0x90, 0x50, _ir_rx, 0xFF});
    if (op == Bytes{0x04, 0x43} || op == Bytes{0x04, 0x20}) { // red gain, colour temperature
      if (!read_wb_level() && !_online)
        return;
      bool red = op[1] == 0x43;
      Bytes answer{0x90, 0x50};
      append_nibbles(answer, read_wb_slider(red ? _red : _temperature));
      if (!red)
        answer.erase(answer.begin() + 2, answer.begin() + 4); // only two digits
      answer.push_back(0xFF);
      return reply(answer);
    }

    if (std::find(std::begin(supported), std::end(supported), op) == std::end(supported))
      return reply(error(syntax_error));

    auto answer = inquire(op[0] == 0x7E ? Bytes{0x01, 0x33, 0x01} : op); // the call LED answers like a tally
    if (!answer) {
      auto last = _last_answers.find(op);
      // also if the camera has missed a single inquiry. If it stays silent it is soon taken for offline
      if (_online && last != _last_answers.end())
        reply(last->second);
      return;
    }

    if (op == Bytes{0x04, 0x35} && answer->size() == 4 && ((*answer)[2] == 0x06 || _wb_released)) {
      (*answer)[2] = _wb_manual_mode;
    } else if (op == Bytes{0x04, 0x48} && answer->size() == 7) {
      auto focus = map(from_nibbles(&(*answer)[2]), focus_camera, focus_controller);
      answer->resize(2);
      append_nibbles(*answer, focus);
      answer->push_back(0xFF);
    }
    if ((*answer)[1] >> 4 == 5)
      _last_answers[op] = *answer;
    reply(*answer);
  }

  // The camera takes a table number and reports twice of it, so only even levels can be set (and 31, as table 16).
  std::optional<Bytes> Camera::send_wb_level(int level) {
    return send({0x01, 0x04, 0x75, 0x00, 0x00, uint8_t(level == wb_levels.max), uint8_t(level == wb_levels.max ? 0 : level / 2)});
  }

  std::optional<Bytes> Camera::set_wb_level(int level) {
    level = std::clamp(level, int(wb_levels.min), int(wb_levels.max));
    if (level == (_wb_refine ? _wb_target : _wb_level)) // e.g. the slider moved by less than a level
      return Bytes{0x90, 0x50, 0xFF};
    if (_wb_released && send({0x01, 0x04, 0x35, 0x06}))
      _wb_released = false;

    _wb_target       = level;
    _wb_target_start = _clock();
    _wb_tries        = 0;
    _wb_from_above   = false;
    auto answer      = send_wb_level(level);
    _wb_refine       = answer && (*answer)[1] >> 4 == 5;
    return answer;
  }

  void Camera::forget_wb() {
    _one_push_wb = _wb_refine = _wb_released = false;
    _wb_level    = -1; // the automatic changes it
    _red.received = _red.reported = _temperature.received = _temperature.reported = -1;
  }

  int Camera::wb_level() {
    if (!_wb_refine && _wb_level < 0)
      read_wb_level();
    return _wb_refine ? _wb_target : _wb_level < 0 ? 16 : _wb_level;
  }

  std::optional<Bytes> Camera::step_wb(int levels) {
    return set_wb_level(std::clamp(wb_level() + levels, int(wb_levels.min), int(wb_levels.max)));
  }

  static int32_t to_level(int value, int max) {
    return map(max - value, {0, max}, wb_levels);
  }

  // the value set last, unless the camera is at another level, e.g. by a click or its automatic
  int Camera::read_wb_slider(WbSlider& slider) {
    auto level = wb_level();
    if (to_level(slider.value, slider.max) != level)
      slider.value = slider.max - map(level, wb_levels, {0, slider.max});
    return slider.reported = slider.value;
  }

  /**
   * The controller counts on from the value it has read or, until it reads again, from the one it has sent. Our value can
   * differ from the latter because a click moves it by a whole level.
   */
  std::optional<Bytes> Camera::set_wb_slider(WbSlider& slider, int value) {
    value       = std::clamp(value, 0, slider.max);
    // Middle Control only takes over what it reads when it was not used for a moment
    bool counts_on = slider.received >= 0 && (slider.reported < 0 || _arrived_at - slider.received_at < wb_reads_after);
    auto last      = counts_on ? slider.received : slider.reported;
    auto other     = counts_on ? slider.reported : slider.received;
    auto change    = last < 0 ? 0 : value - last;
    if (std::abs(change) != 1 && other >= 0 && std::abs(value - other) == 1)
      change = value - other;
    bool click   = std::abs(change) == 1 && _arrived_at - slider.received_at >= wb_click_time;
    bool repeats = slider.reported < 0 && value == slider.received;

    slider.received    = value;
    slider.received_at = _arrived_at;
    auto& unused       = &slider == &_red ? _temperature : _red;
    unused.received = unused.reported = -1; // its last value is not the current one any more
    if (repeats)
      return Bytes{0x90, 0x50, 0xFF};

    if (value != 0 && value != slider.max && change != 0 && std::abs(change) <= slider.small_step) {
      if (click) {
        slider.reported = -1;
        return step_wb(-change); // a higher value is warmer
      }
      value = std::clamp(read_wb_slider(slider) + change, 0, slider.max);
    }
    slider.reported = -1;
    slider.value    = value;
    return set_wb_level(to_level(value, slider.max));
  }

  // in automatic mode this is the level the camera has chosen
  bool Camera::read_wb_level() {
    auto answer = inquire({0x04, 0x75});
    if (!answer || answer->size() != 7)
      return false;
    _wb_level = from_nibbles(&(*answer)[2]);
    return true;
  }

  /**
   * Makes sure that the level is reached. Even ones only have to be checked: shortly after the change to manual the camera
   * may return to the level it had before. Odd ones cannot be set: the automatic moves by single levels, about two per
   * second, and going back to manual keeps where it is. Which way it moves depends on the picture, so this starts from the
   * level below or above. Called until it is done, usually for less than half a second.
   */
  void Camera::refine_wb() {
    auto start = _wb_from_above ? _wb_target + 1 : _wb_target - 1;

    bool settable = _wb_target % 2 == 0 || _wb_target == wb_levels.max;

    if (!_wb_released) {
      auto mode = inquire({0x04, 0x35});
      if (!mode || (*mode)[1] >> 4 != 5)
        return;
      if ((*mode)[2] != 0x06) { // the user has chosen automatic
        _wb_refine = false;
        return;
      }
      if (settable) {
        if (!read_wb_level())
          return;
        _wb_refine       = _wb_level != _wb_target && ++_wb_tries < wb_max_tries;
        _wb_target_start = _clock();
        if (_wb_refine)
          send_wb_level(_wb_target);
        return;
      }
      send_wb_level(start);
      _wb_released       = true;
      _wb_released_start = _clock();
      send({0x01, 0x04, 0x35, 0x00});
      return;
    }

    bool waited = _clock() - _wb_released_start >= wb_step_limit;
    if (_wb_refine && !settable && !waited && (!read_wb_level() || _wb_level == start))
      return;
    if (!send({0x01, 0x04, 0x35, 0x06})) // must not stay in automatic, try again
      return;
    _wb_released     = false;
    _wb_target_start = _clock(); // the next try has to wait, see above

    if (!_wb_refine || settable) { // a new level was chosen meanwhile
      send_wb_level(_wb_target);
      return;
    }
    if (!read_wb_level() || _wb_level == _wb_target) {
      _wb_refine = _wb_level != _wb_target;
    } else if (++_wb_tries >= wb_max_tries) {
      _wb_target--; // the level below can be set
      _wb_tries = 0;
    } else if (_wb_from_above ? _wb_level >= start : _wb_level <= start) {
      _wb_from_above = !_wb_from_above;
    }
  }

  // handles everything about manual white balance, returns false if op is something else
  bool Camera::white_balance(const Bytes& op, const Reply& reply) {
    bool manual   = op == Bytes{0x04, 0x35, 0x05} || op == Bytes{0x04, 0x35, 0x20}; // red and blue, colour temperature
    bool one_push = op == Bytes{0x04, 0x35, 0x03} || op == Bytes{0x04, 0x10, 0x05};
    bool gain     = op.size() == 6 && starts_with(op, {0x04, 0x43});
    bool step     = op.size() == 3 && starts_with(op, {0x04, 0x03}) && op[2] <= 0x03 && op[2] != 0x01;
    bool kelvin   = op.size() == 4 && starts_with(op, {0x04, 0x20});
    if (!manual && !one_push && !gain && !step && !kelvin)
      return false;

    reply({0x90, 0x41, 0xFF});
    std::optional<Bytes> answer;
    if (manual)
      _wb_manual_mode = op[2];
    if (one_push || step)
      _red.received = _red.reported = _temperature.received = _temperature.reported = -1;
    _one_push_wb = one_push;
    if (one_push) {
      // tick() keeps what the automatic has found once it has settled
      _one_push_wb_start = _wb_change = _wb_poll = _clock();
      _wb_refine = _wb_released = false;
      answer = send({0x01, 0x04, 0x35, 0x00});
    } else if (manual) {
      if (!_wb_refine)
        _wb_level = -1; // may be from before the automatic
      // keeps the current level. While an odd one is being reached it is manual already
      answer = _wb_refine || _wb_released ? Bytes{0x90, 0x50, 0xFF} : send({0x01, 0x04, 0x35, 0x06});
    } else {
      answer = gain     ? set_wb_slider(_red, from_nibbles(&op[2]))
               : kelvin ? set_wb_slider(_temperature, (op[2] & 0xF) << 4 | (op[3] & 0xF))
               : op[2] == 0x00 ? step_wb(16 - wb_level())
                               : step_wb(op[2] == 0x02 ? -1 : 1);
    }
    bool ok = answer && (*answer)[1] >> 4 == 5;
    if (ok && (manual || one_push)) // for inquiries while the camera moves
      _last_answers[{0x04, 0x35}] = {0x90, 0x50, manual ? _wb_manual_mode : uint8_t(0x00), 0xFF};
    reply(ok ? Bytes{0x90, 0x51, 0xFF} : Bytes{0x90, 0x61, not_executable, 0xFF});
    return true;
  }

  bool Camera::save_preset(uint8_t index) {
    auto pan_tilt = inquire({0x06, 0x12});
    auto zoom     = inquire({0x04, 0x47});
    auto focus    = inquire({0x04, 0x48});
    if (!pan_tilt || !zoom || !focus || pan_tilt->size() != 11 || zoom->size() != 7 || focus->size() != 7)
      return false;

    Preset preset;
    auto end = std::copy_n(pan_tilt->begin() + 2, 8, preset.begin());
    end      = std::copy_n(zoom->begin() + 2, 4, end);
    std::copy_n(focus->begin() + 2, 4, end);
    return _presets.save(_port, index, preset);
  }

  void Camera::command(const Bytes& op, const Reply& reply) {
    const Bytes ack{0x90, 0x41, 0xFF}, completion{0x90, 0x51, 0xFF}, failed{0x90, 0x61, not_executable, 0xFF};

    if (op == Bytes{0x00, 0x01}) // IF_Clear, there is no command buffer to clear
      return reply({0x90, 0x50, 0xFF});

    if (white_balance(op, reply))
      return;
    if (op == Bytes{0x04, 0x35, 0x00})
      forget_wb();

    Bytes body{0x01};
    const auto old_iris = _iris, old_gain = _gain;

    auto last   = op.back();
    bool on_off = op.size() == 3 && (last == 0x02 || last == 0x03);

    if (on_off && (starts_with(op, {0x04, 0x00}) || starts_with(op, {0x04, 0x33}) || starts_with(op, {0x04, 0x38}) ||
                   starts_with(op, {0x04, 0x61}) || starts_with(op, {0x04, 0x66}))) {
      if (op[1] == 0x38)
        _one_push = false;
      body.insert(body.end(), op.begin(), op.end());
    } else if (on_off && starts_with(op, {0x06, 0x08})) {
      // for Sony this is the IR receiver, but for Cisco the output of IR key codes on the serial line
      _ir_rx = last;
      body.insert(body.end(), {0x06, 0x09, last});
    } else if (op == Bytes{0x04, 0x39, 0x00} || op == Bytes{0x04, 0x39, 0x03} || op == Bytes{0x04, 0x35, 0x00}) {
      body.insert(body.end(), op.begin(), op.end());
    } else if (op.size() == 3 && (starts_with(op, {0x04, 0x07}) || starts_with(op, {0x04, 0x08})) &&
               (last == 0x00 || last >> 4 == 2 || last >> 4 == 3)) {
      body.insert(body.end(), op.begin(), op.end());
    } else if (op == Bytes{0x04, 0x18, 0x01}) {
      _one_push       = true;
      _one_push_start = _clock();
      body.insert(body.end(), {0x04, 0x38, 0x02});
    } else if (op.size() == 6 && (starts_with(op, {0x04, 0x47}) || starts_with(op, {0x04, 0x48}))) {
      auto position = from_nibbles(&op[2]);
      body.insert(body.end(), op.begin(), op.begin() + 2);
      append_nibbles(body, op[1] == 0x48 ? map(position, focus_controller, focus_camera) : position);
    } else if (op.size() == 6 && starts_with(op, {0x04, 0x4B})) {
      _iris = std::clamp(from_nibbles(&op[2]), iris_controller.min, iris_controller.max);
      body.insert(body.end(), op.begin(), op.begin() + 2);
      append_nibbles(body, map(_iris, iris_controller, iris_camera));
    } else if (op.size() == 6 && starts_with(op, {0x04, 0x4C})) {
      _gain = std::clamp(from_nibbles(&op[2]), gain_controller.min, gain_controller.max);
      body.insert(body.end(), op.begin(), op.begin() + 2);
      append_nibbles(body, map(_gain, gain_controller, gain_camera));
    } else if ((op.size() == 6 && starts_with(op, {0x06, 0x01})) || (op.size() == 12 && starts_with(op, {0x06, 0x02}))) {
      body.insert(body.end(), op.begin(), op.end());
      body[3] = std::clamp<uint8_t>(body[3], 1, max_speed);
      body[4] = std::clamp<uint8_t>(body[4], 1, max_speed);
    } else if (op == Bytes{0x06, 0x04} || op == Bytes{0x06, 0x05}) {
      body.insert(body.end(), {0x06, 0x05});
    } else if (op.size() == 5 && starts_with(op, {0x7E, 0x01, 0x0A, 0x00}) &&
               (last == 0x02 || last == 0x03)) {
      body.insert(body.end(), {0x33, 0x01, uint8_t(last == 0x02)}); // red tally -> call LED
    } else if (op.size() == 4 && starts_with(op, {0x04, 0x3F}) && (op[2] == 0x01 || op[2] == 0x02) && last < 0x80) {
      if (op[2] == 0x01) {
        reply(ack);
        if (_moving) {
          _preset_to_save = last;
          return reply(completion);
        }
        return reply(save_preset(last) ? completion : failed);
      }
      auto preset = _presets.load(_port, last);
      if (!preset)
        return reply(error(not_executable));
      body.insert(body.end(), {0x06, 0x20});
      body.insert(body.end(), preset->begin(), preset->end());
    } else {
      return reply(error(syntax_error));
    }

    // the camera sends no ACK, but Sony controllers expect one
    reply(ack);

    // it may be silent from now on, only happens right after connecting
    const bool opens_iris = op == Bytes{0x04, 0x39, 0x00} && _iris != iris_controller.max;
    while ((is_movement(body) || opens_iris) && _online && !_moving && _known_answers < std::size(supported))
      read_next_answer();

    if (opens_iris) {
      // the automatic exposure never moves the iris, a closed one would stay closed
      _iris = iris_controller.max;
      Bytes open{0x01, 0x04, 0x4B};
      append_nibbles(open, iris_camera.max);
      send(open, false, true);
    }
    auto answer = send(body, false, is_movement(body));
    if (!answer || (*answer)[1] >> 4 == 6) { // e.g. gain while the exposure is automatic
      _iris = old_iris;
      _gain = old_gain;
    }
    if (!answer)
      return reply(failed);
    // it may be deferred until a movement has ended
    Bytes inquiry_op = op[0] == 0x7E ? Bytes{0x7E, 0x01, 0x0A} : Bytes{op[0], op[1]};
    if ((*answer)[1] >> 4 == 5 && (op.size() == 3 || op[0] == 0x7E) && _last_answers.contains(inquiry_op))
      _last_answers[inquiry_op] = {0x90, 0x50, last, 0xFF};
    if ((*answer)[1] >> 4 == 6)
      return reply({0x90, 0x61, (*answer)[2], 0xFF});
    reply(completion);
  }

} // namespace gateway
