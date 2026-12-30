#pragma once

#include <esp_netif.h>
#include <ints.h>

namespace visca {

  /**
   * Adds further IPv4 addresses to an Ethernet interface. All share its MAC address.
   * Call once, after the interface is up.
   */
  esp_err_t add_addresses(esp_netif_t* interface, const esp_ip4_addr_t* addresses, u32 count, esp_ip4_addr_t netmask);

} // namespace visca
