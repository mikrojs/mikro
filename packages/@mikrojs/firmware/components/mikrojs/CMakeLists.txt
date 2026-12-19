# ── Package paths ────────────────────────────────────────────────────
# MIKROJS_PROJECT_DIR is the directory containing package.json and node_modules.
# Defaults to CMAKE_SOURCE_DIR which works for both:
#   - Monorepo: CMAKE_SOURCE_DIR is esp32/ (has package.json with workspace deps)
#   - External: CMAKE_SOURCE_DIR is the user's project root
if(NOT DEFINED MIKROJS_PROJECT_DIR)
    set(MIKROJS_PROJECT_DIR "${CMAKE_SOURCE_DIR}")
endif()

# The MIK_* paths come from resolve.cmake, which project.cmake includes.
# ESP-IDF first runs this file in a separate script-mode pass that only
# collects REQUIRES, where they are unset. That pass reads no SRCS, so only
# the include below needs a guard; REQUIRES must never depend on them.
if(MIK_SRC_DIR)
    # Include quickjs.cmake for QUICKJS_SOURCES, QUICKJS_INCLUDE_DIR, etc.
    include("${MIK_QUICKJS_CMAKE}")
elseif(NOT CMAKE_BUILD_EARLY_EXPANSION)
    message(FATAL_ERROR
        "mikrojs: the @mikrojs/native paths are not set. Include @mikrojs/firmware's "
        "project.cmake in the project's CMakeLists.txt, before project().")
endif()

# nanocbor lives inside the native package
set(MIK_NANOCBOR_DIR "${MIK_SRC_DIR}/../deps/nanocbor")

# The `ble` module needs NimBLE (test builds set CONFIG_BT_ENABLED=n) and is left out
# where Matter's BLE commissioning (CHIPoBLE) owns the stack and frees it after pairing.
set(_MIK_BLE OFF)
if(CONFIG_BT_ENABLED AND NOT (CONFIG_MIKROJS_MATTER AND CONFIG_ENABLE_CHIPOBLE))
    set(_MIK_BLE ON)
endif()
set(_MIK_BLE_SRCS "")
if(CONFIG_BT_ENABLED)
    list(APPEND _MIK_BLE_SRCS "mik_ble_c_shim.c")
endif()
if(_MIK_BLE)
    list(APPEND _MIK_BLE_SRCS "${MIK_SRC_DIR}/mik_ble.cpp" "mik_ble_esp32.cpp")
endif()

# The WiFi driver and the `wifi` native module only compile under
# CONFIG_MIKROJS_WIFI. Nothing else references esp_wifi, so leaving
# mik_wifi.cpp out is what drops net80211, pp and wpa_supplicant from the
# link (about 20 KB of static RAM). `esp_wifi` stays in REQUIRES
# unconditionally: IDF expands REQUIRES before sdkconfig is loaded, so a
# CONFIG_-gated entry would always be empty there.
set(_MIK_WIFI_SRCS "")
if(CONFIG_MIKROJS_WIFI)
    list(APPEND _MIK_WIFI_SRCS "mik_wifi.cpp")
endif()

# The `matter` native module links against the esp_matter managed component,
# which this component's idf_component.yml fetches only under
# CONFIG_MIKROJS_MATTER. Gated so ordinary builds never reference it.
set(_MIK_MATTER_SRCS "")
if(CONFIG_MIKROJS_MATTER)
    list(APPEND _MIK_MATTER_SRCS "mik_matter.cpp")
endif()

# mik_build_install.cpp includes <miniz.h> for tinfl (gunzip). On the esp32c6 the
# implementation is in the chip mask ROM and the header comes from the
# always-available `esp_rom` common dependency, so no REQUIRES entry is needed.
# A target without ROM miniz needs the `miniz` managed component adding to
# idf_component.yml.
idf_component_register(
    INCLUDE_DIRS "include" "${MIK_INCLUDE_DIR}"
    REQUIRES bt littlefs esp_adc esp_app_format esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_ledc esp_driver_rmt esp_driver_spi esp_pm esp_psram esp_timer esp_http_client esp_http_server esp-tls esp_netif esp_event esp_wifi nvs_flash esp_driver_uart esp_driver_usb_serial_jtag spi_flash
    SRCS
    # QuickJS engine
    ${QUICKJS_SOURCES}
    # Standalone library portable sources
    "${MIK_SRC_DIR}/cutils_compat.c"
    "${MIK_SRC_DIR}/builtins.cpp"
    "${MIK_SRC_DIR}/mik_abort.cpp"
    "${MIK_SRC_DIR}/mik_http_client.cpp"
    "${MIK_SRC_DIR}/mik_wifi_client.cpp"
    "${MIK_SRC_DIR}/fs.cpp"
    "${MIK_SRC_DIR}/gpio_claim.cpp"
    "${MIK_SRC_DIR}/mem.cpp"
    "${MIK_SRC_DIR}/mik_app_config.cpp"
    "${MIK_SRC_DIR}/mik_app_store.cpp"
    "${MIK_SRC_DIR}/mik_build_install.cpp"
    "${MIK_SRC_DIR}/mik_color.cpp"
    "${MIK_SRC_DIR}/mik_config.cpp"
    "${MIK_SRC_DIR}/mik_console.cpp"
    "${MIK_SRC_DIR}/mik_deploy.cpp"
    "${MIK_SRC_DIR}/mik_inspect.cpp"
    "${MIK_SRC_DIR}/mik_repl.cpp"
    "${MIK_SRC_DIR}/mik_stdio.cpp"
    "${MIK_SRC_DIR}/mik_sys.cpp"
    "${MIK_SRC_DIR}/mik_text_encoding.cpp"
    "${MIK_SRC_DIR}/mik_cbor.cpp"
    "${MIK_SRC_DIR}/mik_schema.cpp"
    "${MIK_SRC_DIR}/mik_test.cpp"
    "${MIK_SRC_DIR}/mik_test_supervisor.cpp"
    "${MIK_SRC_DIR}/mik_sys_codec.cpp"
    "${MIK_SRC_DIR}/mik_result.cpp"
    "${MIK_SRC_DIR}/mik_udp.cpp"
    "${MIK_SRC_DIR}/mik_watchdog.cpp"
    "${MIK_SRC_DIR}/mik_observable.cpp"
    "${MIK_SRC_DIR}/mikrojs.cpp"
    # nanocbor CBOR codec
    "${MIK_NANOCBOR_DIR}/src/encoder.c"
    "${MIK_NANOCBOR_DIR}/src/decoder.c"
    "${MIK_SRC_DIR}/modules.cpp"
    "${MIK_SRC_DIR}/timers.cpp"
    "${MIK_SRC_DIR}/utils.cpp"
    # ESP32 platform implementation (replaces platform_posix.cpp)
    "platform_esp32.cpp"
    # Default firmware entry point
    "mik_main.cpp"
    # ESP32-specific modules and protocols
    ${_MIK_BLE_SRCS}
    ${_MIK_MATTER_SRCS}
    "mik_device_store.cpp"
    "mik_fs_get.cpp"
    "mik_http.cpp"
    "mik_http_server.cpp"
    "mik_i2c.cpp"
    "mik_i2s.cpp"
    "mik_logfile.cpp"
    "mik_neopixel.cpp"
    "mik_gpio.cpp"
    "mik_pwm.cpp"
    "mik_nvs_kv.cpp"
    # OTA, all portable: the install core, the check-in client and config
    # reader, and their JS surface. The device store and mik_http.cpp's
    # native path are the platform side.
    "${MIK_SRC_DIR}/mik_ota.cpp"
    "${MIK_SRC_DIR}/mik_ota_policy.cpp"
    "${MIK_SRC_DIR}/mik_ota_slots.cpp"
    "${MIK_SRC_DIR}/mik_ota_config.cpp"
    "${MIK_SRC_DIR}/mik_ota_js_hooks.cpp"
    "${MIK_SRC_DIR}/mik_ota_client.cpp"
    "${MIK_SRC_DIR}/mik_ota_env.cpp"
    "${MIK_SRC_DIR}/mik_ota_client_module.cpp"
    "mik_recovery.cpp"
    "mik_rtc.cpp"
    "mik_serial_io.cpp"
    "mik_sleep.cpp"
    "mik_spi.cpp"
    "mik_sntp.cpp"
    "mik_uart.cpp"
    ${_MIK_WIFI_SRCS}
)

# CHIP's BLE shutdown calls ble_hs_is_enabled(), which reads NimBLE state that only exists
# once BLE has started. mik_matter.cpp wraps it so a BLE that never started reads as off.
if(CONFIG_MIKROJS_MATTER AND CONFIG_ENABLE_CHIPOBLE AND CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ble_hs_is_enabled")
endif()

# QuickJS headers as SYSTEM includes (suppresses warnings)
target_include_directories(${COMPONENT_LIB} SYSTEM PUBLIC "${QUICKJS_INCLUDE_DIR}")
# nanocbor headers
target_include_directories(${COMPONENT_LIB} PRIVATE "${MIK_NANOCBOR_DIR}/include")
# -fno-strict-aliasing: see comment in quickjs.cmake. Applied component-wide
# (same posture as the Linux kernel) so neither QuickJS sources nor our
# own C/C++ can be bitten by aliasing UB during optimization.
# -Wno-missing-field-initializers stays component-wide: ESP-IDF's own HAL
# headers (hal/gpspi_flash_ll.h) raise it in every file that includes them.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-implicit-fallthrough -Wno-missing-field-initializers -fno-strict-aliasing)

# NDEBUG for the QuickJS sources only: without it quickjs.c enables
# ENABLE_DUMPS, which adds a list_head (+8 bytes) to every JSString, links
# each string into rt->string_list, and keeps assert() live in the
# interpreter. ESP-IDF keeps assertions enabled globally, so NDEBUG is not
# set project-wide; scoping it here leaves IDF and mikrojs asserts intact.
# -Wno-unused-but-set-variable: several quickjs.c variables are only read
# inside assert(), which NDEBUG compiles away. -Wno-maybe-uninitialized
# silences QuickJS false positives that our own code should still get.
set_source_files_properties(${QUICKJS_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "NDEBUG;${QUICKJS_COMPILE_DEFINITIONS}"
    COMPILE_OPTIONS "-Wno-unused-but-set-variable;-Wno-maybe-uninitialized")

# ── Board and version metadata ──────────────────────────────────────
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../package.json" _MIK_PACKAGE)
string(JSON _MIK_VERSION GET "${_MIK_PACKAGE}" version)
# The version and the build date change between builds, so only the files that
# read them get them: the rest of the component neither recompiles nor misses ccache.
set_property(SOURCE "${MIK_SRC_DIR}/mik_repl.cpp" "${MIK_SRC_DIR}/mik_sys.cpp" "mik_main.cpp"
    "${MIK_SRC_DIR}/mik_ota_env.cpp" APPEND PROPERTY COMPILE_DEFINITIONS "MIK_FW_VERSION=\"${_MIK_VERSION}\"")
# Core runtime owns the bare `native:mikro/*` namespace. MIK_PACKAGE_NAME makes
# MIK_REGISTER_MODULE enforce that every native module here is named
# "native:mikro/<module>"; a package's native module sets its package name.
target_compile_definitions(${COMPONENT_LIB} PRIVATE "MIK_PACKAGE_NAME=\"mikro\"")
# The version is read at configure time, so configure must re-run when the
# firmware package version changes — otherwise an incremental idf.py build
# flashes a binary that still reports the stale MIK_FW_VERSION.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/../../package.json")

# Board name and description: MIKROJS_BOARD_NAME and MIKROJS_BOARD_DESCRIPTION
# (resolved by project.cmake), else the name and description in the nearest
# package.json at or above the project (the app's, for a firmware folder inside
# an app). The name is compiled in and reported as sys.board.name, and as
# `board` and `fw` in MSG_READY. The CLI only auto-flashes its bundled image over
# a device whose `fw` matches that image's name, so other firmware is never
# replaced by accident. Without a name, `fw` is omitted and the board is
# <chip>-generic.
set(_MIK_NAME "${_MIK_BOARD_NAME}")
set(_MIK_DESCRIPTION "${_MIK_BOARD_DESCRIPTION}")
set(_MIK_FW_DIR "${CMAKE_SOURCE_DIR}")
while(NOT EXISTS "${_MIK_FW_DIR}/package.json")
    get_filename_component(_MIK_FW_PARENT "${_MIK_FW_DIR}" DIRECTORY)
    if(_MIK_FW_PARENT STREQUAL _MIK_FW_DIR)
        break()
    endif()
    set(_MIK_FW_DIR "${_MIK_FW_PARENT}")
endwhile()
if(EXISTS "${_MIK_FW_DIR}/package.json")
    file(READ "${_MIK_FW_DIR}/package.json" _MIK_PROJECT_PACKAGE)
    foreach(_field IN ITEMS name description)
        string(TOUPPER "${_field}" _FIELD)
        if(_MIK_${_FIELD} STREQUAL "")
            string(JSON _MIK_${_FIELD} ERROR_VARIABLE _MIK_FIELD_ERROR
                GET "${_MIK_PROJECT_PACKAGE}" ${_field})
            if(_MIK_FIELD_ERROR)
                set(_MIK_${_FIELD} "")
            endif()
        endif()
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_MIK_FW_DIR}/package.json")
endif()
# STREQUAL, not if(_MIK_NAME): a project named "0", "off", or "false" would read
# as a false constant and silently lose its name.
if(NOT _MIK_NAME STREQUAL "")
    # The device keeps the name in a 64-byte buffer, and a registry rejects a
    # check-in whose board name has another form.
    string(LENGTH "${_MIK_NAME}" _MIK_NAME_LENGTH)
    if(_MIK_NAME_LENGTH GREATER 63 OR NOT _MIK_NAME MATCHES
       "^(@[a-z0-9][a-z0-9._-]*/)?[a-z0-9][a-z0-9._-]*(/[a-z0-9]([a-z0-9.-]*[a-z0-9])?)?$")
        message(FATAL_ERROR
            "mikrojs: the board name is \"${_MIK_NAME}\". A board name has at most 63 "
            "characters and the form of a package name, optionally followed by /<board> "
            "(lowercase letters, digits, '.' and '-'). Set MIKROJS_BOARD_NAME.")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "MIK_BOARD_NAME=\"${_MIK_NAME}\"")
endif()

# UTC build timestamp. `string(TIMESTAMP ... UTC)` honors SOURCE_DATE_EPOCH
# when set. Refreshes on re-configure only (idf.py triggers this on each
# build via its own reconfigure step, so in practice it's close to
# build-fresh on ESP-IDF).
string(TIMESTAMP _MIK_BUILD_DATE_UTC "%Y-%m-%dT%H:%M:%SZ" UTC)
set_property(SOURCE "${MIK_SRC_DIR}/mik_sys.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
    "MIK_BUILD_DATE_UTC=\"${_MIK_BUILD_DATE_UTC}\"")

# firmware.json next to flasher_args.json: what the image is, for the tools
# that read it without a device (mikro flash, mikro fw pack and build).
# Written below, once the feature list is known.
set(_MIK_FW_JSON "{")
if(NOT _MIK_NAME STREQUAL "")
    string(APPEND _MIK_FW_JSON "\"name\": \"${_MIK_NAME}\", ")
endif()
if(NOT _MIK_DESCRIPTION STREQUAL "")
    # Free text: escape it for JSON, on one line.
    string(REPLACE "\\" "\\\\" _MIK_DESCRIPTION "${_MIK_DESCRIPTION}")
    string(REPLACE "\"" "\\\"" _MIK_DESCRIPTION "${_MIK_DESCRIPTION}")
    string(REGEX REPLACE "[\r\n\t]+" " " _MIK_DESCRIPTION "${_MIK_DESCRIPTION}")
    string(APPEND _MIK_FW_JSON "\"description\": \"${_MIK_DESCRIPTION}\", ")
endif()
string(APPEND _MIK_FW_JSON "\"chip\": \"${IDF_TARGET}\", \"version\": \"${_MIK_VERSION}\", ")

# ── Module lists derived from runtime/modules.json ───────────────────
# Feature gating for the derived lists: ble-gated modules compile only under
# _MIK_BLE (see above), wifi-gated ones only under CONFIG_MIKROJS_WIFI (see
# _MIK_WIFI_SRCS).
if(_MIK_BLE)
    set(_MIK_BLE_FLAG "--ble=on")
else()
    set(_MIK_BLE_FLAG "--ble=off")
endif()
if(CONFIG_MIKROJS_WIFI)
    set(_MIK_WIFI_FLAG "--wifi=on")
else()
    set(_MIK_WIFI_FLAG "--wifi=off")
endif()
if(CONFIG_MIKROJS_MATTER)
    set(_MIK_MATTER_FLAG "--matter=on")
    idf_component_optional_requires(PRIVATE espressif__esp_matter esp_matter)
else()
    set(_MIK_MATTER_FLAG "--matter=off")
endif()

execute_process(
    COMMAND node "${MIK_SCRIPTS_DIR}/modules-list.js" ${_MIK_BLE_FLAG} ${_MIK_WIFI_FLAG} ${_MIK_MATTER_FLAG}
    OUTPUT_VARIABLE _MIK_LISTS
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _MIK_LISTS_RESULT
)
if(NOT _MIK_LISTS_RESULT EQUAL 0)
    message(FATAL_ERROR "modules-list.js failed")
endif()
string(JSON _MIK_FEATURES GET "${_MIK_LISTS}" features)
string(JSON _MIK_MODULES GET "${_MIK_LISTS}" native)
string(JSON _MIK_BYTECODE_MODULES GET "${_MIK_LISTS}" bytecode)
string(JSON _MIK_BYTECODE_NEEDS GET "${_MIK_LISTS}" needs)

# The features in firmware.json too, so the tools can tell a board's images
# apart and match the one a device runs.
set(_MIK_FEATURES_JSON "")
foreach(_mik_feature IN LISTS _MIK_FEATURES)
    if(NOT _MIK_FEATURES_JSON STREQUAL "")
        string(APPEND _MIK_FEATURES_JSON ", ")
    endif()
    string(APPEND _MIK_FEATURES_JSON "\"${_mik_feature}\"")
endforeach()
string(APPEND _MIK_FW_JSON "\"features\": [${_MIK_FEATURES_JSON}]}\n")
file(WRITE "${CMAKE_BINARY_DIR}/firmware.json" "${_MIK_FW_JSON}")

# Firmware feature list (e.g. "wifi,i2s,ble"), reported in MSG_READY so the
# host knows which feature-gated builtins this firmware carries.
string(REPLACE ";" "," _MIK_FEATURES "${_MIK_FEATURES}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE "MIK_FW_FEATURES=\"${_MIK_FEATURES}\"")
if(_MIK_BLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "MIK__BLE_MODULE=1")
endif()
# Without radios there is no WiFi, lwIP or TLS demand to hold heap back for, so
# the default memReserved drops from 64 KB to 16 KB (mik_app_config.cpp). The
# CLI's defaultMemReserved follows the same rule.
if(NOT CONFIG_BT_ENABLED AND NOT CONFIG_MIKROJS_WIFI)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "MIK_DEFAULT_MEM_RESERVED=16384")
endif()
# The lists are read at configure time, so configure must re-run when the
# table or the script changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${MIK_RUNTIME_DIR}/modules.json"
    "${MIK_SCRIPTS_DIR}/modules-list.js")

# ── Bytecode generation ──────────────────────────────────────────────
include("${MIK_BYTECODE_CMAKE}")

# Force linker to include self-registering native modules
mikrojs_force_include_modules(${_MIK_MODULES})
mikrojs_generate_bytecode(
    RUNTIME_DIR "${MIK_RUNTIME_DIR}"
    MODULES ${_MIK_BYTECODE_MODULES}
    NEEDS ${_MIK_BYTECODE_NEEDS}
    TARGET gen_bytecode
    WORKING_DIRECTORY "${MIKROJS_PROJECT_DIR}"
)
add_dependencies(${COMPONENT_LIB} gen_bytecode)
target_include_directories(${COMPONENT_LIB} PRIVATE "${gen_bytecode_INCLUDE_DIR}")

# ── Symbol map for offline panic-trace decoding ──────────────────────
# Runs after the ELF is linked. Toolchain prefix derived from the C
# compiler path so this works for any binutils target (xtensa, riscv,
# arm — anything a future port might add).
get_filename_component(_MIK_TC_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
get_filename_component(_MIK_TC_NAME "${CMAKE_C_COMPILER}" NAME)
string(REGEX REPLACE "gcc(\\.exe)?$" "" _MIK_TC_NAME_PREFIX "${_MIK_TC_NAME}")
set(_MIK_TC_PREFIX "${_MIK_TC_DIR}/${_MIK_TC_NAME_PREFIX}")

# The ${project}.elf target is created by ESP-IDF inside `project()`, in the
# source-root CMake scope. Component CMakeLists run before that target
# exists, so defer to end-of-source-dir processing. cmake_language(DEFER)
# expands ${...} args in the *target* directory's scope at fire time, so
# component-local variables won't survive — stash them as GLOBAL properties
# and read them back inside the deferred function.
set_property(GLOBAL PROPERTY MIKROJS_TOOLCHAIN_PREFIX "${_MIK_TC_PREFIX}")
set_property(GLOBAL PROPERTY MIKROJS_SCRIPTS_DIR "${MIK_SCRIPTS_DIR}")

function(_mik_install_symbol_map_hook)
    get_property(tc_prefix GLOBAL PROPERTY MIKROJS_TOOLCHAIN_PREFIX)
    get_property(scripts_dir GLOBAL PROPERTY MIKROJS_SCRIPTS_DIR)
    idf_build_get_property(project_name PROJECT_NAME)
    idf_build_get_property(target IDF_TARGET)
    add_custom_command(
        TARGET "${project_name}.elf" POST_BUILD
        COMMAND node "${scripts_dir}/generate-symbol-map.js"
            "$<TARGET_FILE:${project_name}.elf>"
            "${CMAKE_BINARY_DIR}/${project_name}.symbols.json"
            "${tc_prefix}"
            "${target}"
        BYPRODUCTS "${CMAKE_BINARY_DIR}/${project_name}.symbols.json"
        COMMENT "Generating symbol map for panic-trace decoding"
        VERBATIM
    )
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
    CALL _mik_install_symbol_map_hook)
