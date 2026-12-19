# native:mikro/http on boards with WiFi: fetch over lwIP sockets, with TLS
# from mbedTLS. Included from CMakeLists.txt after net/net.cmake.
target_sources(mikrojs_rp2 PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/mik_http_rp2.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/ca_roots.c"
)
# mbedtls_config.h, which the SDK's pico_mbedtls_config.h includes.
target_include_directories(mikrojs_rp2 PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(mikrojs_rp2 PRIVATE pico_mbedtls)
