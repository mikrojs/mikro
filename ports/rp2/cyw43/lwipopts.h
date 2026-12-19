/* lwIP for the Pico 2 W: threaded (NO_SYS=0) on FreeRTOS, sized for a
 * firmware whose heap belongs mostly to JavaScript. */
#pragma once

/* Before lwIP's headers, so lwIP uses newlib's O_NONBLOCK and F_* values. */
#include <fcntl.h>
#include <stdint.h>

#define NO_SYS 0
#define LWIP_TIMEVAL_PRIVATE 0

/* errno values from newlib, not lwIP's own copy. The SDK's lwIP library
 * defines LWIP_PROVIDE_ERRNO on the command line. */
#undef LWIP_PROVIDE_ERRNO
#define LWIP_ERRNO_STDINCLUDE 1

/* All lwIP memory comes from malloc and nothing from static pools, so a
 * firmware that never starts WiFi keeps that RAM for JavaScript. The cost:
 * the MEMP_NUM_* counts are no longer caps. What bounds memory instead is the
 * TCP window and the receive mailboxes below. lwIP takes the malloc lock
 * outside its SYS_ARCH_PROTECT sections (memp.c), so it never blocks with
 * interrupts off. */
#define MEM_LIBC_MALLOC 1
#define MEMP_MEM_MALLOC 1
#define MEM_ALIGNMENT 4

#define LWIP_IPV4 1
/* mikro/udp binds dual-stack sockets by default, as on ESP32. */
#define LWIP_IPV6 1
#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_ICMP 1
#define LWIP_UDP 1
#define LWIP_TCP 1
#define LWIP_DHCP 1
#define LWIP_DNS 1
/* Multicast groups for mikro/udp's joinMulticastGroup(). */
#define LWIP_IGMP 1
/* The ACD probe delays each DHCP bind by seconds. */
#define LWIP_DHCP_DOES_ACD_CHECK 0

/* Static arrays, present whether or not WiFi is used. */
#define ARP_TABLE_SIZE 4
#define LWIP_ND6_NUM_NEIGHBORS 4
#define LWIP_ND6_NUM_DESTINATIONS 4
/* Also the number of lookups in flight: fetch runs up to 4 requests at once. */
#define DNS_TABLE_SIZE 4
/* Sizes the socket table (sockets.c), which is also static. A full HTTP
 * server holds 8 (listener and 7 connections); ESP32 has LWIP_MAX_SOCKETS 10. */
#define MEMP_NUM_NETCONN 10
/* The HTTP server sets SO_REUSEADDR, so the next app can bind its port while
 * closed connections sit in TIME_WAIT. ESP32 has CONFIG_LWIP_SO_REUSE. */
#define SO_REUSE 1

/* BSD sockets under their POSIX names as real functions, not macros.
 * close/read/write/fcntl stay newlib's: fs/rp2_fs_posix.cpp passes socket
 * fds on to lwIP, and socket() fails with ENETDOWN until WiFi has started
 * lwIP (net/rp2_sockets.cpp). */
#define LWIP_SOCKET 1
#define LWIP_COMPAT_SOCKETS 2
#define LWIP_POSIX_SOCKETS_IO_NAMES 0
/* Socket fds start above the fs layer's file fds (3-10). */
#define LWIP_SOCKET_OFFSET 16

/* mikro/sntp (sntp/mik_sntp_rp2.cpp) */
#define SNTP_SERVER_DNS 1
#define SNTP_MAX_SERVERS 3
#define SNTP_STARTUP_DELAY 0
#ifdef __cplusplus
extern "C"
#endif
void mik__rp2_sntp_set_time(uint32_t sec, uint32_t us);
#define SNTP_SET_SYSTEM_TIME_US(sec, us) mik__rp2_sntp_set_time((sec), (us))

/* One TCP connection buffers at most 4 segments each way (about 6 KB). */
#define TCP_MSS 1460
#define TCP_WND (4 * TCP_MSS)
#define TCP_SND_BUF (4 * TCP_MSS)
#define TCP_SND_QUEUELEN ((4 * TCP_SND_BUF + TCP_MSS - 1) / TCP_MSS)
/* A closed fetch connection holds its pcb in TIME_WAIT for 2 * MSL; 12 s
 * instead of 2 minutes, as the ESP32 firmware sets (CONFIG_LWIP_TCP_MSL). */
#define TCP_MSL 6000

#define LWIP_NETIF_HOSTNAME 1
/* Link and address changes reach the WiFi module through one callback. */
#define LWIP_NETIF_EXT_STATUS_CALLBACK 1
/* The cyw43 driver sends a frame from one contiguous buffer. */
#define LWIP_NETIF_TX_SINGLE_PBUF 1
/* Traffic to the device's own address or 127.0.0.1 (an app fetching its own
 * HTTP server) loops back inside lwIP instead of going out on WiFi, as on
 * ESP32 (CONFIG_LWIP_NETIF_LOOPBACK, 8 queued packets). */
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_LOOPBACK_MAX_PBUFS 8

/* Received frames go through lwIP in the cyw43 task, which already holds the
 * core lock, instead of queueing for the tcpip thread. The tcpip thread then
 * only runs timers and API calls. */
#define LWIP_TCPIP_CORE_LOCKING 1
#define LWIP_TCPIP_CORE_LOCKING_INPUT 1
/* Bytes. Priorities: JS task 1, USB 2, tcpip 3, cyw43 4. */
#define TCPIP_THREAD_STACKSIZE 3072
#define TCPIP_THREAD_PRIO 3
#define TCPIP_MBOX_SIZE 8
#define DEFAULT_TCP_RECVMBOX_SIZE 8
#define DEFAULT_UDP_RECVMBOX_SIZE 8
#define DEFAULT_ACCEPTMBOX_SIZE 4

#define LWIP_STATS 0
