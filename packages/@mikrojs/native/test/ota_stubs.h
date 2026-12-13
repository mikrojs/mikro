#pragma once

#include <cstdint>

/* Controls for the build-install stand-in in ota_stubs.cpp. */
extern bool g_ota_stub_install_ok;
extern int g_ota_stub_installs;
/* What the SHA-256 stand-in reports for any file; NULL fails the read. */
extern const char* g_ota_stub_sha;

/* Answers the native HTTP requests when set; unset, no request ever answers. */
struct MIKHttpNativeSink;
using MIKHttpStubFn = uint32_t (*)(const MIKHttpNativeSink* sink);
extern MIKHttpStubFn g_ota_stub_http;
