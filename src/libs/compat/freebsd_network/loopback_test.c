/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	ETHER_LOOPBACK_TEST: the data path of a device tried without a cable. The
	driver puts its device into a loopback of its own (SIOCSIFLOOPBACK: the
	MAC's or the PHY's), frames are sent the way the stack's are and taken
	off ether_input() before the stack sees them, compared with what was
	sent, and the driver's normal link is restored, all within one call.
*/


#include "device.h"

#include <stdlib.h>
#include <string.h>
#include <sys/sockio.h>

#include <Drivers.h>
#include <ether_driver.h>

#include <compat/sys/haiku-module.h>
#include <compat/sys/mbuf.h>
#include <compat/net/ethernet.h>


#define TEST_MAGIC			0x454c4254	/* "ELBT" */
#define RAW_ETHER_TYPE		0x88b5		/* IEEE 802 local experimental */
#define IP_HEADER_SIZE		20
#define TCP_HEADER_SIZE		20
#define IP_FRAME_HEADERS	(ETHER_HDR_LEN + IP_HEADER_SIZE + TCP_HEADER_SIZE)
#define TEST_HEADER_SIZE	12			/* magic, test, frame number */
#define MIN_TEST_FRAME		60
#define MAX_WINDOW			128
#define MAX_COUNT			10000000


struct loopback_test {
	ether_loopback_test	request;
	uint8				address[ETHER_ADDR_LEN];
	uint32				id;
	bool				ip;				/* IPv4/TCP frames, else raw */
	sem_id				arrived;		/* a frame of this test came back */
	uint8*				expected;		/* the receiving side's */
	uint8*				received;
	uint8*				outgoing;		/* the sending side's */
	uint32				buffer_size;
	uint8*				seen;			/* a bit per frame number */
	int64				last_number;
	bigtime_t			last_arrival;
};


static uint32
sum_bytes(const uint8* data, size_t length, uint32 sum)
{
	for (; length > 1; data += 2, length -= 2)
		sum += ((uint32)data[0] << 8) | data[1];
	if (length > 0)
		sum += (uint32)data[0] << 8;
	return sum;
}


static uint16
fold(uint32 sum)
{
	while ((sum >> 16) != 0)
		sum = (sum & 0xffff) + (sum >> 16);
	return (uint16)sum;
}


static void
put16(uint8* p, uint16 value)
{
	p[0] = value >> 8;
	p[1] = value & 0xff;
}


static void
put32(uint8* p, uint32 value)
{
	put16(p, value >> 16);
	put16(p + 2, value & 0xffff);
}


static uint32
get32(const uint8* p)
{
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8)
		| p[3];
}


/*!	Frame \a number as it must come back (checksums computed here). With
	\a forDevice, as it is handed to the driver instead: with
	ETHER_LOOPBACK_TX_CHECKSUM the IPv4 header checksum is 0 and the TCP
	checksum field holds the pseudo header sum, as FreeBSD's stack leaves
	them for a device (in_pseudo()).
*/
static void
build_frame(struct loopback_test* test, uint32 number, uint8* frame,
	bool forDevice)
{
	const uint32 size = test->request.frame_size;
	uint8* payload;

	memcpy(frame, test->address, ETHER_ADDR_LEN);
	memcpy(frame + ETHER_ADDR_LEN, test->address, ETHER_ADDR_LEN);

	if (test->ip) {
		uint8* ip = frame + ETHER_HDR_LEN;
		uint8* tcp = ip + IP_HEADER_SIZE;

		put16(frame + 12, ETHERTYPE_IP);
		memset(ip, 0, IP_HEADER_SIZE + TCP_HEADER_SIZE);
		ip[0] = 0x45;
		put16(ip + 2, size - ETHER_HDR_LEN);
		put16(ip + 4, number & 0xffff);
		put16(ip + 6, 0x4000);	/* don't fragment */
		ip[8] = 64;
		ip[9] = 6;	/* TCP */
		put32(ip + 12, 0xc0000201);	/* 192.0.2.1 */
		put32(ip + 16, 0xc0000202);	/* 192.0.2.2 */

		put16(tcp, 9);
		put16(tcp + 2, 9);
		put32(tcp + 4, number);
		put32(tcp + 8, 0);
		tcp[12] = (TCP_HEADER_SIZE / 4) << 4;
		tcp[13] = 0x18;	/* PSH, ACK */
		put16(tcp + 14, 65535);

		payload = frame + IP_FRAME_HEADERS;
	} else {
		put16(frame + 12, RAW_ETHER_TYPE);
		payload = frame + ETHER_HDR_LEN;
	}

	put32(payload, TEST_MAGIC);
	put32(payload + 4, test->id);
	put32(payload + 8, number);

	/* the pattern: words of a generator seeded with the frame's number */
	uint32 state = number * 2654435761u + test->id;
	uint8* p = payload + TEST_HEADER_SIZE;
	const uint8* end = frame + size;
	while (p < end) {
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		for (int i = 0; i < 4 && p < end; i++)
			*p++ = (uint8)(state >> (i * 8));
	}

	if (!test->ip)
		return;

	uint8* ip = frame + ETHER_HDR_LEN;
	uint8* tcp = ip + IP_HEADER_SIZE;
	const uint32 tcpLength = size - ETHER_HDR_LEN - IP_HEADER_SIZE;
	uint32 pseudo = sum_bytes(ip + 12, 8, 6 + tcpLength);
	const bool offload = forDevice
		&& (test->request.flags & ETHER_LOOPBACK_TX_CHECKSUM) != 0;

	if (!offload)
		put16(ip + 10, ~fold(sum_bytes(ip, IP_HEADER_SIZE, 0)));

	/* a wrong checksum: a wrong pseudo header sum, which the device, when
	 * it computes the checksum, is given the same way */
	if ((test->request.flags & ETHER_LOOPBACK_BAD_CHECKSUM) != 0)
		pseudo += 0x1234;

	if (offload) {
		/* the device adds the segment to the pseudo header sum */
		put16(tcp + 16, fold(pseudo));
	} else
		put16(tcp + 16, ~fold(sum_bytes(tcp, tcpLength, pseudo)));
}


static struct mbuf*
frame_to_mbuf(const uint8* frame, int length)
{
	struct mbuf* mb = m_getm2(NULL, length, M_NOWAIT, MT_DATA, M_PKTHDR);
	if (mb == NULL)
		return NULL;

	int offset = 0;
	for (struct mbuf* m = mb; m != NULL && offset < length; m = m->m_next) {
		int space = (m->m_flags & M_EXT) != 0 ? (int)m->m_ext.ext_size
			: ((m->m_flags & M_PKTHDR) != 0 ? (int)MHLEN : (int)MLEN);
		int chunk = min_c(space, length - offset);
		memcpy(mtod(m, uint8*), frame + offset, chunk);
		m->m_len = chunk;
		offset += chunk;
	}
	if (offset != length) {
		m_freem(mb);
		return NULL;
	}
	mb->m_pkthdr.len = length;
	return mb;
}


/*!	Called by ether_input() with the receive queue's lock held, for every
	frame while the test runs. Takes them all: the stack gets none.
*/
void
loopback_test_input(struct ifnet* ifp, struct mbuf* m)
{
	struct loopback_test* test = ifp->loopback_test;
	ether_loopback_test* request = &test->request;

	while (m != NULL) {
		struct mbuf* next = m->m_nextpkt;
		m->m_nextpkt = NULL;

		const int length = m->m_pkthdr.len;
		const int payloadOffset = test->ip ? IP_FRAME_HEADERS : ETHER_HDR_LEN;
		bool ours = false;
		uint32 number = 0;

		if (length >= payloadOffset + TEST_HEADER_SIZE
			&& length <= (int)test->buffer_size) {
			m_copydata(m, 0, length, (caddr_t)test->received);
			const uint8* payload = test->received + payloadOffset;
			const uint16 type = (test->received[12] << 8)
				| test->received[13];
			number = get32(payload + 8);
			ours = type == (test->ip ? ETHERTYPE_IP : RAW_ETHER_TYPE)
				&& get32(payload) == TEST_MAGIC
				&& get32(payload + 4) == test->id
				&& number < request->count;
		}

		if (!ours) {
			request->foreign++;
			m_freem(m);
			m = next;
			continue;
		}

		const uint32 flags = m->m_pkthdr.csum_flags;
		if ((flags & CSUM_L3_VALID) != 0)
			request->ip_checksum_valid++;
		if ((flags & CSUM_L4_VALID) != 0) {
			request->l4_checksum_reported++;
			if ((flags & CSUM_PSEUDO_HDR) != 0
				&& m->m_pkthdr.csum_data == 0xffff)
				request->l4_checksum_valid++;
		}

		if ((test->seen[number / 8] & (1 << (number % 8))) != 0)
			request->duplicates++;
		else {
			test->seen[number / 8] |= 1 << (number % 8);
			request->received++;
			if ((int64)number < test->last_number)
				request->out_of_order++;
			test->last_number = number;

			build_frame(test, number, test->expected, false);
			int differs = -1;
			if (length != (int)request->frame_size)
				differs = min_c(length, (int)request->frame_size);
			for (int i = 0; differs < 0 && i < length; i++) {
				if (test->received[i] != test->expected[i])
					differs = i;
			}
			const int field = IP_FRAME_HEADERS - 4;	/* TCP checksum */
			if (differs == field && test->ip
				&& (request->flags & ETHER_LOOPBACK_TX_CHECKSUM) != 0) {
				/* A sum of 0xffff can be sent as 0x0000 or 0xffff, both
				 * right ("negative zero"); a device that computes it may
				 * write the other one. */
				const uint16 got = (test->received[field] << 8)
					| test->received[field + 1];
				const uint16 wanted = (test->expected[field] << 8)
					| test->expected[field + 1];
				if ((uint16)(got ^ wanted) == 0xffff
					&& (got == 0 || wanted == 0)) {
					differs = -1;
					for (int i = field + 2; differs < 0 && i < length; i++) {
						if (test->received[i] != test->expected[i])
							differs = i;
					}
				}
			}
			if (differs >= 0) {
				if (request->mismatched++ == 0) {
					request->first_mismatch = number;
					request->first_mismatch_offset = differs;
					dprintf("loopback test: frame %" B_PRIu32 " (%d bytes) "
						"differs at %d: 0x%02x, sent 0x%02x\n", number, length,
						differs, differs < length ? test->received[differs] : 0,
						differs < (int)request->frame_size
							? test->expected[differs] : 0);
				}
			}
		}

		test->last_arrival = system_time();
		m_freem(m);
		release_sem_etc(test->arrived, 1, B_DO_NOT_RESCHEDULE);
		m = next;
	}
}


static status_t
set_loopback(struct ifnet* ifp, int mode, int seconds,
	struct if_loopback_request* request)
{
	memset(request, 0, sizeof(*request));
	request->mode = mode;
	request->seconds = seconds;

	IFF_LOCKGIANT(ifp);
	int error = ifp->if_ioctl(ifp, SIOCSIFLOOPBACK, (caddr_t)request);
	IFF_UNLOCKGIANT(ifp);
	if (error == EINVAL && mode != IF_LOOPBACK_NONE)
		return B_NOT_SUPPORTED;
	return error;
}


static void
run_test(struct ifnet* ifp, struct loopback_test* test)
{
	ether_loopback_test* request = &test->request;
	uint32 completed = 0;
	bigtime_t start = 0;

	for (uint32 number = 0; number < request->count; number++) {
		while (request->sent - completed >= request->window) {
			if (acquire_sem_etc(test->arrived, 1, B_RELATIVE_TIMEOUT,
					(bigtime_t)request->timeout * 1000) != B_OK)
				return;
			completed++;
		}

		build_frame(test, number, test->outgoing, true);
		struct mbuf* m = frame_to_mbuf(test->outgoing,
			request->frame_size);
		if (m == NULL) {
			request->send_errors++;
			continue;
		}
		if (test->ip && (request->flags & ETHER_LOOPBACK_TX_CHECKSUM) != 0) {
			m->m_pkthdr.csum_flags = CSUM_IP | CSUM_TCP;
			m->m_pkthdr.csum_data = 16;
				/* offsetof(struct tcphdr, th_sum) */
		}

		if (number == 0)
			start = system_time();

		IFF_LOCKGIANT(ifp);
		int error = ifp->if_output(ifp, m, NULL, NULL);
		IFF_UNLOCKGIANT(ifp);
		if (error != 0) {
			/* the mbuf was freed */
			request->send_errors++;
			if (request->send_errors > request->count / 10 + 10)
				return;
			snooze(1000);
			continue;
		}
		request->sent++;
	}

	while (completed < request->sent) {
		if (acquire_sem_etc(test->arrived, 1, B_RELATIVE_TIMEOUT,
				(bigtime_t)request->timeout * 1000) != B_OK)
			break;
		completed++;
	}

	if (test->last_arrival > start && start != 0)
		request->elapsed = test->last_arrival - start;
}


status_t
loopback_test_run(struct ifnet* ifp, void* userRequest, size_t length)
{
	struct loopback_test* test;
	struct if_loopback_request mode;
	status_t status;

	if (length < sizeof(ether_loopback_test))
		return B_BAD_VALUE;

	test = (struct loopback_test*)calloc(1, sizeof(struct loopback_test));
	if (test == NULL)
		return B_NO_MEMORY;
	ether_loopback_test* request = &test->request;

	if (user_memcpy(request, userRequest, sizeof(ether_loopback_test))
			!= B_OK) {
		free(test);
		return B_BAD_ADDRESS;
	}

	const uint32 maxFrame = ifp->if_mtu + ETHER_HDR_LEN;
	if ((request->mode != ETHER_LOOPBACK_MAC
			&& request->mode != ETHER_LOOPBACK_PHY)
		|| request->frame_size < MIN_TEST_FRAME
		|| request->frame_size > maxFrame
		|| request->count == 0 || request->count > MAX_COUNT
		|| ((request->flags & (ETHER_LOOPBACK_TX_CHECKSUM
				| ETHER_LOOPBACK_BAD_CHECKSUM)) != 0
			&& request->frame_size < IP_FRAME_HEADERS + TEST_HEADER_SIZE)) {
		free(test);
		return B_BAD_VALUE;
	}
	if (request->window == 0)
		request->window = 1;
	if (request->window > MAX_WINDOW)
		request->window = MAX_WINDOW;
	if (request->timeout == 0)
		request->timeout = 1000;

	request->sent = request->send_errors = request->received = 0;
	request->mismatched = request->duplicates = request->out_of_order = 0;
	request->foreign = request->ip_checksum_valid = 0;
	request->l4_checksum_valid = request->l4_checksum_reported = 0;
	request->first_mismatch = request->first_mismatch_offset = -1;
	request->elapsed = 0;

	memcpy(test->address, IF_LLADDR(ifp), ETHER_ADDR_LEN);
	test->id = (uint32)system_time() ^ (uint32)(addr_t)test;
	test->ip = request->frame_size >= IP_FRAME_HEADERS + TEST_HEADER_SIZE;
	test->last_number = -1;
	test->buffer_size = maxFrame + 64;
	test->expected = (uint8*)malloc(test->buffer_size);
	test->received = (uint8*)malloc(test->buffer_size);
	test->outgoing = (uint8*)malloc(test->buffer_size);
	test->seen = (uint8*)calloc(1, request->count / 8 + 1);
	test->arrived = create_sem(0, "loopback test");
	if (test->expected == NULL || test->received == NULL
		|| test->outgoing == NULL || test->seen == NULL || test->arrived < 0) {
		status = B_NO_MEMORY;
		goto out;
	}

	/* the frames go to the test from now on */
	IF_LOCK(&ifp->receive_queue);
	if (ifp->loopback_test != NULL) {
		IF_UNLOCK(&ifp->receive_queue);
		status = B_BUSY;
		goto out;
	}
	ifp->loopback_test = test;
	IF_UNLOCK(&ifp->receive_queue);

	status = set_loopback(ifp, request->mode == ETHER_LOOPBACK_MAC
		? IF_LOOPBACK_MAC : IF_LOOPBACK_PHY,
		(int)min_c((uint64)request->count * request->timeout / 1000000 + 30,
			600),
		&mode);
	if (status == B_OK) {
		request->phy_control = mode.phy_control;
		request->phy_status = mode.phy_status;
		snooze(20000);

		run_test(ifp, test);

		status = set_loopback(ifp, IF_LOOPBACK_NONE, 0, &mode);
		request->link_events = mode.link_events;
		request->phy_control_after = mode.phy_control;
		request->phy_advertise_after = mode.phy_advertise;
		request->phy_gigabit_after = mode.phy_gigabit;
		snooze(10000);
	}

	/* the stack gets its frames again */
	IF_LOCK(&ifp->receive_queue);
	ifp->loopback_test = NULL;
	IF_UNLOCK(&ifp->receive_queue);

	if (status == B_OK
		&& user_memcpy(userRequest, request, sizeof(ether_loopback_test))
			!= B_OK)
		status = B_BAD_ADDRESS;

out:
	if (test->arrived >= 0)
		delete_sem(test->arrived);
	free(test->expected);
	free(test->received);
	free(test->outgoing);
	free(test->seen);
	free(test);
	return status;
}
