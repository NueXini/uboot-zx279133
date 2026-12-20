/* SPDX-License-Identifier: GPL-2.0+ */

#ifndef __NET_HTTPD_H__
#define __NET_HTTPD_H__

#include <linux/errno.h>
#include <linux/types.h>

struct netif;

int uboot_httpd_start(bool with_dhcp);
bool uboot_httpd_is_running(void);

#if CONFIG_IS_ENABLED(CMD_HTTPD)
struct netif *uboot_httpd_netif(void);
#else
static inline struct netif *uboot_httpd_netif(void)
{
	return NULL;
}
#endif

/*
 * Validate the complete uploaded image and board compatibility, then RAM boot.
 * HTTP releases its LMB reservation immediately before this synchronous call.
 * Reserve the image before validation that may schedule or otherwise reenter
 * event processing. Halt network DMA after validation and before booting; take
 * any boot-allocation snapshot after stopping DMA so it cannot restore a pool
 * released by the network driver. On return, restore the same network device,
 * preserving the existing lwIP netif and reference count, and release hook-owned
 * reservations.
 * Every return invalidates the HTTP upload; retry by uploading again.
 */
int board_httpd_boot_uploaded(ulong addr, size_t size);

#if CONFIG_IS_ENABLED(HTTPD_DHCP_SERVER)
int uboot_httpd_dhcp_start(struct netif *netif);
void uboot_httpd_dhcp_stop(void);
#else
static inline int uboot_httpd_dhcp_start(struct netif *netif)
{
	return -ENOSYS;
}

static inline void uboot_httpd_dhcp_stop(void)
{
}
#endif

#endif
