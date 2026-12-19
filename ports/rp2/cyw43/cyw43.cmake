# The CYW43439 on boards that have one (Pico 2 W): driver, lwIP and
# native:mikro/wifi. Included from CMakeLists.txt.
target_sources(mikrojs_rp2 PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/rp2_cyw43.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../wifi/mik_wifi_rp2.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../wifi/dhcpserver/dhcpserver.c"
)
# lwipopts.h
target_include_directories(mikrojs_rp2 PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(mikrojs_rp2 PRIVATE pico_cyw43_arch_lwip_sys_freertos)
