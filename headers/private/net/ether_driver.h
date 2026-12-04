/*
 * Copyright 2007, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _ETHER_DRIVER_H
#define _ETHER_DRIVER_H

/*! Standard ethernet driver interface */


#include <Drivers.h>


/* ioctl() opcodes a driver should support */
enum {
	ETHER_GETADDR = B_DEVICE_OP_CODES_END,
		/* get ethernet address (required) */
	ETHER_INIT,								/* (obsolete) */
	ETHER_NONBLOCK,							/* change non blocking mode (int *) */
	ETHER_ADDMULTI,							/* add multicast address */
	ETHER_REMMULTI,							/* remove multicast address */
	ETHER_SETPROMISC,						/* set promiscuous mode (int *) */
	ETHER_GETFRAMESIZE,						/* get frame size (required) (int *) */
	ETHER_SET_LINK_STATE_SEM,
		/* pass over a semaphore to release on link state changes (sem_id *) */
	ETHER_GET_LINK_STATE,
		/* get line speed, quality, duplex mode, etc. (ether_link_state_t *) */

	ETHER_SEND_NET_BUFFER,					/* send a net_buffer */
	ETHER_RECEIVE_NET_BUFFER,				/* receive a net_buffer */
	ETHER_GET_OFFLOAD,
		/* what the device computes for the stack (uint32 *, ETHER_OFFLOAD_*) */
	ETHER_RECEIVE_NET_BUFFERS,
		/* receive several net_buffers at once (ether_receive_batch *) */
	ETHER_LOOPBACK_TEST,
		/* frames through the device's own loopback, compared when they come
		   back (ether_loopback_test *), see below */
};

/* ETHER_RECEIVE_NET_BUFFERS: waits for one frame like ETHER_RECEIVE_NET_BUFFER,
   then also returns the frames that are already there, up to count */
typedef struct ether_receive_batch {
	struct net_buffer**	buffers;
	uint32				count;	/* in: room in buffers, out: returned */
} ether_receive_batch;

/* ETHER_GET_OFFLOAD */
#define ETHER_OFFLOAD_TX_CHECKSUM_IPV4	0x01
	/* TCP and UDP checksums over IPv4 when sending (net_buffers flagged
	   NET_BUFFER_L4_CHECKSUM_OFFLOAD, with the pseudo header sum in the
	   checksum field) */
#define ETHER_OFFLOAD_TCP_SEGMENTATION_IPV4	0x02
	/* TCP segments over IPv4 of up to 64000 bytes (net_buffers flagged
	   NET_BUFFER_SEGMENTATION_OFFLOAD, see there) */


/* ETHER_LOOPBACK_TEST: a test of the data path without a cable or partner,
   for drivers that have a loopback (others: B_NOT_SUPPORTED). The device is
   put into the loopback, sends "count" frames of "frame_size" bytes to
   itself, and the frames that come back are compared with what was sent
   (the stack gets none of them meanwhile); then its normal link is back,
   all within the call. Asked of the device (/dev/net/...) when nothing else
   has it open, else of a socket (AF_INET, SOCK_DGRAM) with the interface's
   name first, like an ifreq.
   The frames: own address to own address; IPv4 and TCP (192.0.2.1:9 to
   192.0.2.2:9, never delivered) when frame_size is at least 66 bytes, else
   ether type 0x88b5; the payload a pattern of the frame's number. */
#define ETHER_LOOPBACK_MAC				1	/* the MAC's internal loopback */
#define ETHER_LOOPBACK_PHY				2	/* the PHY's (MII control bit 14) */

#define ETHER_LOOPBACK_TX_CHECKSUM		0x01
	/* the device computes the IPv4 and TCP checksums */
#define ETHER_LOOPBACK_BAD_CHECKSUM		0x02
	/* every frame's TCP checksum is wrong: received ones must not be
	   reported valid */

typedef struct ether_loopback_test {
	char		name[32];		/* IF_NAMESIZE: the interface, for a socket */
	uint32		mode;			/* ETHER_LOOPBACK_MAC or _PHY */
	uint32		flags;			/* ETHER_LOOPBACK_* */
	uint32		frame_size;		/* 60 to the device's frame size, without FCS */
	uint32		count;			/* frames to send */
	uint32		window;			/* frames on the way at most (1: one by one) */
	uint32		timeout;		/* ms to wait for a frame */

	/* results */
	uint32		sent;
	uint32		send_errors;
	uint32		received;		/* frames of this test that came back */
	uint32		mismatched;		/* of these, not what was sent */
	uint32		duplicates;		/* received twice */
	uint32		out_of_order;
	uint32		foreign;		/* other frames that came in meanwhile */
	uint32		ip_checksum_valid;	/* the device said: IPv4 header good */
	uint32		l4_checksum_valid;	/* the device said: TCP checksum good */
	uint32		l4_checksum_reported;	/* the device computed one */
	int32		first_mismatch;	/* frame number, or -1 */
	int32		first_mismatch_offset;	/* its first byte that differs */
	uint32		link_events;	/* the driver's, during the loopback */
	uint32		phy_control;	/* the PHY's BMCR and BMSR in the loopback */
	uint32		phy_status;
	uint32		phy_control_after;	/* and after it, with its advertisement */
	uint32		phy_advertise_after;	/* (ANAR) and 1000BASE-T control */
	uint32		phy_gigabit_after;
	bigtime_t	elapsed;		/* first frame sent to last received, us */
} ether_loopback_test;


/* ETHER_GETADDR - MAC address */
typedef struct ether_address {
	uint8	ebyte[6];
} ether_address_t;

/* ETHER_GETLINKSTATE */
typedef struct ether_link_state {
	uint32	media;		/* as specified in net/if_media.h */
	uint32  quality;	/* in one tenth of a percent */
	uint64	speed;		/* in bit/s */
} ether_link_state_t;

#endif	/* _ETHER_DRIVER_H */
