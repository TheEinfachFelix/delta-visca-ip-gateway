#pragma once

#include <atomic>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <functional>
#include <gateway/camera.hpp>
#include <ints.h>

namespace visca {

  constexpr const u32 port_count = 4;

  struct UartPins {
    gpio_num_t rx;
    gpio_num_t tx;
  };

  // one UART shared by all camera ports: the pins are switched to the port in use
  class UartBus : public gateway::Bus {
   public:
    using Activity = std::function<void(u32 port, bool active)>;

    UartBus(uart_port_t uart, u32 baud, const UartPins* ports, Activity activity);

    std::optional<gateway::Bytes> exchange(uint32_t port,
                                           const gateway::Bytes& frame,
                                           uint32_t timeout_ms,
                                           bool inquiry) final;
    bool has_spoken(uint32_t port) final;

   private:
    const uart_port_t _uart;
    const UartPins* _ports;
    Activity _activity;
    u32 _selected = UINT32_MAX;
    std::atomic<bool> _spoken[port_count]{};

    bool select(u32 port);
    std::optional<gateway::Bytes> receive(uint32_t timeout_ms, bool inquiry);
  };

} // namespace visca
