# BSD sockets on lwIP and the modules built on them: native:mikro/udp and
# native:mikro/sntp. Included from CMakeLists.txt after cyw43/cyw43.cmake.
target_sources(mikrojs_rp2 PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/rp2_sockets.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../sntp/mik_sntp_rp2.cpp"
)
target_include_directories(mikrojs_rp2 PRIVATE
    # netinet/in.h
    "${CMAKE_CURRENT_LIST_DIR}/include"
    # sys/socket.h, arpa/inet.h, netdb.h
    "${PICO_LWIP_PATH}/src/include/compat/posix"
)
target_link_libraries(mikrojs_rp2 PRIVATE pico_lwip_sntp)
target_link_options(mikrojs_rp2 PRIVATE "LINKER:--wrap=socket")
