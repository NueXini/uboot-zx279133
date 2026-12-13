/* SPDX-License-Identifier: eCos-2.0 */
/*
 *==========================================================================
 *
 *      xyzModem.h
 *
 *      RedBoot stream handler for xyzModem protocol
 *
 *==========================================================================
 *#####DESCRIPTIONBEGIN####
 *
 * Author(s):    gthomas
 * Contributors: gthomas
 * Date:         2000-07-14
 * Purpose:
 * Description:
 *
 * This code is part of RedBoot (tm).
 *
 *####DESCRIPTIONEND####
 *
 *==========================================================================
 */

#ifndef _XYZMODEM_H_
#define _XYZMODEM_H_

#include <linux/delay.h>
#include <linux/types.h>

#define xyzModem_xmodem 1
#define xyzModem_ymodem 2
/* Don't define this until the protocol support is in place */
/*#define xyzModem_zmodem 3 */

#define xyzModem_access   -1
#define xyzModem_noZmodem -2
#define xyzModem_timeout  -3
#define xyzModem_eof      -4
#define xyzModem_cancel   -5
#define xyzModem_frame    -6
#define xyzModem_cksum    -7
#define xyzModem_sequence -8

#define xyzModem_close 1
#define xyzModem_abort 2

#define CYGNUM_CALL_IF_SET_COMM_ID_QUERY_CURRENT
#define CYGACC_CALL_IF_SET_CONSOLE_COMM(x)

#define diag_vprintf vprintf
#define diag_printf printf
#define diag_vsprintf vsprintf

#define CYGACC_CALL_IF_DELAY_US(x) udelay(x)

typedef struct {
    char *filename;
    int   mode;
    int   chan;
} connection_info_t;

int   xyzModem_stream_open(connection_info_t *info, int *err);
void  xyzModem_stream_close(int *err);
void  xyzModem_stream_terminate(bool method, int (*getc)(void));
int   xyzModem_stream_read(char *buf, int size, int *err);
char *xyzModem_error(int err);

/**
 * ymodem_receive() - Receive one file into a bounded, free DRAM region
 * @addr: Cache-aligned destination address
 * @maxsize: Cache-aligned receive buffer size in bytes
 * @size: Returns the received file size, or zero on failure
 *
 * The buffer is reserved through LMB during reception and released on return.
 * No bytes beyond @maxsize are copied. Empty or failed transfers are rejected.
 * Clears image_load_addr and filesize on entry; publishes both on success.
 * Also updates EFI boot-device state on success when CONFIG_CMD_BOOTEFI is set.
 * Available with CONFIG_CMD_LOADB; requires CONFIG_LMB.
 *
 * Return: 0 on success, negative error code on failure
 */
int ymodem_receive(ulong addr, ulong maxsize, ulong *size);

#endif /* _XYZMODEM_H_ */
