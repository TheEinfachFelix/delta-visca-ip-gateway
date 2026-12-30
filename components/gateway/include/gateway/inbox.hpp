#pragma once

#include <deque>
#include <gateway/packet.hpp>

namespace gateway {

  struct Message {
    PacketType type;
    Bytes payload;
    uint64_t peer;                   // sender, only compared
    std::vector<uint32_t> sequences; // several if messages were merged, each one expects the answers
    uint32_t arrived_at = 0;         // in milliseconds, it may have to wait before it is carried out
  };

  /**
   * Waiting messages of one camera. Controllers send faster than the serial line works, up to a message per picture while a
   * slider or joystick moves. So that no message is lost and the newest one takes effect quickly,
   *  - of several speed or position commands for the same thing only the last one is carried out,
   *  - equal inquiries are carried out once,
   *  - commands and inquiries take turns.
   */
  class Inbox {
   public:
    static constexpr size_t capacity = 128;

    // false if the message was dropped because too many are waiting
    bool push(Message message);

    std::optional<Message> pop();

    bool empty() const {
      return _messages.empty();
    }

   private:
    std::deque<Message> _messages;
    bool _inquiry_next = false;
  };

} // namespace gateway
