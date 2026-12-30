#include "devices.hpp"

#include <dev/dev.hpp>
#include <dev/fw.hpp>
#include <main.hpp>

#if IS_FIRMWARE(VISCA_ESP_V11_ETHERNET, ESP32)
  #include "profiles/visca.hpp"
#endif

namespace dev {
  void register_devices() {
#if IS_FIRMWARE(VISCA_ESP_V11_ETHERNET, ESP32)
    register_device("dc:visca:esp:eth", "Visca-ESP - Ethernet", "1.1", visca::init_v11);
#endif
  }

  static u8 i2c_num = 0;
  io::i2c::Master* enable_i2c(const cfg::I2C& cfg) {
    if (i2c_num >= I2C_NUM_MAX) {
      main_logger.printfln("No free I2C hw");
      return nullptr;
    }

    main_logger.printfln("Init i2c on D~%s/C~%s @%sHz",
                         strings::cc(cfg.sda).c_str(),
                         strings::cc(cfg.scl).c_str(),
                         strings::cc(cfg.f).c_str());
    auto bus = new io::i2c::Master(i2c_port_t(i2c_num++), cfg.sda, cfg.scl);
    auto err = bus->install();
    if (err != ESP_OK) {
      main_logger.printfln(1, "failed: %s", strings::cce(err).c_str());
      return nullptr;
    }
    auto scan = bus->probe_range(10, 127);
    main_logger.println("I2C device scan");
    if (scan.size() == 0)
      main_logger.println(1, "no devices found");
    else
      for (auto& a : scan)
        main_logger.printfln(1, "▶ %s", strings::cch(a).c_str());
    return bus;
  }

  io::neo::Stripe* enable_neo(const cfg::Neo& cfg) {
    auto neo = new io::neo::Stripe(cfg);
    neo->fill_rgb(0, 0, 0);
    neo->flush();
    main_logger.printfln("Init neo on %s %sx%s",
                         strings::cc(cfg.io).c_str(),
                         strings::cc(cfg.count).c_str(),
                         strings::cc(cfg.type).c_str());
    return neo;
  }

  void enable_ethernet(const eth::Config& config) {
    device_stack.then(eth::make(config));
  }

} // namespace dev
