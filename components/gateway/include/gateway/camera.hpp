#pragma once

#include <array>
#include <functional>
#include <gateway/packet.hpp>
#include <map>

namespace gateway {

  // serial side: sends one frame to the camera on a port and waits for its answer
  class Bus {
   public:
    virtual ~Bus() = default;

    /**
     * @param frame complete VISCA message including address byte and terminator
     * @param inquiry skip answers without data, e.g. the late completion of an earlier movement
     * @return complete answer or nullopt on timeout
     */
    virtual std::optional<Bytes> exchange(uint32_t port, const Bytes& frame, uint32_t timeout_ms, bool inquiry) = 0;

    // true if the camera on this port has sent anything since the last exchange with it began
    virtual bool has_spoken(uint32_t port) = 0;

    // when any port was last searched for a camera, see Camera::ensure_online
    std::optional<uint32_t> last_probe;
  };

  // true if a received frame is the answer to the message just sent (not an ACK or an IR key code)
  bool is_answer(const Bytes& frame, bool inquiry);

  // pan, tilt, zoom and focus, each as the four nibbles the camera reports
  using Preset = std::array<uint8_t, 16>;

  class PresetStore {
   public:
    virtual ~PresetStore()                                                       = default;
    virtual std::optional<Preset> load(uint32_t port, uint8_t index)             = 0;
    virtual bool save(uint32_t port, uint8_t index, const Preset& preset)        = 0;
  };

  /**
   * Makes one Cisco/Tandberg PrecisionHD camera look like a Sony VISCA over IP camera.
   * The mapping is described in docs/befehle.md. Not thread safe.
   */
  class Camera {
   public:
    using Clock = std::function<uint32_t()>; // milliseconds, may wrap
    using Reply = std::function<void(const Bytes&)>;

    Camera(uint32_t port, Bus& bus, PresetStore& presets, Clock clock);

    // answers nothing while the camera is not reachable, so the controller sees it as offline
    void handle(const Bytes& message, const Reply& reply) {
      handle(message, reply, _clock());
    }

    // arrived_at: time of the clock when the message came in, which can be a while ago
    void handle(const Bytes& message, const Reply& reply, uint32_t arrived_at);

    // call regularly: sends deferred commands and ends a running one push autofocus or white balance
    void tick();

    bool is_online() const;

   private:
    const uint32_t _port;
    Bus& _bus;
    PresetStore& _presets;
    Clock _clock;

    bool _online         = false;
    bool _probed         = false;
    uint32_t _last_probe = 0;
    uint32_t _misses     = 0;

    // While the camera drives zoom or home to a target it ignores everything, and anything sent to it
    // prolongs that. So it is left alone until it reports completion.
    bool _moving           = false;
    uint32_t _moving_start = 0;
    std::vector<Bytes> _deferred;         // commands received meanwhile
    std::map<Bytes, Bytes> _last_answers; // inquiry -> answer, used meanwhile
    size_t _known_answers = 0;
    std::optional<uint8_t> _preset_to_save; // as soon as the position is known

    bool _one_push           = false;
    uint32_t _one_push_start = 0;

    bool _one_push_wb           = false;
    uint32_t _one_push_wb_start = 0;
    uint32_t _wb_change         = 0; // when the automatic last moved on
    uint32_t _wb_poll           = 0;
    int _wb_level               = -1; // last level read from the camera, 0 (warm) to 31 (cold)

    // a control for the white balance, from cold (0) to warm
    struct WbSlider {
      const int max;
      const int small_step; // larger changes are absolute
      int value            = max / 2; // it is finer than the levels
      int received         = -1;      // as last sent by the controller
      int reported         = -1;      // as read by the controller since then
      uint32_t received_at = 0;
    };
    uint8_t _wb_manual_mode = 0x20; // as set by the controller: 0x20 colour temperature, 0x05 red and blue
    uint32_t _arrived_at = 0; // of the current message
    WbSlider _red{255, 8};
    WbSlider _temperature{55, 2}; // 2500 K to 8000 K in steps of 100 K, as with other cameras

    // Odd levels cannot be set, see refine_wb(). This is done once the slider rests.
    bool _wb_refine           = false;
    bool _wb_released         = false; // automatic is on only to reach the odd level
    bool _wb_from_above       = false;
    int _wb_target            = 0;
    uint32_t _wb_tries        = 0;
    uint32_t _wb_target_start = 0;
    uint32_t _wb_released_start = 0;

    // the camera has no inquiry for these, so the last value set is reported (controller scale)
    uint8_t _iris  = 0x19; // open after power-up
    uint8_t _gain  = 0x01;
    uint8_t _ir_rx = 0x03;

    bool ensure_online();
    void update_moving();
    void defer(const Bytes& body);
    std::optional<Bytes> send(const Bytes& body, bool inquiry = false, bool movement = false);

    std::optional<Bytes> inquire(const Bytes& body);
    void inquiry(const Bytes& op, const Reply& reply);
    void read_next_answer();
    void command(const Bytes& op, const Reply& reply);
    bool save_preset(uint8_t index);
    bool white_balance(const Bytes& op, const Reply& reply);
    void forget_wb();
    int wb_level();
    int read_wb_slider(WbSlider& slider);
    std::optional<Bytes> set_wb_slider(WbSlider& slider, int value);
    std::optional<Bytes> step_wb(int levels);
    std::optional<Bytes> set_wb_level(int level);
    std::optional<Bytes> send_wb_level(int level);
    bool read_wb_level();
    void refine_wb();
  };

} // namespace gateway
