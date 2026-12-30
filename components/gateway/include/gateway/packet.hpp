#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace gateway {

  using Bytes = std::vector<uint8_t>;

  constexpr uint16_t udp_port = 52381;

  // Sony VISCA over IP: 8 byte header (type, length, sequence number; big endian), then the VISCA message
  enum class PacketType : uint16_t {
    Command      = 0x0100,
    Inquiry      = 0x0110,
    Reply        = 0x0111,
    Setting      = 0x0120,
    Control      = 0x0200,
    ControlReply = 0x0201,
  };

  struct Packet {
    PacketType type;
    uint32_t sequence;
    Bytes payload;
  };

  // only messages a controller may send are accepted
  std::optional<Packet> parse_packet(const uint8_t* data, size_t length);
  Bytes build_packet(PacketType type, uint32_t sequence, const Bytes& payload);

} // namespace gateway
