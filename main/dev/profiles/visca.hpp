#pragma once

#include <driver/gpio.h>
#include <neo/neopixel.hpp>

#include "../../visca/uart_bus.hpp"
#include "../devices.hpp"

namespace visca {

  struct LedIndex {
    u8 gn;
    u8 ye;
  };

  struct HardwareConfig {
    u32 uart_baud;
    UartPins uarts[port_count];

    dev::cfg::I2C i2c;
    io::neo::Config neo;
    eth::Config eth;

    LedIndex led_indecies[port_count];
  };

  const HardwareConfig config_v11 = {
    .uart_baud = 9600,
    .uarts =
      {
        {.rx = GPIO_NUM_36, .tx = GPIO_NUM_32}, // CAM1
        {.rx = GPIO_NUM_39, .tx = GPIO_NUM_33}, // CAM2
        {.rx = GPIO_NUM_4, .tx = GPIO_NUM_2},   // CAM3
        {.rx = GPIO_NUM_16, .tx = GPIO_NUM_5},  // CAM4
      },
    .i2c = {.sda = GPIO_NUM_13, .scl = GPIO_NUM_15, .f = 400000},
    .neo = io::neo::Config(GPIO_NUM_14, 2),
    .eth =
      {
        .chipset = eth::NetworkChip::LAN87XX,
        .emac =
          {
            .smi_gpio =
              {
                .mdc_num  = GPIO_NUM_18,
                .mdio_num = GPIO_NUM_23,
              },
            .interface = eth_data_interface_t::EMAC_DATA_INTERFACE_RMII,
            .clock_config =
              {
                .rmii =
                  {
                    .clock_mode = emac_rmii_clock_mode_t::EMAC_CLK_OUT,
                    .clock_gpio = 17, // GPIO17: 180° shifted EMAC_CLK_OUT (ESP32)
                  },
              },
            .dma_burst_len = ETH_DMA_BURST_LEN_32,
            .intr_priority = 0,
            .mdc_freq_hz   = 0,
          },
      },
    .led_indecies =
      {
        {.gn = 6, .ye = 7}, // CAM1
        {.gn = 0, .ye = 1}, // CAM2
        {.gn = 3, .ye = 2}, // CAM3
        {.gn = 5, .ye = 4}, // CAM4
      },
  };

  void init_v11();

} // namespace visca
