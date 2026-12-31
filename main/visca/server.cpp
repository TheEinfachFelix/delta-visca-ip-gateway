#include "server.hpp"

#include <algorithm>
#include <dcfg/dcfg.hpp>
#include <debug/logger.hpp>
#include <dlib/string.hpp>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <gateway/inbox.hpp>
#include <lwip/sockets.h>
#include <memory>
#include <mutex>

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
    gateway::Inbox inbox;
    bool online = false;
  };

  struct Server {
    gateway::Bus& bus;
    ServerHooks hooks;
    NvsPresets presets{};
    Port ports[port_count]{};
    u32 active = 0; // number of ports with an address
    std::mutex inbox_lock{};
    TaskHandle_t worker = nullptr; // talks to the cameras

    void run();
    void run_receiver();
    bool open(u32 port, esp_ip4_addr_t address);
    void setup_network();
    void receive(Port& port);
    void serve(Port& port);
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

  /**
   * Runs in a task of its own because an exchange with a camera takes up to 0.3 s. Meanwhile lwIP would only keep a few
   * messages, and the time of arrival, which tells clicks from dragging, would be wrong.
   */
  void Server::run_receiver() {
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));
    while (true) {
      esp_task_wdt_reset();

      fd_set readable;
      FD_ZERO(&readable);
      int highest = -1;
      for (auto& port : ports) {
        if (port.socket < 0)
          continue;
        FD_SET(port.socket, &readable);
        highest = std::max(highest, port.socket);
      }

      timeval timeout{.tv_sec = 1, .tv_usec = 0};
      int ready = select(highest + 1, &readable, nullptr, nullptr, &timeout);
      if (ready < 0)
        vTaskDelay(pdMS_TO_TICKS(10));
      if (ready <= 0)
        continue;
      for (auto& port : ports)
        if (port.socket >= 0 && FD_ISSET(port.socket, &readable))
          receive(port);
      xTaskNotifyGive(worker);
    }
  }

  // takes all waiting messages
  void Server::receive(Port& port) {
    u8 buffer[64];
    sockaddr_in peer    = {};
    socklen_t peer_size = sizeof(peer);

    // limited, so that a flood of messages cannot stop the gateway
    for (size_t i = 0; i < gateway::Inbox::capacity; i++) {
      peer_size  = sizeof(peer);
      int length = recvfrom(port.socket, buffer, sizeof(buffer), MSG_DONTWAIT, (sockaddr*) &peer, &peer_size);
      if (length < 0)
        return;
      auto packet = gateway::parse_packet(buffer, length);
      if (!packet)
        continue;
      std::lock_guard guard(inbox_lock);
      port.inbox.push({packet->type, std::move(packet->payload), u64(peer.sin_addr.s_addr) << 16 | peer.sin_port,
                         {packet->sequence}, uint32_t(esp_timer_get_time() / 1000)});
    }
  }

  void Server::serve(Port& port) {
    std::optional<gateway::Message> message;
    {
      std::lock_guard guard(inbox_lock);
      message = port.inbox.pop();
    }
    if (!message)
      return;

    auto send = [&](gateway::PacketType type, const gateway::Bytes& payload) {
      sockaddr_in peer     = {};
      peer.sin_family      = AF_INET;
      peer.sin_port        = u16(message->peer);
      peer.sin_addr.s_addr = u32(message->peer >> 16);
      for (auto sequence : message->sequences) {
        auto answer = gateway::build_packet(type, sequence, payload);
        sendto(port.socket, answer.data(), answer.size(), 0, (sockaddr*) &peer, sizeof(peer));
      }
    };

    if (message->type == gateway::PacketType::Control) {
      if (message->payload == gateway::Bytes{0x01}) // reset sequence number
        send(gateway::PacketType::ControlReply, {0x01});
      return;
    }
    port.camera->handle(message->payload, [&](const gateway::Bytes& b) { send(gateway::PacketType::Reply, b); },
                        message->arrived_at);
  }

  void Server::run() {
    setup_network();
    hooks.on_ready(active > 0);
    if (active == 0) {
      server_logger.printfln("no address available, restarting");
      vTaskDelay(pdMS_TO_TICKS(10000));
      esp_restart();
    }

    // restarts the board if this loop ever gets stuck
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));

    worker       = xTaskGetCurrentTaskHandle();
    auto created = xTaskCreate([](void* s) { ((Server*) s)->run_receiver(); }, "visca:rx", 4096, this, 11, nullptr);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    while (true) {
      esp_task_wdt_reset();

      bool busy = false;
      {
        std::lock_guard guard(inbox_lock);
        for (auto& port : ports)
          busy |= !port.inbox.empty();
      }
      if (!busy)
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)); // until something arrives

      // one message per port and round, so a busy port cannot starve the others
      for (u32 i = 0; i < port_count; i++) {
        auto& port = ports[i];
        if (port.socket < 0)
          continue;
        serve(port);
        port.camera->tick();
        if (port.camera->is_online() != port.online) {
          port.online = port.camera->is_online();
          server_logger.printfln("camera %u %s", unsigned(i + 1), port.online ? "connected" : "lost");
          hooks.on_camera(i, port.online);
        }
      }
    }
  }

  void start_server(gateway::Bus& bus, ServerHooks hooks) {
    auto* server = new Server{.bus = bus, .hooks = std::move(hooks)};
    xTaskCreate([](void* s) { ((Server*) s)->run(); }, "visca:ip", 8192, server, 10, nullptr);
  }

} // namespace visca
