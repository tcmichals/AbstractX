#ifndef _LWIPOPTS_H
#define _LWIPOPTS_H

// @impl [SPEC-PICO-TRACE-01] targets/pico2w_rp2350/SPECIFICATION.md (pool sizes)

// Common settings used for Pico W / Pico 2 W in NO_SYS mode.
// Starting point: lwipopts_examples_common.h of raspberrypi/pico-examples (BSD-3-Clause,
// Raspberry Pi (Trading) Ltd.); pool sizes and windows changed for [SPEC-PICO-NET-*].
#define NO_SYS                      1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0

#define MEM_LIBC_MALLOC             0
#define MEM_ALIGNMENT               4
#define MEM_SIZE                    4000
#define MEMP_NUM_TCP_SEG            32
#define MEMP_NUM_ARP_QUEUE          10
#define PBUF_POOL_SIZE              24

#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_RAW                    1
#define LWIP_UDP                    1
#define LWIP_TCP                    1

#define TCP_MSS                     1460
#define TCP_WND                     (8 * TCP_MSS)
#define TCP_SND_BUF                 (8 * TCP_MSS)
#define TCP_SND_QUEUELEN            ((4 * (TCP_SND_BUF) + (TCP_MSS - 1))/(TCP_MSS))

#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_DHCP                   1
#define LWIP_DNS                    1

#define LWIP_CHKSUM_ALGORITHM       3
#define LWIP_STATS                  0
#define LWIP_DEBUG                  0

#endif // _LWIPOPTS_H
