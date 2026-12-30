# No ESP-IDF dependency: test/ compiles the same sources on the host.
idf_component_register(SRCS "src/camera.cpp" "src/inbox.cpp" "src/packet.cpp" INCLUDE_DIRS "include")
