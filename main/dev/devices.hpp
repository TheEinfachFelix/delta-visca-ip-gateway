#pragma once

#include <eth/eth.hpp>
#include <hardware/i2c/Master.hpp>
#include <neo/neopixel.hpp>
#include <sdkconfig.h>

namespace dev {

  namespace cfg {
    struct I2C {
      gpio_num_t sda = GPIO_NUM_MAX, scl = GPIO_NUM_MAX;
      u32 f = 400000;
    };

    using Neo = io::neo::Config;
  } // namespace cfg

  void register_devices();

  io::i2c::Master* enable_i2c(const cfg::I2C& cfg);
  io::neo::Stripe* enable_neo(const cfg::Neo& cfg);

  void enable_ethernet(const eth::Config& config);

} // namespace dev
