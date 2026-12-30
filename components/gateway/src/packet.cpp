#include <gateway/packet.hpp>

namespace gateway {

  constexpr size_t header_size = 8;

  std::optional<Packet> parse_packet(const uint8_t* data, size_t length) {
    if (length <= header_size)
      return std::nullopt;

    auto type             = PacketType(data[0] << 8 | data[1]);
    size_t payload_length = data[2] << 8 | data[3];
    uint32_t sequence     = uint32_t(data[4]) << 24 | data[5] << 16 | data[6] << 8 | data[7];

    if (type != PacketType::Command && type != PacketType::Inquiry && type != PacketType::Setting &&
        type != PacketType::Control)
      return std::nullopt;
    if (payload_length != length - header_size)
      return std::nullopt;

    return Packet{type, sequence, Bytes(data + header_size, data + length)};
  }

  Bytes build_packet(PacketType type, uint32_t sequence, const Bytes& payload) {
    auto t = uint16_t(type);
    Bytes packet{uint8_t(t >> 8),
                 uint8_t(t),
                 uint8_t(payload.size() >> 8),
                 uint8_t(payload.size()),
                 uint8_t(sequence >> 24),
                 uint8_t(sequence >> 16),
                 uint8_t(sequence >> 8),
                 uint8_t(sequence)};
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
  }

} // namespace gateway
