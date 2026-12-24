/*
 * Copyright 2007-2009, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2007, Hugo Santos. All Rights Reserved.
 * Copyright 2004, Marcus Overhagen. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


#include "device.h"

#include <stdlib.h>
#include <sys/sockio.h>

#include <Drivers.h>
#include <ether_driver.h>
#include <netinet/in.h>


/* A driver's glue opts in to transmit checksum offload by defining this as
 * non-zero: most drivers' checksum code was never used on Haiku, and some
 * chips have errata there, so a driver only gets checksum requests once it
 * was tested with them. */
extern int __haiku_tx_checksum_offload __attribute__((weak));
/* Likewise for TCP segmentation offload (CSUM_IP_TSO). The checksum field of
 * such a segment holds the pseudo header sum with the length of the whole
 * segment (see NET_BUFFER_SEGMENTATION_OFFLOAD), not FreeBSD's convention. */
extern int __haiku_tcp_segmentation_offload __attribute__((weak));
#include <kernel.h>
#include <net_buffer.h>

#include <compat/sys/haiku-module.h>

#include <compat/sys/bus.h>
#include <compat/sys/mbuf.h>
#include <compat/net/ethernet.h>
#include <compat/net/if_media.h>


static status_t
compat_open(const char *name, uint32 flags, void **cookie)
{
	struct ifnet *ifp;
	struct ifreq ifr;
	int i;
	status_t status;

	for (i = 0; i < MAX_DEVICES; i++) {
		if (gDevices[i] != NULL && (gDevices[i]->flags & DEVICE_GONE) == 0
			&& !strcmp(gDevices[i]->device_name, name))
			break;
	}

	if (i == MAX_DEVICES)
		return B_ERROR;

	ifp = gDevices[i];
	if_printf(ifp, "compat_open(0x%" B_PRIx32 ")\n", flags);

	if (atomic_or(&ifp->open_count, 1))
		return B_BUSY;

	IFF_LOCKGIANT(ifp);

	if (ifp->if_init != NULL)
		ifp->if_init(ifp->if_softc);

	if (!HAIKU_DRIVER_REQUIRES(FBSD_WLAN_FEATURE)) {
		ifp->if_flags &= ~IFF_UP;
		ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);

		memset(&ifr, 0, sizeof(ifr));
		ifr.ifr_media = IFM_MAKEWORD(IFM_ETHER, IFM_AUTO, 0, 0);
		status = ifp->if_ioctl(ifp, SIOCSIFMEDIA, (caddr_t)&ifr);
		if (status != B_OK) {
			ifr.ifr_media = IFM_MAKEWORD(IFM_ETHER, IFM_10_T, 0, 0);
			status = ifp->if_ioctl(ifp, SIOCSIFMEDIA, (caddr_t)&ifr);
		}
	}

	ifp->if_flags |= IFF_UP;
	ifp->flags &= ~DEVICE_CLOSED;
	ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);

	IFF_UNLOCKGIANT(ifp);

	*cookie = ifp;
	return B_OK;
}


static status_t
compat_close(void *cookie)
{
	struct ifnet *ifp = cookie;

	if_printf(ifp, "compat_close()\n");
	IFF_LOCKGIANT(ifp);

	atomic_or(&ifp->flags, DEVICE_CLOSED);

	if (!HAIKU_DRIVER_REQUIRES(FBSD_WLAN_FEATURE)) {
		// Stop the NIC (wlan_close does this for WLAN) and drop unread frames.
		// Not one that was unplugged: there is nothing left to stop.
		if ((ifp->flags & DEVICE_GONE) == 0) {
			ifp->if_flags &= ~IFF_UP;
			ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);
		}
		IF_DRAIN(&ifp->receive_queue);
	}

	wlan_close(cookie);

	release_sem_etc(ifp->receive_sem, 1, B_RELEASE_ALL);

	IFF_UNLOCKGIANT(ifp);
	return B_OK;
}


static status_t
compat_free(void *cookie)
{
	struct ifnet *ifp = cookie;

	if_printf(ifp, "compat_free()\n");

	// TODO: empty out the send queue

	atomic_and(&ifp->open_count, 0);

	if ((ifp->flags & DEVICE_GONE) != 0) {
		// the hardware went away: let the device go now that the stack is
		// done with it (that frees the interface)
		_fbsd_detach_gone_devices();
	}
	return B_OK;
}


static net_buffer *
mbuf_to_net_buffer(struct mbuf *mb)
{
	net_buffer *buffer = gBufferModule->create(0);
	if (buffer == NULL)
		return NULL;

	for (struct mbuf *m = mb; m != NULL; m = m->m_next) {
		if (gBufferModule->append(buffer, mtod(m, void *), m->m_len) != B_OK) {
			gBufferModule->free(buffer);
			return NULL;
		}
	}

	if ((mb->m_pkthdr.csum_flags & CSUM_L3_VALID) != 0)
		buffer->buffer_flags |= NET_BUFFER_L3_CHECKSUM_VALID;
	if ((mb->m_pkthdr.csum_flags & CSUM_L4_VALID) != 0)
		buffer->buffer_flags |= NET_BUFFER_L4_CHECKSUM_VALID;
	return buffer;
}


static status_t
compat_receive(void *cookie, net_buffer **_buffer)
{
	struct ifnet *ifp = cookie;
	uint32 semFlags = B_CAN_INTERRUPT;
	status_t status;
	struct mbuf *mb;

	//if_printf(ifp, "compat_receive(%p)\n", _buffer);

	if ((ifp->flags & DEVICE_GONE) != 0)
		return B_DEVICE_NOT_FOUND;
	if ((ifp->flags & DEVICE_CLOSED) != 0)
		return B_INTERRUPTED;

	if (ifp->flags & DEVICE_NON_BLOCK)
		semFlags |= B_RELATIVE_TIMEOUT;

	do {
		status = acquire_sem_etc(ifp->receive_sem, 1, semFlags, 0);
		if ((ifp->flags & DEVICE_GONE) != 0)
			return B_DEVICE_NOT_FOUND;
		if ((ifp->flags & DEVICE_CLOSED) != 0)
			return B_INTERRUPTED;

		if (status != B_OK)
			return status;

		IF_DEQUEUE(&ifp->receive_queue, mb);
	} while (mb == NULL);

	net_buffer *buffer = mbuf_to_net_buffer(mb);
	m_freem(mb);
	if (buffer == NULL)
		return B_NO_MEMORY;

	*_buffer = buffer;
	return B_OK;
}


/*!	Like compat_receive(), but after the first frame also takes the frames
	that are already queued, up to \a batch->count, with one semaphore and
	one queue lock round for all of them (airos-works/haiku#123).
*/
static status_t
compat_receive_batch(void *cookie, ether_receive_batch *batch)
{
	struct ifnet *ifp = cookie;
	uint32 semFlags = B_CAN_INTERRUPT;
	uint32 room = batch->count;
	struct mbuf *chain[64];
	int32 count = 0;

	batch->count = 0;
	if (room == 0)
		return B_BAD_VALUE;
	if (room > B_COUNT_OF(chain))
		room = B_COUNT_OF(chain);

	if ((ifp->flags & DEVICE_GONE) != 0)
		return B_DEVICE_NOT_FOUND;
	if ((ifp->flags & DEVICE_CLOSED) != 0)
		return B_INTERRUPTED;
	if (ifp->flags & DEVICE_NON_BLOCK)
		semFlags |= B_RELATIVE_TIMEOUT;

	do {
		status_t status = acquire_sem_etc(ifp->receive_sem, 1, semFlags, 0);
		if ((ifp->flags & DEVICE_GONE) != 0)
			return B_DEVICE_NOT_FOUND;
		if ((ifp->flags & DEVICE_CLOSED) != 0)
			return B_INTERRUPTED;
		if (status != B_OK)
			return status;

		// the frames queued meanwhile, without waiting
		int32 units = 1, available = 0;
		if (get_sem_count(ifp->receive_sem, &available) == B_OK
			&& available > 0) {
			int32 more = min_c(available, (int32)room - 1);
			if (more > 0 && acquire_sem_etc(ifp->receive_sem, more,
					B_RELATIVE_TIMEOUT, 0) == B_OK)
				units += more;
		}

		IF_LOCK(&ifp->receive_queue);
		while (count < units) {
			struct mbuf *mb;
			_IF_DEQUEUE(&ifp->receive_queue, mb);
			if (mb == NULL)
				break;
			chain[count++] = mb;
		}
		IF_UNLOCK(&ifp->receive_queue);
	} while (count == 0);

	uint32 returned = 0;
	for (int32 i = 0; i < count; i++) {
		net_buffer *buffer = mbuf_to_net_buffer(chain[i]);
		m_freem(chain[i]);
		if (buffer == NULL) {
			if_inc_counter(ifp, IFCOUNTER_IQDROPS, 1);
			continue;
		}
		batch->buffers[returned++] = buffer;
	}

	batch->count = returned;
	return returned > 0 ? B_OK : B_NO_MEMORY;
}


typedef struct send_account_tag {
	struct m_tag			tag;
	net_send_account		*account;
	uint32					charge;
} send_account_tag;

#define SEND_ACCOUNT_TAG_COOKIE	0x68616b75
#define SEND_ACCOUNT_TAG		1


static void
free_send_account_tag(struct m_tag *_tag)
{
	send_account_tag *tag = (send_account_tag *)_tag;
	gBufferModule->release_send_account(tag->account, tag->charge);
	m_tag_free_default(_tag);
}


/*!	Has the mbuf carry the net_buffer's charge to its sender's account (see
	net_send_account), until the driver frees the frame it sent. An mbuf tag
	stays with the packet when the driver moves its header to another mbuf, and
	a copy of the tag is freed without calling us, so the charge is always
	released exactly once.
*/
static bool
attach_send_account(struct mbuf *mb, net_buffer *buffer)
{
	send_account_tag *tag;
	if (buffer->send_account == NULL)
		return false;

	tag = (send_account_tag *)m_tag_alloc(SEND_ACCOUNT_TAG_COOKIE,
		SEND_ACCOUNT_TAG, sizeof(send_account_tag) - sizeof(struct m_tag),
		M_NOWAIT);
	if (tag == NULL)
		return false;

	tag->account = buffer->send_account;
	tag->charge = buffer->send_charge;
	tag->tag.m_tag_free = free_send_account_tag;
	m_tag_prepend(mb, &tag->tag);
	return true;
}


static status_t
compat_send(void *cookie, net_buffer *buffer)
{
	struct ifnet *ifp = cookie;
	struct mbuf *mb;
	int length = buffer->size;

	//if_printf(ifp, "compat_send(%p, [%lu])\n", buffer, length);

	if ((ifp->flags & DEVICE_GONE) != 0)
		return B_DEVICE_NOT_FOUND;
	if ((ifp->flags & DEVICE_CLOSED) != 0)
		return B_INTERRUPTED;

	bool copied = false;
	if (length > MJUMPAGESIZE) {
		// a jumbo frame, or a TCP segment for the device to cut up (up to
		// 64 KB): in a chain, since m_get2() has no clusters this large and
		// such frames could not be sent at all
		mb = m_getm2(NULL, length, M_NOWAIT, MT_DATA, M_PKTHDR);
		if (mb == NULL)
			return ENOBUFS;

		int offset = 0;
		for (struct mbuf* m = mb; m != NULL && offset < length;
				m = m->m_next) {
			int space = (m->m_flags & M_EXT) != 0 ? (int)m->m_ext.ext_size
				: ((m->m_flags & M_PKTHDR) != 0 ? (int)MHLEN : (int)MLEN);
			int chunk = min_c(space, length - offset);
			status_t status = gBufferModule->read(buffer, offset,
				mtod(m, void*), chunk);
			if (status != B_OK) {
				m_freem(mb);
				return status;
			}
			m->m_len = chunk;
			offset += chunk;
		}
		if (offset != length) {
			m_freem(mb);
			return E2BIG;
		}
		mb->m_pkthdr.len = length;
		copied = true;
	} else if (length <= MHLEN) {
		mb = m_gethdr(0, MT_DATA);
		if (mb == NULL)
			return ENOBUFS;
	} else {
		mb = m_get2(length, 0, MT_DATA, M_PKTHDR);
		if (mb == NULL)
			return E2BIG;

		length = min_c(length, mb->m_ext.ext_size);
	}

	if (!copied) {
		status_t status = gBufferModule->read(buffer, 0, mtod(mb, void *),
			length);
		if (status != B_OK) {
			m_freem(mb);
			return status;
		}
		mb->m_pkthdr.len = mb->m_len = length;
	}

	if ((buffer->buffer_flags & NET_BUFFER_L4_CHECKSUM_OFFLOAD) != 0) {
		// The stack left the TCP/UDP checksum to the device (it only does so
		// for devices that report it, see ETHER_GET_OFFLOAD); the field holds
		// the pseudo header sum, as FreeBSD's in_pseudo() leaves it.
		const uint8* frame = mtod(mb, const uint8*);
		if (length >= ETHER_HDR_LEN + 20
			&& frame[12] == 0x08 && frame[13] == 0x00
			&& (frame[ETHER_HDR_LEN] >> 4) == 4) {
			uint8 protocol = frame[ETHER_HDR_LEN + 9];
			// Not CSUM_IP: the IP header checksum is already computed, and
			// with CSUM_IP some chips (e1000) add to what is there.
			if (protocol == IPPROTO_TCP
				&& (buffer->buffer_flags & NET_BUFFER_SEGMENTATION_OFFLOAD)
					!= 0) {
				mb->m_pkthdr.csum_flags = CSUM_IP_TSO | CSUM_TCP;
				mb->m_pkthdr.csum_data = 16;
				mb->m_pkthdr.tso_segsz = buffer->segment_size;
			} else if (protocol == IPPROTO_TCP) {
				mb->m_pkthdr.csum_flags = CSUM_TCP;
				mb->m_pkthdr.csum_data = 16;
					// offsetof(struct tcphdr, th_sum)
			} else if (protocol == IPPROTO_UDP) {
				mb->m_pkthdr.csum_flags = CSUM_UDP;
				mb->m_pkthdr.csum_data = 6;
					// offsetof(struct udphdr, uh_sum)
			}
		}
	}

	const bool counted = attach_send_account(mb, buffer);

	IFF_LOCKGIANT(ifp);
	int result = ifp->if_output(ifp, mb, NULL, NULL);
	IFF_UNLOCKGIANT(ifp);

	// (the mbuf is gone by now, whatever the result)
	if (counted)
		buffer->send_account = NULL;
	if (result == 0)
		gBufferModule->free(buffer);
	return result;
}


static status_t
compat_control(void *cookie, uint32 op, void *arg, size_t length)
{
	struct ifnet *ifp = cookie;
	status_t status;

	//if_printf(ifp, "compat_control(op %lu, %p, [%lu])\n", op,
	//	arg, length);

	switch (op) {
		case ETHER_INIT:
			return B_OK;

		case ETHER_GETADDR:
			return user_memcpy(arg, IF_LLADDR(ifp), ETHER_ADDR_LEN);

		case ETHER_NONBLOCK:
		{
			int32 value;
			if (length < 4)
				return B_BAD_VALUE;
			if (user_memcpy(&value, arg, sizeof(int32)) < B_OK)
				return B_BAD_ADDRESS;
			if (value)
				ifp->flags |= DEVICE_NON_BLOCK;
			else
				ifp->flags &= ~DEVICE_NON_BLOCK;
			return B_OK;
		}

		case ETHER_SETPROMISC:
		{
			int32 value;
			if (length < 4)
				return B_BAD_VALUE;
			if (user_memcpy(&value, arg, sizeof(int32)) < B_OK)
				return B_BAD_ADDRESS;
			if (value)
				ifp->if_flags |= IFF_PROMISC;
			else
				ifp->if_flags &= ~IFF_PROMISC;

			IFF_LOCKGIANT(ifp);
			status = ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);
			IFF_UNLOCKGIANT(ifp);
			return status;
		}

		case ETHER_GETFRAMESIZE:
		{
			uint32 frameSize;
			if (length < 4)
				return B_BAD_VALUE;

			const int MTUs[] = {
				ETHERMTU_JUMBO,
				PAGESIZE - (ETHER_HDR_LEN + ETHER_CRC_LEN),
				2290, /* IEEE80211_MTU_MAX */
				0
			};

			// This is (usually) only invoked during initialization to get the
			// maximum frame size. Thus we try a few common possible values,
			// as there is no way to determine what is supported (or required).
			for (int i = 0; MTUs[i] != 0; i++) {
				struct ifreq ifr;
				ifr.ifr_mtu = MTUs[i];
				if (compat_control(cookie, SIOCSIFMTU, &ifr, sizeof(ifr)) == 0)
					break;
			}

			frameSize = ifp->if_mtu + ETHER_HDR_LEN;
			return user_memcpy(arg, &frameSize, 4);
		}

		case ETHER_ADDMULTI:
		case ETHER_REMMULTI:
		{
			struct sockaddr_dl address;

			if ((ifp->if_flags & IFF_MULTICAST) == 0)
				return B_NOT_SUPPORTED;
			if (length != ETHER_ADDR_LEN)
				return B_BAD_VALUE;

			memset(&address, 0, sizeof(address));
			address.sdl_family = AF_LINK;
			if (user_memcpy(LLADDR(&address), arg, ETHER_ADDR_LEN) < B_OK)
				return B_BAD_ADDRESS;

			IFF_LOCKGIANT(ifp);
			if (op == ETHER_ADDMULTI)
				status = if_addmulti(ifp, (struct sockaddr *)&address, NULL);
			else
				status = if_delmulti(ifp, (struct sockaddr *)&address);
			IFF_UNLOCKGIANT(ifp);
			return status;
		}

		case ETHER_GET_LINK_STATE:
		{
			struct ifmediareq mediareq;
			ether_link_state_t state;

			if (length < sizeof(ether_link_state_t))
				return EINVAL;

			if ((ifp->flags & DEVICE_GONE) != 0) {
				// the hardware went away; what it reads tells nothing
				state.media = IFM_ETHER;
				state.speed = 0;
				state.quality = 1000;
				return user_memcpy(arg, &state, sizeof(ether_link_state_t));
			}

			memset(&mediareq, 0, sizeof(mediareq));
			IFF_LOCKGIANT(ifp);
			status = ifp->if_ioctl(ifp, SIOCGIFMEDIA, (caddr_t)&mediareq);
			IFF_UNLOCKGIANT(ifp);
			if (status < B_OK)
				return status;

			state.media = mediareq.ifm_active;
			if ((mediareq.ifm_status & IFM_ACTIVE) != 0)
				state.media |= IFM_ACTIVE;
			state.speed = ifmedia_baudrate(mediareq.ifm_active);
			state.quality = 1000;

			return user_memcpy(arg, &state, sizeof(ether_link_state_t));
		}

		case ETHER_SET_LINK_STATE_SEM:
			if (user_memcpy(&ifp->link_state_sem, arg, sizeof(sem_id)) < B_OK) {
				ifp->link_state_sem = -1;
				return B_BAD_ADDRESS;
			}
			return B_OK;

		case ETHER_GET_OFFLOAD:
		{
			uint32 offload = 0;
			if (&__haiku_tx_checksum_offload != NULL
				&& __haiku_tx_checksum_offload != 0
				&& (ifp->if_capenable & IFCAP_TXCSUM) != 0) {
				offload |= ETHER_OFFLOAD_TX_CHECKSUM_IPV4;
				if (&__haiku_tcp_segmentation_offload != NULL
					&& __haiku_tcp_segmentation_offload != 0
					&& (ifp->if_capenable & IFCAP_TSO4) != 0)
					offload |= ETHER_OFFLOAD_TCP_SEGMENTATION_IPV4;
			}
			offload |= ETHER_COUNTS_SENT;
			if (length < sizeof(offload))
				return B_BAD_VALUE;
			return user_memcpy(arg, &offload, sizeof(offload));
		}

		case ETHER_RECLAIM_SENT:
			if ((ifp->flags & (DEVICE_GONE | DEVICE_CLOSED)) != 0)
				return B_DEV_NOT_READY;
			if (ifp->if_reclaim_sent != NULL) {
				IFF_LOCKGIANT(ifp);
				ifp->if_reclaim_sent(ifp);
				IFF_UNLOCKGIANT(ifp);
			}
			return B_OK;

		case ETHER_SEND_NET_BUFFER:
			if (arg == NULL || length == 0)
				return B_BAD_DATA;
			if (!IS_KERNEL_ADDRESS(arg))
				return B_BAD_ADDRESS;
			return compat_send(cookie, (net_buffer*)arg);

		case ETHER_RECEIVE_NET_BUFFER:
			if (arg == NULL || length == 0)
				return B_BAD_DATA;
			if (!IS_KERNEL_ADDRESS(arg))
				return B_BAD_ADDRESS;
			return compat_receive(cookie, (net_buffer**)arg);

		case ETHER_RECEIVE_NET_BUFFERS:
		{
			ether_receive_batch *batch = (ether_receive_batch *)arg;
			if (arg == NULL || length < sizeof(ether_receive_batch))
				return B_BAD_DATA;
			if (!IS_KERNEL_ADDRESS(arg) || !IS_KERNEL_ADDRESS(batch->buffers))
				return B_BAD_ADDRESS;
			return compat_receive_batch(cookie, batch);
		}

		case SIOCGIFSTATS:
		{
			struct ifreq_stats stats;
			stats.receive.packets = ifp->if_data.ifi_ipackets;
			stats.receive.errors = ifp->if_data.ifi_ierrors;
			stats.receive.bytes = ifp->if_data.ifi_ibytes;
			stats.receive.multicast_packets = ifp->if_data.ifi_imcasts;
			stats.receive.dropped = ifp->if_data.ifi_iqdrops;
			stats.send.packets = ifp->if_data.ifi_opackets;
			stats.send.errors = ifp->if_data.ifi_oerrors;
			stats.send.bytes = ifp->if_data.ifi_obytes;
			stats.send.multicast_packets = ifp->if_data.ifi_omcasts;
			stats.send.dropped = ifp->if_data.ifi_oqdrops;
			stats.collisions = ifp->if_data.ifi_collisions;
			memcpy(arg, &stats, sizeof(stats));
			return B_OK;
		}

		case SIOCSIFFLAGS:
		case SIOCSIFMEDIA:
		case SIOCSIFMTU:
		{
			IFF_LOCKGIANT(ifp);
			status = ifp->if_ioctl(ifp, op, (caddr_t)arg);
			IFF_UNLOCKGIANT(ifp);
			return status;
		}
	}

	return wlan_control(cookie, op, arg, length);
}


device_hooks gDeviceHooks = {
	compat_open,
	compat_close,
	compat_free,
	compat_control,
	NULL,
	NULL,
};
