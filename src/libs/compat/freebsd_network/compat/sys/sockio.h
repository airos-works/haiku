/*
 * Copyright 2007-2009 Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FBSD_COMPAT_SYS_SOCKIO_H_
#define _FBSD_COMPAT_SYS_SOCKIO_H_


#include <posix/sys/sockio.h>

#include <sys/ioccom.h>


#define SIOCSIFCAP	SIOCSPACKETCAP

#define SIOCSIFLLADDR			8950	/* set linklevel addr */

/* Haiku: a driver's loopback, for ETHER_LOOPBACK_TEST (struct
 * if_loopback_request *); drivers that have none answer EINVAL. */
#define SIOCSIFLOOPBACK			8990

#define IF_LOOPBACK_NONE		0	/* the normal link (back to it) */
#define IF_LOOPBACK_MAC			1	/* inside the MAC */
#define IF_LOOPBACK_PHY			2	/* in the PHY (MII BMCR bit 14) */

struct if_loopback_request {
	int			mode;			/* IF_LOOPBACK_* */
	int			seconds;		/* the mode ends by itself after these */
	unsigned	link_events;	/* out, at IF_LOOPBACK_NONE: link events meanwhile */
	unsigned	phy_control;	/* out: the PHY's BMCR and BMSR, if any */
	unsigned	phy_status;
	unsigned	phy_advertise;	/* out, at IF_LOOPBACK_NONE: its ANAR and */
	unsigned	phy_gigabit;	/* 1000BASE-T control (registers 4 and 9) */
};

#endif
