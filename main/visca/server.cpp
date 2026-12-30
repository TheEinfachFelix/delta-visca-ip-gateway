#include "server.hpp"

#include <algorithm>
#include <dcfg/dcfg.hpp>
#include <debug/logger.hpp>
#include <dlib/string.hpp>
#include <esp_netif.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <memory>

#include "ip_block.hpp"

namespace visca {

  Logger server_logger("visca:ip", TerminalColor::ForestGreen, 3);

  constexpr const char* k_base    = "visca:ip:base"; // address of camera port 1, the others follow
  constexpr const char* k_netmask = "visca:ip:mask";

  class NvsPresets : public gateway::PresetStore {
    static std::string key(u32 port, u8 index) {
      return strings::printf("visca:p%u:%u", unsigned(port), unsigned(index));
    }

   public:
    std::optional<gateway::Preset> load(uint32_t port, uint8_t index) final {
      gateway::Preset preset;
      if (dcfg::_get_handle()->get_blob(key(port, index).c_str(), preset.data(), preset.size()) != ESP_OK)
        return std::nullopt;
      return preset;
    }

    bool save(uint32_t port, uint8_t index, const gateway::Preset& preset) final {
      auto handle = dcfg::_get_handle();
      return handle->set_blob(key(port, index).c_str(), preset.data(), preset.size()) == ESP_OK &&
             handle->commit() == ESP_OK;
    }
  };

  struct Port {
    int socket = -1;
    std::unique_ptr<gateway::Camera> camera;
    bool online = false;
  };

  struct Server {
    gateway::Bus& bus;
    ServerHooks hooks;
    NvsPresets presets{};
    Port ports[port_count]{};
    u32 active = 0; // number of ports with an address

    void run();
    bool open(u32 port, esp_ip4_addr_t address);
    void setup_network();
    void serve(u32 port);
  };

  bool Server::open(u32 port, esp_ip4_addr_t address) {
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
      return false;

    sockaddr_in local     = {};
    local.sin_family      = AF_INET;
    local.sin_port        = htons(gateway::udp_port);
    local.sin_addr.s_addr = address.addr;
    if (bind(fd, (sockaddr*) &local, sizeof(local)) != 0) {
      close(fd);
      return false;
    }

    ports[port].socket = fd;
    ports[port].camera = std::make_unique<gateway::Camera>(port, bus, presets, [] {
      return uint32_t(esp_timer_get_time() / 1000);
    });
    server_logger.printfln("camera %u: " IPSTR ":%u", unsigned(port + 1), IP2STR(&address), gateway::udp_port);
    return true;
  }

  void Server::setup_network() {
    esp_netif_t* eth = nullptr;
    while ((eth = esp_netif_get_handle_from_ifkey("ETH_DEF")) == nullptr || !esp_netif_is_netif_up(eth))
      vTaskDelay(pdMS_TO_TICKS(100));

    esp_ip4_addr_t base = {}, netmask = {};
    auto base_text = dcfg::get_value<std::string>(k_base);
    auto mask_text = dcfg::get_value<std::string>(k_netmask).value_or("255.255.255.0");

    if (base_text && esp_netif_str_to_ip4(base_text->c_str(), &base) == ESP_OK &&
        esp_netif_str_to_ip4(mask_text.c_str(), &netmask) == ESP_OK) {
      esp_ip4_addr_t addresses[port_count];
      for (u32 i = 0; i < port_count; i++)
        addresses[i].addr = htonl(ntohl(base.addr) + i);

      auto err = add_addresses(eth, addresses, port_count, netmask);
      server_logger.printfln("add addresses: %s", strings::cce(err).c_str());
      if (err == ESP_OK)
        for (u32 i = 0; i < port_count; i++)
          if (open(i, addresses[i]))
            active++;
      return;
    }

    server_logger.printfln("%s is not set, only camera 1 is available (DHCP address)", k_base);
    esp_netif_ip_info_t info = {};
    while (esp_netif_get_ip_info(eth, &info) != ESP_OK || info.ip.addr == 0)
      vTaskDelay(pdMS_TO_TICKS(100));
    if (open(0, info.ip))
      active = 1;
  }

  void Server::serve(u32 index) {
    auto& port = ports[index];
    u8 buffer[64];
    sockaddr_in peer    = {};
    socklen_t peer_size = sizeof(peer);

    int length = recvfrom(port.socket, buffer, sizeof(buffer), MSG_DONTWAIT, (sockaddr*) &peer, &peer_size);
    if (length <= 0)
      return;
    auto packet = gateway::parse_packet(buffer, length);
    if (!packet)
      return;

    auto send = [&](gateway::PacketType type, const gateway::Bytes& payload) {
      auto answer = gateway::build_packet(type, packet->sequence, payload);
      sendto(port.socket, answer.data(), answer.size(), 0, (sockaddr*) &peer, peer_size);
    };

    if (packet->type == gateway::PacketType::Control) {
      if (packet->payload == gateway::Bytes{0x01}) // reset sequence number
        send(gateway::PacketType::ControlReply, {0x01});
      return;
    }
    port.camera->handle(packet->payload, [&](const gateway::Bytes& b) { send(gateway::PacketType::Reply, b); });
  }

  void Server::run() {
    setup_network();
    hooks.on_ready(active > 0);

    while (active > 0) {
      fd_set readable;
      FD_ZERO(&readable);
      int highest = -1;
      for (auto& port : ports) {
        if (port.socket < 0)
          continue;
        FD_SET(port.socket, &readable);
        highest = std::max(highest, port.socket);
      }

      timeval timeout{.tv_sec = 0, .tv_usec = 100000};
      int ready = select(highest + 1, &readable, nullptr, nullptr, &timeout);

      // one message per port and round, so a busy port cannot starve the others
      for (u32 i = 0; i < port_count; i++) {
        auto& port = ports[i];
        if (port.socket < 0)
          continue;
        if (ready > 0 && FD_ISSET(port.socket, &readable))
          serve(i);
        port.camera->tick();
        if (port.camera->is_online() != port.online) {
          port.online = port.camera->is_online();
          server_logger.printfln("camera %u %s", unsigned(i + 1), port.online ? "connected" : "lost");
          hooks.on_camera(i, port.online);
        }
      }
    }
    vTaskDelete(nullptr);
  }

  void start_server(gateway::Bus& bus, ServerHooks hooks) {
    auto* server = new Server{.bus = bus, .hooks = std::move(hooks)};
    xTaskCreate([](void* s) { ((Server*) s)->run(); }, "visca:ip", 8192, server, 10, nullptr);
  }

} // namespace visca
