/* socket() before WiFi has started lwIP would take lwIP's core lock before
 * it exists, so the linker (--wrap=socket) routes calls through here. */

#include <cerrno>

#include "rp2_cyw43.h"

extern "C" int __real_socket(int domain, int type, int protocol);

extern "C" int __wrap_socket(int domain, int type, int protocol) {
    if (!mik__rp2_cyw43_lwip_up()) {
        errno = ENETDOWN;
        return -1;
    }
    return __real_socket(domain, type, protocol);
}
