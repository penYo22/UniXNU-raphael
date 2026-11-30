/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _SYS_HAKIOS_LOC_H_
#define _SYS_HAKIOS_LOC_H_
struct hakios_qrtr_ops;
/* Raphael only. Does not open a port or request a position. */
void hakios_loc_configure(const struct hakios_qrtr_ops *transport);
/* QRTR owner thread, once per link loop outside qrtr_calling. Never waits. */
void hakios_loc_poll(void);
/* QRTR owner thread before it stops/rebuilds. Old sessions are never resumed. */
void hakios_loc_transport_down(void);
#endif
