#include "ip_block.hpp"

#include <algorithm>
#include <esp_netif_net_stack.h>
#include <lwip/etharp.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/prot/ethernet.h>
#include <lwip/tcpip.h>
#include <vector>

namespace visca {

  // lwIP has one IPv4 address per netif, so every extra address is a netif that sends through the real one.
  // lwIP accepts IP packets for the address of any netif, only ARP looks at the receiving netif alone:
  // ARP packets are therefore copied to every extra netif.

  static struct netif* parent             = nullptr;
  static netif_input_fn parent_input      = nullptr;
  static std::vector<struct netif*> extra = {};

  static err_t input(struct pbuf* p, struct netif* source) {
    if (p->len >= SIZEOF_ETH_HDR && ((struct eth_hdr*) p->payload)->type == PP_HTONS(ETHTYPE_ARP)) {
      for (auto* netif : extra) {
        auto* copy = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
        if (copy != nullptr && netif->input(copy, netif) != ERR_OK)
          pbuf_free(copy);
      }
    }
    return parent_input(p, source);
  }

  static err_t output(struct netif*, struct pbuf* p) {
    return parent->linkoutput(parent, p);
  }

  static err_t init(struct netif* netif) {
    netif->name[0]    = 'v';
    netif->name[1]    = 'c';
    netif->output     = etharp_output;
    netif->linkoutput = output;
    netif->mtu        = parent->mtu;
    netif->hwaddr_len = parent->hwaddr_len;
    std::copy_n(parent->hwaddr, parent->hwaddr_len, netif->hwaddr);
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_LINK_UP;
    return ERR_OK;
  }

  struct Request {
    esp_netif_t* interface;
    const esp_ip4_addr_t* addresses;
    u32 count;
    esp_ip4_addr_t netmask;
  };

  static esp_err_t add_in_tcpip_task(void* context) {
    auto& request = *(Request*) context;
    if (parent != nullptr)
      return ESP_ERR_INVALID_STATE;

    parent = (struct netif*) esp_netif_get_netif_impl(request.interface);
    if (parent == nullptr)
      return ESP_ERR_INVALID_STATE;

    ip4_addr_t netmask{request.netmask.addr}, gateway{0};
    for (u32 i = 0; i < request.count; i++) {
      ip4_addr_t address{request.addresses[i].addr};
      auto* netif = new struct netif();
      if (netif_add(netif, &address, &netmask, &gateway, nullptr, init, tcpip_input) == nullptr) {
        delete netif;
        return ESP_FAIL;
      }
      extra.push_back(netif);
    }

    parent_input  = parent->input;
    parent->input = input;
    for (auto* netif : extra)
      netif_set_up(netif); // announces the address on the network
    return ESP_OK;
  }

  esp_err_t add_addresses(esp_netif_t* interface, const esp_ip4_addr_t* addresses, u32 count, esp_ip4_addr_t netmask) {
    Request request{interface, addresses, count, netmask};
    return esp_netif_tcpip_exec(add_in_tcpip_task, &request);
  }

} // namespace visca
