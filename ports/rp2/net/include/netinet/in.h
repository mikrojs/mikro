/* lwIP's POSIX compat headers have no netinet/in.h; sockaddr_in and friends
 * come from lwip/sockets.h. */
#pragma once

#include "lwip/sockets.h"
