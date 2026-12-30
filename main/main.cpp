#include <dcfg/dcfg.hpp>
#include <dcli/dcli.hpp>
#include <dconfig/cli.hpp>
#include <debug/debug.hpp>
#include <dev/dev.hpp>
#include <dev/hal.hpp>
#include <dlib/string.hpp>
#include <esp_event.h>
#include <esp_netif.h>
#include <network/network.hpp>
#include <stack/stack.hpp>

#include "dev/devices.hpp"
#include "main.hpp"

Logger main_logger("app:main", TerminalColor::AzureBlue, 4);

auto stdp = debug::stdProvider(stdout, stdin);

stack::Stack device_stack("stack");

extern "C" void app_main(void) {
  install_logger_task();

  dev::register_restart_handler([] { device_stack.freeze(); });

  debug::add_provider(std::ref(stdp));

  auto app_info = dev::hal::get_application_info();

  main_logger.printfln("Booting %s - %s | %s / %s",
                       strings::cc(app_info->project_name).c_str(),
                       strings::cc(app_info->version).c_str(),
                       strings::cc(app_info->date).c_str(),
                       strings::cc(app_info->time).c_str());

  auto err = esp_event_loop_create_default();
  main_logger.printfln("create event loop %s", strings::cce(err).c_str());
  err = esp_netif_init();
  main_logger.printfln("init network interface %s", strings::cce(err).c_str());

  dcli::install_console();
  dcfg::init();
  dcfg::cli::install_config_cli();

  auto hostname = dev::hal::get_system_type() + "-" + dev::hal::get_system_name();
  net::set_hostname(hostname);

  dev::register_devices();

  // the device profile adds the network layer and starts the gateway
  if (!dev::init())
    return;

  dcli::start_console();

  main_logger.printfln("Device - %s - starting stack", strings::cc(hostname).c_str());

  device_stack.execute();
}
