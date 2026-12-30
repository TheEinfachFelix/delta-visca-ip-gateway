#include "uart_bus.hpp"

#include <esp_timer.h>

namespace visca {

  // SWID answers have up to 125 characters, anything longer is garbage
  constexpr size_t max_frame = 160;

  UartBus::UartBus(uart_port_t uart, u32 baud, const UartPins* ports, Activity activity)
    : _uart(uart), _ports(ports), _activity(std::move(activity)) {
    uart_config_t config = {};
    config.baud_rate     = int(baud);
    config.data_bits     = UART_DATA_8_BITS;
    config.parity        = UART_PARITY_DISABLE;
    config.stop_bits     = UART_STOP_BITS_1;
    config.flow_ctrl     = UART_HW_FLOWCTRL_DISABLE;
    config.source_clk    = UART_SCLK_DEFAULT;

    ESP_ERROR_CHECK(uart_driver_install(uart, 512, 0, 0, nullptr, 0));
    ESP_ERROR_CHECK(uart_param_config(uart, &config));

    // Notices a camera that speaks up while the UART is connected to another port
    auto err = gpio_install_isr_service(0);
    if (err != ESP_ERR_INVALID_STATE) // already installed
      ESP_ERROR_CHECK(err);
    for (u32 i = 0; i < port_count; i++) {
      ESP_ERROR_CHECK(gpio_set_direction(ports[i].rx, GPIO_MODE_INPUT));
      ESP_ERROR_CHECK(gpio_set_intr_type(ports[i].rx, GPIO_INTR_NEGEDGE)); // start bit
      ESP_ERROR_CHECK(gpio_isr_handler_add(
        ports[i].rx, [](void* spoken) { *(std::atomic<bool>*) spoken = true; }, &_spoken[i]));
    }
  }

  bool UartBus::select(u32 port) {
    if (port == _selected)
      return true;
    if (uart_set_pin(_uart, _ports[port].tx, _ports[port].rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK)
      return false;
    // detach the previous port, otherwise its camera would receive everything as well
    if (_selected < port_count)
      gpio_reset_pin(_ports[_selected].tx);
    _selected = port;
    return true;
  }

  std::optional<gateway::Bytes> UartBus::exchange(uint32_t port,
                                                  const gateway::Bytes& frame,
                                                  uint32_t timeout_ms,
                                                  bool inquiry) {
    if (port >= port_count || !select(port))
      return std::nullopt;

    _activity(port, true);
    uart_flush_input(_uart);
    _spoken[port] = false;
    uart_write_bytes(_uart, frame.data(), frame.size());
    uart_wait_tx_done(_uart, pdMS_TO_TICKS(100));
    auto answer = receive(timeout_ms, inquiry);
    _activity(port, false);
    return answer;
  }

  bool UartBus::has_spoken(uint32_t port) {
    return _spoken[port];
  }

  std::optional<gateway::Bytes> UartBus::receive(uint32_t timeout_ms, bool inquiry) {
    const i64 deadline = esp_timer_get_time() + i64(timeout_ms) * 1000;
    gateway::Bytes frame;

    for (i64 left = deadline - esp_timer_get_time(); left > 0; left = deadline - esp_timer_get_time()) {
      u8 byte;
      if (uart_read_bytes(_uart, &byte, 1, pdMS_TO_TICKS(left / 1000) + 1) != 1)
        continue;

      frame.push_back(byte);
      if (byte == 0xFF) {
        if (gateway::is_answer(frame, inquiry))
          return frame;
        frame.clear();
      } else if (frame.size() > max_frame) {
        frame.clear();
      }
    }
    return std::nullopt;
  }

} // namespace visca
