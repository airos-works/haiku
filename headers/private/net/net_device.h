/*
 * Copyright 2006-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef NET_DEVICE_H
#define NET_DEVICE_H


#include <net/if.h>

#include <module.h>


typedef struct net_buffer net_buffer;


struct net_hardware_address {
	uint8	data[64];
	uint8	length;
};

typedef struct net_device {
	struct net_device_module_info* module;

	char	name[IF_NAMESIZE];
	uint32	index;
	uint32	flags;		// IFF_LOOPBACK, ...
	uint32	type;		// IFT_ETHER, ...
	size_t	mtu;
	uint32	media;
	uint64	link_speed;
	uint32	link_quality;
	size_t	header_length;

	struct net_hardware_address address;

	struct ifreq_stats stats;

	uint32	offload;	// NET_DEVICE_OFFLOAD_*
} net_device;

// net_device::offload
#define NET_DEVICE_OFFLOAD_TX_CHECKSUM_IPV4	0x01
	// computes TCP and UDP checksums over IPv4 when sending
#define NET_DEVICE_OFFLOAD_TCP_SEGMENTATION_IPV4	0x02
	// cuts TCP segments over IPv4 of up to NET_DEVICE_MAX_OFFLOAD_SIZE bytes
	// into MTU-sized ones
#define NET_DEVICE_MAX_OFFLOAD_SIZE	64000
#define NET_DEVICE_COUNTS_SENT	0x04
	// releases the net_send_account of a buffer when the frame was sent, so
	// that a sender can see how much waits in the device


struct net_device_module_info {
	struct module_info info;

	status_t	(*init_device)(const char* name, net_device** _device);
	status_t	(*uninit_device)(net_device* device);

	status_t	(*up)(net_device* device);
	void		(*down)(net_device* device);

	status_t	(*control)(net_device* device, int32 op, void* argument,
					size_t length);

	status_t	(*send_data)(net_device* device, net_buffer* buffer);
	status_t	(*receive_data)(net_device* device, net_buffer** _buffer);

	status_t	(*set_mtu)(net_device* device, size_t mtu);
	status_t	(*set_promiscuous)(net_device* device, bool promiscuous);
	status_t	(*set_media)(net_device* device, uint32 media);

	status_t	(*add_multicast)(net_device* device,
					const struct sockaddr* address);
	status_t	(*remove_multicast)(net_device* device,
					const struct sockaddr* address);

	status_t	(*receive_data_batch)(net_device* device, net_buffer** buffers,
					uint32 maxCount, uint32* _count);
		// optional: waits for one buffer like receive_data(), then also
		// returns those already there, up to maxCount; B_NOT_SUPPORTED
		// (without waiting) when the device cannot

	void		(*reclaim_sent)(net_device* device);
		// optional, for NET_DEVICE_COUNTS_SENT: looks for frames that were
		// sent meanwhile. Many drivers only do that when they send the next.
};


#endif	// NET_DEVICE_H
