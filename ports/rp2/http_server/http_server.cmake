# native:mikro/http_server on lwIP sockets. Included from CMakeLists.txt after
# net/net.cmake, on boards with WiFi.
target_sources(mikrojs_rp2 PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/rp2_httpd.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/mik_http_server_rp2.cpp"
)
