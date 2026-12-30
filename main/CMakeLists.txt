set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB_RECURSE app_sources ${CMAKE_CURRENT_LIST_DIR}/*.cpp)

idf_component_register(
  SRCS ${app_sources}
  INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}
  REQUIRES
    gateway debug dlib dev dcfg dcli dconfig stack network
    hardware devices neo eth
    esp_event esp_netif lwip esp_driver_uart esp_driver_gpio
)
