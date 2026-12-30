#include <algorithm>
#include <gateway/inbox.hpp>

namespace gateway {

  static bool is_inquiry(const Message& m) {
    return m.type != PacketType::Control && m.payload.size() > 1 && m.payload[1] == 0x09;
  }

  // the two bytes that name the command, 0 if there are none
  static uint16_t operation(const Message& m) {
    if (m.type == PacketType::Control || m.payload.size() < 5 || m.payload[1] != 0x01)
      return 0;
    return uint16_t(m.payload[2] << 8 | m.payload[3]);
  }

  // only the last one counts: pan/tilt, zoom and focus speed, zoom and focus position, iris, gain
  static bool is_replaceable(uint16_t op) {
    for (auto o : {0x0601, 0x0407, 0x0408, 0x0447, 0x0448, 0x044B, 0x044C})
      if (op == o)
        return true;
    return false;
  }

  // A later command may only overtake those that have nothing to do with it. Zoom and focus positions are missing here
  // because they belong together with the speed commands. The white balance is not replaceable, every step of it counts.
  static bool is_independent(uint16_t op) {
    for (auto o : {0x0601, 0x0407, 0x0408, 0x044B, 0x044C, 0x0443, 0x0420})
      if (op == o)
        return true;
    return false;
  }

  bool Inbox::push(Message message) {
    if (_messages.size() >= capacity) {
      // a controller repeats its inquiries, but not a stop
      auto oldest = std::find_if(_messages.begin(), _messages.end(), is_inquiry);
      if (oldest == _messages.end())
        return false;
      _messages.erase(oldest);
    }
    _messages.push_back(std::move(message));
    return true;
  }

  std::optional<Message> Inbox::pop() {
    if (_messages.empty()) {
      _inquiry_next = false;
      return std::nullopt;
    }

    auto inquiry = std::find_if(_messages.begin(), _messages.end(), is_inquiry);
    auto command = std::find_if_not(_messages.begin(), _messages.end(), is_inquiry);
    bool inquire = command == _messages.end() || (_inquiry_next && inquiry != _messages.end());
    _inquiry_next = !inquire;

    auto chosen  = inquire ? inquiry : command;
    auto message = std::move(*chosen);
    auto next    = _messages.erase(chosen);
    auto op      = operation(message);

    if (!inquire && !is_replaceable(op))
      return message;

    while (next != _messages.end()) {
      bool same = is_inquiry(*next) == inquire && next->peer == message.peer &&
                  (inquire ? next->payload == message.payload : operation(*next) == op);
      if (same) {
        message.payload = std::move(next->payload);
        message.sequences.insert(message.sequences.end(), next->sequences.begin(), next->sequences.end());
        next = _messages.erase(next);
        continue;
      }
      if (!inquire && !is_inquiry(*next) && (operation(*next) == op || !is_independent(op) || !is_independent(operation(*next))))
        break;
      ++next;
    }
    return message;
  }

} // namespace gateway
