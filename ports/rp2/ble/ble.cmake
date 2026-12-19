# native:mikro/ble on the Pico 2 W: the shared NimBLE module
# (packages/@mikrojs/native/src/mik_ble.cpp) on upstream NimBLE, over the
# CYW43439's HCI. Included from CMakeLists.txt on boards with the chip.
# NimBLE is one host stack; a custom build could compile a BTstack module
# here instead, but not both.
set(_MIK_NIMBLE_DIR "${CMAKE_CURRENT_LIST_DIR}/../deps/mynewt-nimble")
if(NOT EXISTS "${_MIK_NIMBLE_DIR}/nimble/host/src/ble_hs.c")
    message(FATAL_ERROR "NimBLE not found. Run: git submodule update --init ports/rp2/deps/mynewt-nimble")
endif()

file(GLOB _MIK_NIMBLE_HOST_SRCS "${_MIK_NIMBLE_DIR}/nimble/host/src/*.c")
# A debug dump of the GATT table, which needs Mynewt's console.
list(FILTER _MIK_NIMBLE_HOST_SRCS EXCLUDE REGEX "ble_gatts_lcl\\.c$")
set(_MIK_NIMBLE_SRCS
    ${_MIK_NIMBLE_HOST_SRCS}
    "${_MIK_NIMBLE_DIR}/nimble/host/services/gap/src/ble_svc_gap.c"
    "${_MIK_NIMBLE_DIR}/nimble/host/services/gatt/src/ble_svc_gatt.c"
    "${_MIK_NIMBLE_DIR}/nimble/transport/src/transport.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/endian.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/mem.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/nimble_port.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/os_mbuf.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/os_mempool.c"
    "${_MIK_NIMBLE_DIR}/porting/nimble/src/os_msys.c"
    "${_MIK_NIMBLE_DIR}/porting/npl/freertos/src/npl_os_freertos.c"
)
# Third-party code: its warnings are not ours to fix.
set_source_files_properties(${_MIK_NIMBLE_SRCS} PROPERTIES COMPILE_OPTIONS "-w")

target_sources(mikrojs_rp2 PRIVATE
    ${_MIK_NIMBLE_SRCS}
    "${_MIK_NATIVE_DIR}/src/mik_ble.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/mik_ble_rp2.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/ble_transport_cyw43.c"
)
# ble/include first: its syscfg.h and log header go ahead of NimBLE's own.
target_include_directories(mikrojs_rp2 BEFORE PRIVATE "${CMAKE_CURRENT_LIST_DIR}/include")
target_include_directories(mikrojs_rp2 PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${_MIK_NIMBLE_DIR}/nimble/include"
    "${_MIK_NIMBLE_DIR}/nimble/host/include"
    "${_MIK_NIMBLE_DIR}/nimble/host/services/gap/include"
    "${_MIK_NIMBLE_DIR}/nimble/host/services/gatt/include"
    "${_MIK_NIMBLE_DIR}/nimble/transport/include"
    "${_MIK_NIMBLE_DIR}/porting/nimble/include"
    "${_MIK_NIMBLE_DIR}/porting/npl/freertos/include"
)
target_compile_definitions(mikrojs_rp2 PRIVATE
    # The WiFi firmware with Bluetooth built in (about 14 KB more flash), and
    # the driver's HCI API. Every file that includes cyw43.h must agree.
    CYW43_ENABLE_BLUETOOTH=1
    # NimBLE's FreeRTOS port reads SCB to tell an interrupt from a task.
    "NIMBLE_NPL_OS_EXTRA_INCLUDE=\"RP2350.h\""
)
target_link_libraries(mikrojs_rp2 PRIVATE cmsis_core)
