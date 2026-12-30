#pragma once

#include <functional>
#include <gateway/camera.hpp>
#include <ints.h>

#include "uart_bus.hpp"

namespace visca {

  struct ServerHooks {
    std::function<void(bool ready)> on_ready;
    std::function<void(u32 port, bool online)> on_camera;
  };

  // UDP server, one address per camera port. Starts its own task and waits for the network
  void start_server(gateway::Bus& bus, ServerHooks hooks);

} // namespace visca
