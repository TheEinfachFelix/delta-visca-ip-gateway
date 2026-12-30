#include "visca.hpp"

#include <debug/logger.hpp>
#include <devices/pca/pca9554.hpp>
#include <neo/neopixel.hpp>

#include "../../visca/server.hpp"

namespace visca {

  constexpr const float led_on = 0.25f;

  Logger visca_logger("visca:esp", TerminalColor::AzureBlue, 3);

  static io::pca::PCA9554x* pca = nullptr;

  static void set_led(u8 index, bool enabled) {
    if (pca != nullptr)
      pca->set(index, !enabled); // active low
  }

  void init_v11() {
    auto* pixels        = dev::enable_neo(config_v11.neo);
    auto* network_pixel = pixels->create_pixel(0);
    network_pixel->set(0, 0, led_on);
    pixels->flush();

    auto* i2c = dev::enable_i2c(config_v11.i2c);
    if (i2c != nullptr && i2c->probe(io::pca::PCA9554A_ADDRESS_BASE)) {
      auto device = io::i2c::DeviceConfig(*i2c, io::pca::PCA9554A_ADDRESS_BASE);
      pca         = new io::pca::PCA9554x(device);
      for (u8 i = 0; i < 8; i++) {
        pca->configure(i, io::OutputConfig::PushPull);
        set_led(i, false);
      }
    } else {
      visca_logger.println("No PCA found, port LEDs are off");
    }

    // yellow: traffic on the port, green: camera answers
    auto* bus = new UartBus(UART_NUM_1, config_v11.uart_baud, config_v11.uarts, [](u32 port, bool active) {
      set_led(config_v11.led_indecies[port].ye, active);
    });

    dev::enable_ethernet(config_v11.eth);

    start_server(*bus,
                 {
                   .on_ready =
                     [network_pixel](bool ready) {
                       network_pixel->set(ready ? 0 : led_on, ready ? led_on : 0, 0);
                       network_pixel->flush();
                     },
                   .on_camera = [](u32 port, bool online) { set_led(config_v11.led_indecies[port].gn, online); },
                 });
  }

} // namespace visca
