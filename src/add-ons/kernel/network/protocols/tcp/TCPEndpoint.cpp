/*
 * Copyright 2006-2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Andrew Galante, haiku.galante@gmail.com
 *		Axel Dörfler, axeld@pinc-software.de
 *		Hugo Santos, hugosantos@gmail.com
 */


#include "TCPEndpoint.h"

#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <netinet6/in6.h>
#include <new>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <KernelExport.h>
#include <Select.h>

#include <net_buffer.h>
#include <net_datalink.h>
#include <net_device.h>
#include <net_stat.h>
#include <NetBufferUtilities.h>
#include <NetSecret.h>
#include <NetUtilities.h>

#include <lock.h>
#include <low_resource_manager.h>
#include <tracing.h>
#include <util/AutoLock.h>
#include <util/list.h>

#include "EndpointManager.h"


// References:
//	- RFC 793 - Transmission Control Protocol
//	- RFC 813 - Window and Acknowledgement Strategy in TCP
//	- RFC 1337 - TIME_WAIT Assassination Hazards in TCP
//
// Things incomplete in this implementation:
//	- TCP Extensions for High Performance, RFC 1323 - RTTM, PAWS
//	- Congestion Control, RFC 5681
//	- Limited Transit, RFC 3042
//	- SACK, Selective Acknowledgment; RFC 2018, RFC 2883, RFC 6675
//	- NewReno Modification to TCP's Fast Recovery, RFC 2582
//
// Things this implementation currently doesn't implement:
//	- Explicit Congestion Notification (ECN), RFC 3168
//	- SYN-Cache
//	- Forward RTO-Recovery, RFC 4138
//	- Time-Wait hash instead of keeping sockets alive

#define PrintAddress(address) \
	AddressString(Domain(), address, true).Data()

//#define TRACE_TCP
//#define PROBE_TCP

#ifdef TRACE_TCP
// the space before ', ##args' is important in order for this to work with cpp 2.95
#	define TRACE(format, args...)	dprintf("%" B_PRId32 ": TCP [%" \
		B_PRIdBIGTIME "] %p (%12s) " format "\n", find_thread(NULL), \
		system_time(), this, name_for_state(fState) , ##args)
#else
#	define TRACE(args...)			do { } while (0)
#endif

#ifdef PROBE_TCP
#	define PROBE(buffer, window) \
	dprintf("TCP PROBE %" B_PRIdBIGTIME " %s %s %" B_PRIu32 " snxt %" B_PRIu32 \
		" suna %" B_PRIu32 " cw %" B_PRIu32 " sst %" B_PRIu32 " win %" \
		B_PRIu32 " swin %" B_PRIu32 " smax-suna %" B_PRIu32 " savail %" \
		B_PRIuSIZE " sqused %" B_PRIuSIZE " rto %" B_PRIdBIGTIME "\n", \
		system_time(), PrintAddress(buffer->source), \
		PrintAddress(buffer->destination), buffer->size, fSendNext.Number(), \
		fSendUnacknowledged.Number(), fCongestionWindow, fSlowStartThreshold, \
		window, fSendWindow, (fSendMax - fSendUnacknowledged).Number(), \
		fSendQueue.Available(fSendNext), fSendQueue.Used(), fRetransmitTimeout)
#else
#	define PROBE(buffer, window)	do { } while (0)
#endif

#if TCP_TRACING
namespace TCPTracing {

class Receive : public AbstractTraceEntry {
public:
	Receive(TCPEndpoint* endpoint, tcp_segment_header& segment, uint32 window,
			net_buffer* buffer)
		:
		fEndpoint(endpoint),
		fBuffer(buffer),
		fBufferSize(buffer->size),
		fSequence(segment.sequence),
		fAcknowledge(segment.acknowledge),
		fWindow(window),
		fState(endpoint->State()),
		fFlags(segment.flags)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) receive buffer %p (%" B_PRIu32 " bytes), "
			"flags %#" B_PRIx8 ", seq %" B_PRIu32 ", ack %" B_PRIu32
			", wnd %" B_PRIu32, fEndpoint, name_for_state(fState), fBuffer,
			fBufferSize, fFlags, fSequence, fAcknowledge, fWindow);
	}

protected:
	TCPEndpoint*	fEndpoint;
	net_buffer*		fBuffer;
	uint32			fBufferSize;
	uint32			fSequence;
	uint32			fAcknowledge;
	uint32			fWindow;
	tcp_state		fState;
	uint8			fFlags;
};

class Send : public AbstractTraceEntry {
public:
	Send(TCPEndpoint* endpoint, tcp_segment_header& segment, net_buffer* buffer,
			tcp_sequence firstSequence, tcp_sequence lastSequence)
		:
		fEndpoint(endpoint),
		fBuffer(buffer),
		fBufferSize(buffer->size),
		fSequence(segment.sequence),
		fAcknowledge(segment.acknowledge),
		fFirstSequence(firstSequence.Number()),
		fLastSequence(lastSequence.Number()),
		fState(endpoint->State()),
		fFlags(segment.flags)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) send buffer %p (%" B_PRIu32 " bytes), "
			"flags %#" B_PRIx8 ", seq %" B_PRIu32 ", ack %" B_PRIu32
			", first %" B_PRIu32 ", last %" B_PRIu32, fEndpoint,
			name_for_state(fState), fBuffer, fBufferSize, fFlags, fSequence,
			fAcknowledge, fFirstSequence, fLastSequence);
	}

protected:
	TCPEndpoint*	fEndpoint;
	net_buffer*		fBuffer;
	uint32			fBufferSize;
	uint32			fSequence;
	uint32			fAcknowledge;
	uint32			fFirstSequence;
	uint32			fLastSequence;
	tcp_state		fState;
	uint8			fFlags;
};

class State : public AbstractTraceEntry {
public:
	State(TCPEndpoint* endpoint)
		:
		fEndpoint(endpoint),
		fState(endpoint->State())
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) state change", fEndpoint,
			name_for_state(fState));
	}

protected:
	TCPEndpoint*	fEndpoint;
	tcp_state		fState;
};

class Spawn : public AbstractTraceEntry {
public:
	Spawn(TCPEndpoint* listeningEndpoint, TCPEndpoint* spawnedEndpoint)
		:
		fListeningEndpoint(listeningEndpoint),
		fSpawnedEndpoint(spawnedEndpoint)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p spawns %p", fListeningEndpoint, fSpawnedEndpoint);
	}

protected:
	TCPEndpoint*	fListeningEndpoint;
	TCPEndpoint*	fSpawnedEndpoint;
};

class Error : public AbstractTraceEntry {
public:
	Error(TCPEndpoint* endpoint, const char* error, int32 line)
		:
		fEndpoint(endpoint),
		fLine(line),
		fError(error),
		fState(endpoint->State())
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) error at line %" B_PRId32 ": %s", fEndpoint,
			name_for_state(fState), fLine, fError);
	}

protected:
	TCPEndpoint*	fEndpoint;
	int32			fLine;
	const char*		fError;
	tcp_state		fState;
};

class TimerSet : public AbstractTraceEntry {
public:
	TimerSet(TCPEndpoint* endpoint, const char* which, bigtime_t timeout)
		:
		fEndpoint(endpoint),
		fWhich(which),
		fTimeout(timeout),
		fState(endpoint->State())
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) %s timer set to %" B_PRIdBIGTIME, fEndpoint,
			name_for_state(fState), fWhich, fTimeout);
	}

protected:
	TCPEndpoint*	fEndpoint;
	const char*		fWhich;
	bigtime_t		fTimeout;
	tcp_state		fState;
};

class TimerTriggered : public AbstractTraceEntry {
public:
	TimerTriggered(TCPEndpoint* endpoint, const char* which)
		:
		fEndpoint(endpoint),
		fWhich(which),
		fState(endpoint->State())
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) %s timer triggered", fEndpoint,
			name_for_state(fState), fWhich);
	}

protected:
	TCPEndpoint*	fEndpoint;
	const char*		fWhich;
	tcp_state		fState;
};

class APICall : public AbstractTraceEntry {
public:
	APICall(TCPEndpoint* endpoint, const char* which)
		:
		fEndpoint(endpoint),
		fWhich(which),
		fState(endpoint->State())
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:%p (%12s) api call: %s", fEndpoint,
			name_for_state(fState), fWhich);
	}

protected:
	TCPEndpoint*	fEndpoint;
	const char*		fWhich;
	tcp_state		fState;
};

}	// namespace TCPTracing

#	define T(x)	new(std::nothrow) TCPTracing::x
#else
#	define T(x)
#endif	// TCP_TRACING


// constants for the fFlags field
enum {
	FLAG_OPTION_WINDOW_SCALE	= 0x01,
	FLAG_OPTION_TIMESTAMP		= 0x02,
	// TODO: Should FLAG_NO_RECEIVE apply as well to received connections?
	//       That is, what is expected from accept() after a shutdown()
	//       is performed on a listen()ing socket.
	FLAG_NO_RECEIVE				= 0x04,
	FLAG_CLOSED					= 0x08,
	FLAG_DELETE_ON_CLOSE		= 0x10,
	FLAG_LOCAL					= 0x20,
	FLAG_RECOVERY				= 0x40,
	FLAG_OPTION_SACK_PERMITTED	= 0x80,
	FLAG_AUTO_RECEIVE_BUFFER_SIZE = 0x100,
	FLAG_CAN_NOTIFY 			= 0x200,
	FLAG_USER_CLOSED			= 0x400,
	FLAG_WAS_ESTABLISHED		= 0x800,
		// this connection reached ESTABLISHED; a send() once it is CLOSED
		// without a pending error then fails with EPIPE, not ENOTCONN
	FLAG_AUTO_SEND_BUFFER_SIZE	= 0x1000,
		// the send queue grows with the congestion window, until the
		// application sets SO_SNDBUF
	FLAG_PROBE_ARMED			= 0x2000,
		// the retransmit timer runs as a tail loss probe timeout
	FLAG_PROBE_SENT				= 0x4000,
		// a tail loss probe went out; none again until data is acknowledged
	FLAG_DELETING				= 0x8000
		// the destructor runs: timer hooks return without doing anything
};

// what the send queue may grow to by itself (Linux's tcp_wmem maximum)
static const size_t kMaxAutoSendBufferSize = 4 * 1024 * 1024;


static const int kTimestampFactor = 1000;
static const uint32 kInitialSlowStartThreshold = 0x3fffffff;
	// conversion factor between usec system time and msec tcp time

static const uint32 kMaxSmallSegments = 256;
	// How many incomplete segments may be sent in a round trip; beyond that,
	// small writes wait for each other. This is far more than a program sends
	// that waits for answers, but each takes a buffer of 2.5 KB everywhere, and
	// a window of data written in single bytes had 100,000s of them on the way.
	// Others count the congestion window in segments for the same reason.

static const uint32 kMinimumSendSegmentSize = 216;
	// The smallest maximum segment size (data plus options) we accept from a
	// peer's SYN or from an ICMP "fragmentation needed" error, as FreeBSD's
	// net.inet.tcp.minmss. A smaller size leaves no room for data once the
	// options (up to 40 bytes) are taken off, and a peer could use it to make
	// us send empty segments for ever (airos-works/haiku#128).


static inline status_t
posix_error(status_t error)
{
	if (error == B_TIMED_OUT)
		return B_WOULD_BLOCK;

	return error;
}


static inline bool
in_window(const tcp_sequence& sequence, const tcp_sequence& receiveNext,
	uint32 receiveWindow)
{
	return sequence >= receiveNext && sequence < (receiveNext + receiveWindow);
}


static inline bool
segment_in_sequence(const tcp_segment_header& segment, int size,
	const tcp_sequence& receiveNext, uint32 receiveWindow)
{
	tcp_sequence sequence(segment.sequence);
	if (size == 0) {
		if (receiveWindow == 0)
			return sequence == receiveNext;
		return in_window(sequence, receiveNext, receiveWindow);
	} else {
		if (receiveWindow == 0)
			return false;
		return in_window(sequence, receiveNext, receiveWindow)
			|| in_window(sequence + size - 1, receiveNext, receiveWindow);
	}
}


static inline bool
is_writable(tcp_state state)
{
	return state == ESTABLISHED || state == FINISH_RECEIVED;
}


static inline bool
is_establishing(tcp_state state)
{
	return state == SYNCHRONIZE_SENT || state == SYNCHRONIZE_RECEIVED;
}


static inline uint32
tcp_now()
{
	return system_time() / kTimestampFactor;
}


/*!	A value that depends on the connection's addresses and ports and on a
	secret made at boot, and that nobody else can work out: RFC 6528 for the
	initial sequence number, RFC 7323 section 7.1 for the timestamp offset
	(airos-works/haiku#127).
*/
static uint32
connection_hash(const sockaddr* local, const sockaddr* peer, uint8 purpose)
{
	uint8 data[1 + 2 * (16 + 2)];
	size_t length = 0;
	data[length++] = purpose;
	length += append_address(data + length, local);
	length += append_address(data + length, peer);

	return (uint32)net_secret_hash(gTCPSecret, data, length);
}


// SYN cookies (airos-works/haiku#129): when a listener's queue is full, the
// SYN-ACK's sequence number carries all we need to know later, and nothing
// is kept. Layout: 5 bits of a 64 s counter, 2 bits for the MSS, 25 bits of
// a keyed hash of the connection, the peer's sequence number, the counter
// and the MSS.
static const uint16 kCookieSegmentSizes[] = { 536, 1220, 1440, 1460 };
static const bigtime_t kCookiePeriod = 64000000LL;


static uint32
syn_cookie_hash(const sockaddr* local, const sockaddr* peer,
	uint32 peerSequence, uint32 counter, uint32 sizeIndex)
{
	uint8 data[1 + 2 * (16 + 2) + 12];
	size_t length = 0;
	data[length++] = 2;
	length += append_address(data + length, local);
	length += append_address(data + length, peer);
	memcpy(data + length, &peerSequence, 4);
	memcpy(data + length + 4, &counter, 4);
	memcpy(data + length + 8, &sizeIndex, 4);
	length += 12;

	return (uint32)net_secret_hash(gTCPSecret, data, length);
}


static uint32
make_syn_cookie(const sockaddr* local, const sockaddr* peer,
	uint32 peerSequence, uint16 peerSegmentSize, uint16* _segmentSize)
{
	uint32 sizeIndex = 0;
	for (uint32 i = 0; i < B_COUNT_OF(kCookieSegmentSizes); i++) {
		if (peerSegmentSize >= kCookieSegmentSizes[i])
			sizeIndex = i;
	}
	*_segmentSize = kCookieSegmentSizes[sizeIndex];

	uint32 counter = (uint32)(system_time() / kCookiePeriod) & 0x1f;
	return (counter << 27) | (sizeIndex << 25)
		| (syn_cookie_hash(local, peer, peerSequence, counter, sizeIndex)
			& 0x1ffffff);
}


/*!	Checks the acknowledgement of a cookie SYN-ACK; on success, returns the
	MSS the cookie encoded. Cookies are good for up to two counter periods.
*/
static bool
check_syn_cookie(const sockaddr* local, const sockaddr* peer,
	uint32 peerSequence, uint32 cookie, uint16* _segmentSize)
{
	uint32 counter = cookie >> 27;
	uint32 now = (uint32)(system_time() / kCookiePeriod) & 0x1f;
	if (((now - counter) & 0x1f) > 1)
		return false;

	uint32 sizeIndex = (cookie >> 25) & 3;
	if ((syn_cookie_hash(local, peer, peerSequence, counter, sizeIndex)
			& 0x1ffffff) != (cookie & 0x1ffffff))
		return false;

	*_segmentSize = kCookieSegmentSizes[sizeIndex];
	return true;
}


static inline uint32
tcp_diff_timestamp(uint32 base)
{
	const uint32 now = tcp_now();
	if (now >= base)
		return now - base;

	return now + UINT_MAX - base;
}


static inline bool
state_needs_finish(int32 state)
{
	return state == WAIT_FOR_FINISH_ACKNOWLEDGE
		|| state == FINISH_SENT || state == CLOSING;
}


//	#pragma mark -


TCPEndpoint::TCPEndpoint(net_socket* socket)
	:
	ProtocolSocket(socket),
	fManager(NULL),
	fPortOwner(0),
	fLocalAddressSelected(false),
	fOptions(0),
	fNotSentLowWaterMark(0),
	fTotalRetransmits(0),
	fSmallSegments(0),
	fFirstSmallSegment(0),
	fSendWindowShift(0),
	fReceiveWindowShift(0),
	fSendUnacknowledged(0),
	fSendNext(0),
	fSendMax(0),
	fSendUrgentOffset(0),
	fSendWindow(0),
	fSendMaxWindow(0),
	fSendMaxSegmentSize(TCP_DEFAULT_MAX_SEGMENT_SIZE),
	fSendMaxSegments(0),
	fSendQueue(socket->send.buffer_size),
	fInitialSendSequence(0),
	fPreviousHighestAcknowledge(0),
	fDuplicateAcknowledgeCount(0),
	fPreviousFlightSize(0),
	fRecover(0),
	fScoreboardCount(0),
	fScoreboardKeptAtTimeout(false),
	fFirstHoleResentAt(0),
	fFirstHoleResentBefore(0),
	fLastHoleResentBefore(0),
	fHighRetransmitted(0),
	fRoute(NULL),
	fReceiveNext(0),
	fDuplicateSackLeft(0),
	fDuplicateSackRight(0),
	fReceiveMaxAdvertised(0),
	fReceiveWindow(socket->receive.buffer_size),
	fReceiveMaxSegmentSize(TCP_DEFAULT_MAX_SEGMENT_SIZE),
	fReceiveQueue(socket->receive.buffer_size),
	fSmoothedRoundTripTime(-1),
	fRoundTripVariation(0),
	fSmoothedRTT(-1),
	fRTTVariation(0),
	fPersistShift(0),
	fSendTime(0),
	fRoundTripStartSequence(0),
	fRetransmitTimeout(TCP_SYN_RETRANSMIT_TIMEOUT),
	fRetransmitInitialCount(0),
	fRetransmitStart(0),
	fUserTimeout(0),
	fLastReceiveTime(0),
	fKeepAliveIdle(TCP_KEEPALIVE_IDLE),
	fKeepAliveInterval(TCP_KEEPALIVE_INTERVAL),
	fKeepAliveCount(TCP_KEEPALIVE_PROBES),
	fKeepAliveProbes(0),
	fReceivedTimestamp(0),
	fTimestampOffset(0),
	fLastTimestamp(0),
	fLastChallengeAcknowledge(0),
	fCongestionWindow(0),
	fSlowStartThreshold(0),
	fCubicMaxWindow(0),
	fCubicOrigin(0),
	fCubicK(0),
	fCubicEpochStart(0),
	fCubicLastAcknowledge(0),
	fCubicEstimate(0),
	fCubicRemainder(0),
	fCongestionWindowLimited(false),
	fUndoRetransmits(-1),
	fUndoMarker(0),
	fUndoCongestionWindow(0),
	fUndoSlowStartThreshold(0),
	fUndoCubicMaxWindow(0),
	fUndoCubicOrigin(0),
	fUndoCubicK(0),
	fUndoCubicEpochStart(0),
	fHystartRoundEnd(0),
	fHystartLastMinimum(UINT32_MAX),
	fHystartMinimum(UINT32_MAX),
	fHystartSamples(0),
	fHystartMinRoundTrip(UINT32_MAX),
	fHystartHighSamples(0),
	fHystartHighSince(0),
	fHystartJitter(0),
	fState(CLOSED),
	fFlags(FLAG_OPTION_WINDOW_SCALE | FLAG_OPTION_TIMESTAMP
		| FLAG_OPTION_SACK_PERMITTED | FLAG_AUTO_RECEIVE_BUFFER_SIZE
		| FLAG_AUTO_SEND_BUFFER_SIZE)
{
	// TODO: to be replaced with a real read/write locking strategy!
	mutex_init(&fLock, "tcp lock");

	fReceiveCondition.Init(this, "tcp receive");
	fSendCondition.Init(this, "tcp send");

	gStackModule->init_timer(&fPersistTimer, TCPEndpoint::_PersistTimer, this);
	gStackModule->init_timer(&fPacingTimer, TCPEndpoint::_PacingTimer, this);
	fPacingTime = 0;
	fPacingBudget = 0;
	fSendAccount = NULL;
	fDeviceWaitStart = 0;
	fDeviceWaitBytes = 0;
	fDeviceTellsLate = false;
	fDeviceLimitShift = 0;
	fDeviceLimitRaised = 0;
	gStackModule->init_timer(&fRetransmitTimer, TCPEndpoint::_RetransmitTimer,
		this);
	gStackModule->init_timer(&fDelayedAcknowledgeTimer,
		TCPEndpoint::_DelayedAcknowledgeTimer, this);
	gStackModule->init_timer(&fTimeWaitTimer, TCPEndpoint::_TimeWaitTimer,
		this);
	gStackModule->init_timer(&fKeepAliveTimer, TCPEndpoint::_KeepAliveTimer,
		this);

	T(APICall(this, "constructor"));
}


TCPEndpoint::~TCPEndpoint()
{
	mutex_lock(&fLock);

	T(APICall(this, "destructor"));

	_CancelConnectionTimers();
	gStackModule->cancel_timer(&fTimeWaitTimer);
	T(TimerSet(this, "time-wait", -1));

	// Only a connection that was never accepted can still be open here: its
	// listening socket was closed, or had its backlog reduced. Reset it, or
	// the peer would wait on it forever. In SYNCHRONIZE_RECEIVED, the peer may
	// already be connected, too.
	if (fState == SYNCHRONIZE_RECEIVED || fState == ESTABLISHED
		|| fState == FINISH_RECEIVED) {
		fState = CLOSED;
		T(State(this));
		fSendNext = fSendMax;
		_SendReset(true);
	}

	if (fManager != NULL) {
		fManager->Unbind(this);
		put_endpoint_manager(fManager);
	}

	// A hook the timer thread has already taken off its list is not stopped
	// by cancel_timer(), and it is about to lock fLock: waiting for it with
	// the lock held never ends, and destroying the lock first has it lock a
	// destroyed mutex (a KDEBUG kernel panics with "using uninitialized
	// lock"). Mark the endpoint (the hooks return without re-arming
	// anything), let any such hook run, and destroy the lock last. Nothing
	// else can reach the endpoint any more: it is unbound and its socket is
	// gone.
	fFlags |= FLAG_DELETING;
	mutex_unlock(&fLock);

	gStackModule->wait_for_timer(&fRetransmitTimer);
	gStackModule->wait_for_timer(&fPersistTimer);
	gStackModule->wait_for_timer(&fPacingTimer);
	gStackModule->wait_for_timer(&fDelayedAcknowledgeTimer);
	gStackModule->wait_for_timer(&fTimeWaitTimer);
	gStackModule->wait_for_timer(&fKeepAliveTimer);

	mutex_destroy(&fLock);

	gBufferModule->put_send_account(fSendAccount);
		// (buffers still in the device keep it alive)
	gDatalinkModule->put_route(Domain(), fRoute);
}


status_t
TCPEndpoint::InitCheck() const
{
	return B_OK;
}


//	#pragma mark - protocol API


status_t
TCPEndpoint::Open()
{
	TRACE("Open()");
	T(APICall(this, "open"));

	status_t status = ProtocolSocket::Open();
	if (status < B_OK)
		return status;

	fManager = get_endpoint_manager(Domain());
	if (fManager == NULL)
		return EAFNOSUPPORT;

	return B_OK;
}


status_t
TCPEndpoint::Close()
{
	MutexLocker locker(fLock);

	TRACE("Close()");
	T(APICall(this, "close"));

	if (fState == LISTEN)
		delete_sem(fAcceptSemaphore);

	if (fState == SYNCHRONIZE_SENT || fState == LISTEN) {
		// TODO: what about linger in case of SYNCHRONIZE_SENT?
		fState = CLOSED;
		T(State(this));
		return B_OK;
	}

	// handle linger with zero timeout: an abortive close, which resets the
	// peer and discards what is queued. Unlike RFC 793 ABORT, the RST also
	// goes out in CLOSING and LAST-ACK; only CLOSED and TIME_WAIT send none.
	// The RST has to be sent through _SendReset(): _SendQueued() refuses to
	// send anything once the state is CLOSED, so a peer never learnt of the
	// abort until its next send bounced off the vanished endpoint.
	if ((socket->options & SO_LINGER) != 0 && socket->linger == 0) {
		bool sendReset = fState != CLOSED && fState != TIME_WAIT;
		fState = CLOSED;
		T(State(this));
		_CancelConnectionTimers();
		if (sendReset) {
			// The RST must carry the highest sequence sent, or an
			// RFC 5961 conformant peer would discard it.
			fSendNext = fSendMax;
			_SendReset(true);
		}
		return B_OK;
	}

	status_t status = _Disconnect(true);
	if (status != B_OK)
		return status;

	if ((socket->options & SO_LINGER) != 0) {
		TRACE("Close(): Lingering for %i secs", socket->linger);

		bigtime_t maximum = system_time() + (socket->linger * 1000000LL);

		while (fSendQueue.Used() > 0) {
			status = _WaitForCondition(fSendCondition, locker, maximum);
			if (status == B_TIMED_OUT || status == B_WOULD_BLOCK)
				break;
			else if (status < B_OK)
				return status;
		}

		TRACE("Close(): after waiting, the SendQ was left with %" B_PRIuSIZE
			" bytes.", fSendQueue.Used());
	}
	return B_OK;
}


void
TCPEndpoint::Free()
{
	MutexLocker _(fLock);

	TRACE("Free()");
	T(APICall(this, "free"));

	if (fState <= SYNCHRONIZE_SENT)
		return;

	if ((fFlags & FLAG_DELETE_ON_CLOSE) == 0) {
		// we'll be freed later when the 2MSL timer expires; FLAG_CLOSED stands
		// for this reference, whoever releases it has to clear the flag
		gSocketModule->acquire_socket(socket);
		fFlags |= FLAG_CLOSED;

		// we are only interested in the timer, not in changing state
		_EnterTimeWait();
	}
}


/*!	Creates and sends a synchronize packet to /a address, and then waits
	until the connection has been established or refused.
*/
status_t
TCPEndpoint::Connect(const sockaddr* address)
{
	if (!AddressModule()->is_same_family(address))
		return EAFNOSUPPORT;

	MutexLocker locker(fLock);

	TRACE("Connect() on address %s", PrintAddress(address));
	T(APICall(this, "connect"));

	if (gStackModule->is_restarted_syscall()) {
		bigtime_t timeout = gStackModule->restore_syscall_restart_timeout();
		status_t status = _WaitForEstablished(locker, timeout);
		TRACE("  Connect(): Connection complete: %s (timeout was %"
			B_PRIdBIGTIME ")", strerror(status), timeout);
		return _ConnectStatus(status);
	}

	// Can only call connect() from CLOSED or LISTEN states
	// otherwise endpoint is considered already connected
	if (fState == LISTEN) {
		// this socket is about to connect; remove pending connections in the backlog
		gSocketModule->set_max_backlog(socket, 0);
	} else if (fState == ESTABLISHED) {
		return EISCONN;
	} else if (fState != CLOSED)
		return EALREADY;

	// consider destination address INADDR_ANY as INADDR_LOOPBACK
	sockaddr_storage _address;
	if (AddressModule()->is_empty_address(address, false)) {
		AddressModule()->get_loopback_address((sockaddr *)&_address);
		// for IPv4 and IPv6 the port is at the same offset
		((sockaddr_in &)_address).sin_port = ((sockaddr_in *)address)->sin_port;
		address = (sockaddr *)&_address;
	}

	status_t status = _PrepareSendPath(address);
	if (status < B_OK)
		return status;

	TRACE("  Connect(): starting 3-way handshake...");

	fFlags |= FLAG_CAN_NOTIFY;
	// forget the state of any previous connection on this socket: a stale,
	// unconsumed socket->error (e.g. from an earlier failed connect) would
	// end the wait for this handshake at once, and be reported by every
	// send() of this connection once it is CLOSED
	// (FLAG_DELETE_ON_CLOSE from then would have close() throw away what
	// this connection still has to send)
	fFlags &= ~(FLAG_WAS_ESTABLISHED | FLAG_DELETE_ON_CLOSE);
	socket->error = B_OK;
	fRetransmitStart = system_time();
		// when the attempt began, see _Retransmit()
	fState = SYNCHRONIZE_SENT;
	T(State(this));

	// send SYN
	status = _SendAcknowledge();
	if (status != B_OK) {
		_Close();
		return status;
	}

	// If we are running over Loopback, after _SendQueued() returns we
	// may be in ESTABLISHED already.
	if (fState == ESTABLISHED) {
		TRACE("  Connect() completed after _SendQueued()");
		return B_OK;
	}

	fRetransmitInitialCount = 0;
	gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);

	// wait until 3-way handshake is complete (if needed)
	bigtime_t timeout = min_c(socket->send.timeout, TCP_CONNECTION_TIMEOUT);
	if (timeout == 0) {
		// we're a non-blocking socket
		TRACE("  Connect() delayed, return EINPROGRESS");
		return EINPROGRESS;
	}

	bigtime_t absoluteTimeout = gStackModule->set_syscall_restart_timeout(timeout);

	status = _WaitForEstablished(locker, absoluteTimeout);
	TRACE("  Connect(): Connection complete: %s (timeout was %" B_PRIdBIGTIME
		")", strerror(status), timeout);
	return _ConnectStatus(status);
}


/*!	What connect() returns for \a status, the result of the wait for the
	handshake. The attempt ends with ETIMEDOUT once the peer did not answer for
	TCP_CONNECTION_TIMEOUT; when only the socket's own SO_SNDTIMEO ran out, it
	goes on, as for a non-blocking socket.
*/
status_t
TCPEndpoint::_ConnectStatus(status_t status)
{
	if (status != B_TIMED_OUT)
		return status;

	if (socket->send.timeout < TCP_CONNECTION_TIMEOUT)
		return EINPROGRESS;

	if (fState == SYNCHRONIZE_SENT)
		_HandleReset(ETIMEDOUT);
	return ETIMEDOUT;
}


status_t
TCPEndpoint::Accept(struct net_socket** _acceptedSocket)
{
	MutexLocker locker(fLock);

	TRACE("Accept()");
	T(APICall(this, "accept"));

	status_t status;
	bigtime_t timeout;
	if (gStackModule->is_restarted_syscall())
		timeout = gStackModule->restore_syscall_restart_timeout();
	else
		timeout = gStackModule->set_syscall_restart_timeout(socket->receive.timeout);

	do {
		locker.Unlock();

		status = acquire_sem_etc(fAcceptSemaphore, 1, B_ABSOLUTE_TIMEOUT
			| B_CAN_INTERRUPT, timeout);
		if (status != B_OK) {
			if (status == B_TIMED_OUT && socket->receive.timeout == 0)
				return B_WOULD_BLOCK;

			return status;
		}

		locker.Lock();
		status = gSocketModule->dequeue_connected(socket, _acceptedSocket);
#ifdef TRACE_TCP
		if (status == B_OK)
			TRACE("  Accept() returning %p", (*_acceptedSocket)->first_protocol);
#endif
	} while (status != B_OK);

	return status;
}


status_t
TCPEndpoint::Bind(const sockaddr *address)
{
	if (address == NULL)
		return B_BAD_VALUE;

	MutexLocker lock(fLock);

	TRACE("Bind() on address %s", PrintAddress(address));
	T(APICall(this, "bind"));

	if (fState != CLOSED)
		return EISCONN;

	return fManager->Bind(this, address);
}


status_t
TCPEndpoint::Unbind(struct sockaddr *address)
{
	MutexLocker _(fLock);

	TRACE("Unbind()");
	T(APICall(this, "unbind"));

	return fManager->Unbind(this);
}


status_t
TCPEndpoint::Listen(int count)
{
	MutexLocker _(fLock);

	TRACE("Listen()");
	T(APICall(this, "listen"));

	if (fState != CLOSED && fState != LISTEN)
		return B_BAD_VALUE;

	if (fState == CLOSED) {
		fAcceptSemaphore = create_sem(0, "tcp accept");
		if (fAcceptSemaphore < B_OK)
			return ENOBUFS;

		status_t status = fManager->SetPassive(this);
		if (status != B_OK) {
			delete_sem(fAcceptSemaphore);
			fAcceptSemaphore = -1;
			return status;
		}
	}

	gSocketModule->set_max_backlog(socket, count);

	fFlags |= FLAG_CAN_NOTIFY;
	fState = LISTEN;
	T(State(this));
	return B_OK;
}


status_t
TCPEndpoint::Shutdown(int direction)
{
	MutexLocker lock(fLock);

	TRACE("Shutdown(%i)", direction);
	T(APICall(this, "shutdown"));

	if (direction == SHUT_RD || direction == SHUT_RDWR) {
		fFlags |= FLAG_NO_RECEIVE;
		// Wake anyone waiting to read: recv() now returns the end of the
		// stream, and select() and poll() report the socket readable.
		_NotifyReader();
	}

	if (direction == SHUT_WR || direction == SHUT_RDWR) {
		// TODO: That's not correct. After read/write shutting down the socket
		// one should still be able to read previously arrived data.
		_Disconnect(false);
	}

	return B_OK;
}


/*!	Puts data contained in \a buffer into send buffer */
status_t
TCPEndpoint::SendData(net_buffer *buffer)
{
	MutexLocker lock(fLock);

	TRACE("SendData(buffer %p, size %" B_PRIu32 ", flags %#" B_PRIx32
		") [total %" B_PRIuSIZE " bytes, has %" B_PRIuSIZE "]", buffer,
		buffer->size, buffer->msg_flags, fSendQueue.Size(), fSendQueue.Free());
	T(APICall(this, "senddata"));

	const uint32 flags = buffer->msg_flags;
	if ((flags & ~(MSG_DONTWAIT | MSG_OOB | MSG_EOF)) != 0)
		return EOPNOTSUPP;

	if (fState == CLOSED)
		return _ClosedSendStatus();
	if (fState == LISTEN)
		return EDESTADDRREQ;
	if (!is_writable(fState) && !is_establishing(fState))
		return EPIPE;

	size_t left = buffer->size;

	bigtime_t timeout = 0;
	if ((flags & MSG_DONTWAIT) == 0) {
		if (gStackModule->is_restarted_syscall())
			timeout = gStackModule->restore_syscall_restart_timeout();
		else
			timeout = gStackModule->set_syscall_restart_timeout(socket->send.timeout);
	}

	while (left > 0) {
		// (an SO_SNDLOWAT of 0 still needs room for a byte to go on)
		while (_SendQueueFree() < min_c(
				max_c((size_t)socket->send.low_water_mark, (size_t)1),
				fSendQueue.Size())) {
			// initiate a send before waiting
			_SendQueued();

			// wait until enough space is available
			status_t status = _WaitForCondition(fSendCondition, lock, timeout);
			if (status < B_OK) {
				TRACE("  SendData() returning %s (%d)",
					strerror(posix_error(status)), (int)posix_error(status));
				return posix_error(status);
			}

			if (fState == CLOSED)
				return _ClosedSendStatus();
			if (!is_writable(fState) && !is_establishing(fState))
				return EPIPE;
		}

		size_t size = _SendQueueFree();
		if (size < left) {
			// we need to split the original buffer
			net_buffer* clone = gBufferModule->clone(buffer, false);
				// TODO: add offset/size parameter to net_buffer::clone() or
				// even a move_data() function, as this is a bit inefficient
			if (clone == NULL)
				return ENOBUFS;

			status_t status = gBufferModule->trim(clone, size);
			if (status != B_OK) {
				gBufferModule->free(clone);
				return status;
			}

			gBufferModule->remove_header(buffer, size);
			left -= size;
			fSendQueue.Add(clone);
		} else {
			left -= buffer->size;
			fSendQueue.Add(buffer);
		}
	}

	TRACE("  SendData(): %" B_PRIuSIZE " bytes used.", fSendQueue.Used());

	bool force = false;
	if ((flags & MSG_OOB) != 0) {
		fSendUrgentOffset = fSendQueue.LastSequence();
			// RFC 961 specifies that the urgent offset points to the last
			// byte of urgent data. However, this is commonly implemented as
			// here, ie. it points to the first byte after the urgent data.
		force = true;
	}
	if ((flags & MSG_EOF) != 0)
		_Disconnect(false);

	_SendQueued(force);

	return B_OK;
}


ssize_t
TCPEndpoint::SendAvailable()
{
	MutexLocker locker(fLock);

	ssize_t available = 0;

	if (is_writable(fState))
		available = _SendSpace();
	else if (is_establishing(fState))
		available = 0;
	else if ((fFlags & (FLAG_CAN_NOTIFY | FLAG_WAS_ESTABLISHED)) != 0)
		available = EPIPE;

	TRACE("SendAvailable(): %" B_PRIdSSIZE, available);
	T(APICall(this, "sendavailable"));
	return available;
}


status_t
TCPEndpoint::FillStat(net_stat *stat)
{
	MutexLocker _(fLock);

	strlcpy(stat->state, name_for_state(fState), sizeof(stat->state));
	stat->receive_queue_size = fReceiveQueue.Available();
	stat->send_queue_size = fSendQueue.Used();

	return B_OK;
}


status_t
TCPEndpoint::ReadData(size_t numBytes, uint32 flags, net_buffer** _buffer)
{
	if ((flags & ~(MSG_DONTWAIT | MSG_WAITALL | MSG_PEEK)) != 0)
		return EOPNOTSUPP;

	MutexLocker locker(fLock);

	TRACE("ReadData(%" B_PRIuSIZE " bytes, flags %#" B_PRIx32 ")", numBytes,
		flags);
	T(APICall(this, "readdata"));

	*_buffer = NULL;

	// what arrived before a reset can still be read
	if (fState == LISTEN
		|| (fState == CLOSED && fReceiveQueue.Available() == 0)) {
		if (socket->error != B_OK)
			return socket->error;
		return ENOTCONN;
	}

	bigtime_t timeout = 0;
	if ((flags & MSG_DONTWAIT) == 0) {
		if (gStackModule->is_restarted_syscall())
			timeout = gStackModule->restore_syscall_restart_timeout();
		else
			timeout = gStackModule->set_syscall_restart_timeout(socket->receive.timeout);
	}

	if (fState == SYNCHRONIZE_SENT || fState == SYNCHRONIZE_RECEIVED) {
		if (flags & MSG_DONTWAIT)
			return B_WOULD_BLOCK;

		status_t status = _WaitForEstablished(locker, timeout);
		if (status < B_OK)
			return posix_error(status);
	}

	size_t dataNeeded = socket->receive.low_water_mark;

	// When MSG_WAITALL is set then the function should block
	// until the full amount of data can be returned.
	if (flags & MSG_WAITALL)
		dataNeeded = numBytes;

	// TODO: add support for urgent data (MSG_OOB)

	while (true) {
		if (fState == CLOSED) {
			// The connection was reset, timed out or aborted while we were
			// waiting: hand out what is left, then the reason.
			if (fReceiveQueue.Available() > 0)
				break;
			if (socket->error != B_OK)
				return socket->error;
			return ENOTCONN;
		}

		if (fState == CLOSING || fState == WAIT_FOR_FINISH_ACKNOWLEDGE
			|| fState == TIME_WAIT) {
			// ``Connection closing''.
			if (fReceiveQueue.Available() > 0)
				break;
			return B_OK;
		}

		if (fReceiveQueue.Available() > 0) {
			if (fReceiveQueue.Available() >= dataNeeded
				|| (fReceiveQueue.PushedData() > 0
					&& fReceiveQueue.PushedData() >= fReceiveQueue.Available())
				|| (fReceiveQueue.IsContiguous()
					&& _ReceiveQueueFree() < fReceiveMaxSegmentSize)) {
				// (in the last case, no more fits into the queue)
				break;
			}
		} else if (fState == FINISH_RECEIVED) {
			// ``If no text is awaiting delivery, the RECEIVE will
			//   get a Connection closing''.
			return B_OK;
		}

		if (timeout == 0)
			return B_WOULD_BLOCK;

		if ((fFlags & FLAG_NO_RECEIVE) != 0)
			return B_OK;

		status_t status = _WaitForCondition(fReceiveCondition, locker, timeout);
		if (status < B_OK) {
			// The Open Group base specification mentions that EINTR should be
			// returned if the recv() is interrupted before _any data_ is
			// available. So we actually check if there is data, and if so,
			// push it to the user.
			if ((status == B_TIMED_OUT || status == B_INTERRUPTED)
				&& fReceiveQueue.Available() > 0)
				break;

			return posix_error(status);
		}
	}

	TRACE("  ReadData(): %" B_PRIuSIZE " are available.",
		fReceiveQueue.Available());

	if (numBytes < fReceiveQueue.Available())
		fReceiveCondition.NotifyAll();

	bool clone = (flags & MSG_PEEK) != 0;

	ssize_t receivedBytes = fReceiveQueue.Get(numBytes, !clone, _buffer);

	TRACE("  ReadData(): %" B_PRIuSIZE " bytes kept.",
		fReceiveQueue.Available());

	if (fReceiveQueue.Available() == 0 && fState == FINISH_RECEIVED)
		socket->receive.low_water_mark = 0;

	// if we opened the window, check if we should send a window update
	if (!clone && fState != CLOSED) {
		// Only send if there's less than half the window size remaining.
		// TODO: This should use fReceiveWindow but that stays constant at present
		// due to another TODO.
		// The peer may have sent past the advertised edge (we accept what
		// fits into the queue, and the advertised window is rounded down to
		// the window shift), or the FIN took one more sequence number: then
		// no window is left, instead of a wrapped-around huge one.
		uint32 windowSizeRemaining = 0;
		if (fReceiveNext < fReceiveMaxAdvertised)
			windowSizeRemaining
				= (fReceiveMaxAdvertised - fReceiveNext).Number();
		if (windowSizeRemaining <= (fReceiveQueue.Size() / 2))
			_SendAcknowledge();
	}

	return receivedBytes;
}


ssize_t
TCPEndpoint::ReadAvailable()
{
	MutexLocker locker(fLock);

	TRACE("ReadAvailable(): %" B_PRIdSSIZE, _AvailableData());
	T(APICall(this, "readavailable"));

	return _AvailableData();
}


status_t
TCPEndpoint::SetSendBufferSize(size_t length)
{
	MutexLocker _(fLock);
	fSendQueue.SetMaxBytes(length);
	fFlags &= ~FLAG_AUTO_SEND_BUFFER_SIZE;
	if (is_writable(fState))
		_NotifyWriter();
	return B_OK;
}


status_t
TCPEndpoint::SetReceiveBufferSize(size_t length)
{
	MutexLocker _(fLock);
	fReceiveQueue.SetMaxBytes(length);
	fFlags &= ~FLAG_AUTO_RECEIVE_BUFFER_SIZE;
	return B_OK;
}


/*!	Fills in what TCP_INFO returns; the unit of the windows is a segment. */
void
TCPEndpoint::_FillInfo(tcp_info& info) const
{
	static const struct {
		tcp_state	state;
		uint8		info;
	} kStates[] = {
		{ CLOSED, TCPI_STATE_CLOSE },
		{ LISTEN, TCPI_STATE_LISTEN },
		{ SYNCHRONIZE_SENT, TCPI_STATE_SYN_SENT },
		{ SYNCHRONIZE_RECEIVED, TCPI_STATE_SYN_RECV },
		{ ESTABLISHED, TCPI_STATE_ESTABLISHED },
		{ FINISH_RECEIVED, TCPI_STATE_CLOSE_WAIT },
		{ WAIT_FOR_FINISH_ACKNOWLEDGE, TCPI_STATE_LAST_ACK },
		{ FINISH_SENT, TCPI_STATE_FIN_WAIT1 },
		{ FINISH_ACKNOWLEDGED, TCPI_STATE_FIN_WAIT2 },
		{ CLOSING, TCPI_STATE_CLOSING },
		{ TIME_WAIT, TCPI_STATE_TIME_WAIT }
	};

	memset(&info, 0, sizeof(info));

	for (size_t i = 0; i < B_COUNT_OF(kStates); i++) {
		if (kStates[i].state == fState)
			info.tcpi_state = kStates[i].info;
	}

	if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0)
		info.tcpi_options |= TCPI_OPT_TIMESTAMPS;
	if ((fFlags & FLAG_OPTION_SACK_PERMITTED) != 0)
		info.tcpi_options |= TCPI_OPT_SACK;
	if ((fFlags & FLAG_OPTION_WINDOW_SCALE) != 0) {
		info.tcpi_options |= TCPI_OPT_WSCALE;
		info.tcpi_snd_wscale = fSendWindowShift;
		info.tcpi_rcv_wscale = fReceiveWindowShift;
	}

	const uint32 segmentSize = max_c(fSendMaxSegmentSize, (uint32)1);
	info.tcpi_rto = fRetransmitTimeout;
	info.tcpi_snd_mss = fSendMaxSegmentSize;
	info.tcpi_rcv_mss = fReceiveMaxSegmentSize;
	info.tcpi_advmss = fReceiveMaxSegmentSize;
	info.tcpi_unacked = ((fSendMax - fSendUnacknowledged).Number()
		+ segmentSize - 1) / segmentSize;
	for (int32 i = 0; i < fScoreboardCount; i++) {
		info.tcpi_sacked += ((fScoreboard[i].right - fScoreboard[i].left)
			.Number() + segmentSize - 1) / segmentSize;
	}
	if (fLastReceiveTime > 0) {
		info.tcpi_last_data_recv = info.tcpi_last_ack_recv
			= (system_time() - fLastReceiveTime) / 1000;
	}
	if (fSmoothedRTT >= 0) {
		info.tcpi_rtt = fSmoothedRTT;
		info.tcpi_rttvar = fRTTVariation;
	}
	info.tcpi_snd_ssthresh = fSlowStartThreshold / segmentSize;
	info.tcpi_snd_cwnd = fCongestionWindow / segmentSize;
	info.tcpi_rcv_space = fReceiveQueue.Size();
	info.tcpi_total_retrans = fTotalRetransmits;
}


status_t
TCPEndpoint::GetOption(int option, void* _value, int* _length)
{
	if (*_length < (int)sizeof(int))
		return B_BAD_VALUE;

	int* value = (int*)_value;

	MutexLocker _(fLock);

	switch (option) {
		case TCP_NODELAY:
			if ((fOptions & TCP_NODELAY) != 0)
				*value = 1;
			else
				*value = 0;
			*_length = sizeof(int);
			return B_OK;

		case TCP_NOPUSH:
			*value = (fOptions & TCP_NOPUSH) != 0 ? 1 : 0;
			*_length = sizeof(int);
			return B_OK;

		case TCP_NOTSENT_LOWAT:
			*value = fNotSentLowWaterMark;
			*_length = sizeof(int);
			return B_OK;

		case TCP_INFO:
		{
			tcp_info info;
			_FillInfo(info);
			*_length = min_c(*_length, (int)sizeof(info));
			memcpy(_value, &info, *_length);
			return B_OK;
		}

		case TCP_MAXSEG:
			*value = fReceiveMaxSegmentSize;
			*_length = sizeof(int);
			return B_OK;

		case TCP_USER_TIMEOUT:
			*value = fUserTimeout / 1000;
			return B_OK;

		case TCP_KEEPIDLE:
			*value = fKeepAliveIdle / 1000000;
			return B_OK;

		case TCP_KEEPINTVL:
			*value = fKeepAliveInterval / 1000000;
			return B_OK;

		case TCP_KEEPCNT:
			*value = fKeepAliveCount;
			return B_OK;

		default:
			return B_BAD_VALUE;
	}
}


status_t
TCPEndpoint::SetOption(int option, const void* _value, int length)
{
	if (length != sizeof(int))
		return B_BAD_VALUE;

	const int value = *(const int*)_value;

	MutexLocker _(fLock);

	switch (option) {
		case TCP_NODELAY:
			if (value)
				fOptions |= TCP_NODELAY;
			else
				fOptions &= ~TCP_NODELAY;
			return B_OK;

		case TCP_NOPUSH:
			if (value)
				fOptions |= TCP_NOPUSH;
			else if ((fOptions & TCP_NOPUSH) != 0) {
				fOptions &= ~TCP_NOPUSH;
				_SendQueued();
			}
			return B_OK;

		case TCP_NOTSENT_LOWAT:
			fNotSentLowWaterMark = value;
			if (is_writable(fState))
				_NotifyWriter();
			return B_OK;

		case TCP_USER_TIMEOUT:
			if (value < 0)
				return B_BAD_VALUE;
			fUserTimeout = value * 1000LL;
			return B_OK;

		case TCP_KEEPIDLE:
			if (value < 1 || value > TCP_MAX_KEEPALIVE_IDLE)
				return B_BAD_VALUE;
			fKeepAliveIdle = value * 1000000LL;
			_UpdateKeepAliveTimer();
			return B_OK;

		case TCP_KEEPINTVL:
			if (value < 1 || value > TCP_MAX_KEEPALIVE_INTERVAL)
				return B_BAD_VALUE;
			fKeepAliveInterval = value * 1000000LL;
			_UpdateKeepAliveTimer();
			return B_OK;

		case TCP_KEEPCNT:
			if (value < 1 || value > TCP_MAX_KEEPALIVE_PROBES)
				return B_BAD_VALUE;
			fKeepAliveCount = value;
			return B_OK;

		default:
			return B_BAD_VALUE;
	}
}


//	#pragma mark - misc


bool
TCPEndpoint::IsBound() const
{
	return !LocalAddress().IsEmpty(true);
}


bool
TCPEndpoint::IsLocal() const
{
	return (fFlags & FLAG_LOCAL) != 0;
}


status_t
TCPEndpoint::DelayedAcknowledge()
{
	// ACKs "MUST" be generated within 500ms of the first unACKed packet, and
	// "SHOULD" be for at least every second full-size segment. (RFC 5681 § 4.2)

	// a full-size segment carries the timestamp option, if it is used
	uint32 segmentSize = fReceiveMaxSegmentSize;
	if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0 && segmentSize > 12)
		segmentSize -= 12;

	if ((fReceiveNext - fLastAcknowledgeSent).Number() >= segmentSize * 2) {
		// Acknowledge every second full-size segment right away. This used
		// to set the delayed ACK timer to 0 instead, so that every ACK of a
		// bulk transfer waited for the stack's one timer thread, and a
		// slow timer thread (thousands of timers) throttled every download
		// (airos-works/haiku#121).
		return _SendAcknowledge();
	}

	if (gStackModule->is_timer_active(&fDelayedAcknowledgeTimer))
		return B_OK;

	bigtime_t delay = TCP_DELAYED_ACKNOWLEDGE_TIMEOUT;
	if (IsLocal()) {
		// The round trip on a local route takes microseconds: holding an
		// acknowledgement back for the full timeout only stalls a sender
		// that waits for it, for instance on a full send buffer.
		delay = TCP_LOCAL_DELAYED_ACKNOWLEDGE_TIMEOUT;
	}
	gStackModule->set_timer(&fDelayedAcknowledgeTimer, delay);
	T(TimerSet(this, "delayed ack", delay));
	return B_OK;
}


void
TCPEndpoint::_StartPersistTimer()
{
	gStackModule->set_timer(&fPersistTimer, TCP_PERSIST_TIMEOUT);
	T(TimerSet(this, "persist", TCP_PERSIST_TIMEOUT));
}


void
TCPEndpoint::_EnterTimeWait()
{
	TRACE("_EnterTimeWait()");

	if (fState == TIME_WAIT)
		_CancelConnectionTimers();

	_UpdateTimeWait();
}


void
TCPEndpoint::_UpdateTimeWait()
{
	gStackModule->set_timer(&fTimeWaitTimer, TCP_MAX_SEGMENT_LIFETIME << 1);
	T(TimerSet(this, "time-wait", TCP_MAX_SEGMENT_LIFETIME << 1));
}


void
TCPEndpoint::_CancelConnectionTimers()
{
	gStackModule->cancel_timer(&fRetransmitTimer);
	T(TimerSet(this, "retransmit", -1));
	gStackModule->cancel_timer(&fPersistTimer);
	T(TimerSet(this, "persist", -1));
	gStackModule->cancel_timer(&fPacingTimer);
	gStackModule->cancel_timer(&fDelayedAcknowledgeTimer);
	T(TimerSet(this, "delayed ack", -1));
	gStackModule->cancel_timer(&fKeepAliveTimer);
	T(TimerSet(this, "keepalive", -1));
}


/*!	Drops a synchronized connection the peer no longer answers, or that lost
	its local address: no reset can reach the peer. Readers, writers and
	select()/poll() waiters see \a error.
*/
void
TCPEndpoint::_Drop(status_t error, const char* reason)
{
	dprintf("tcp: dropping connection %s -> %s (%s): %s\n",
		PrintAddress(*LocalAddress()), PrintAddress(*PeerAddress()),
		name_for_state(fState), reason);

	_HandleReset(error);
}


/*!	Returns whether the peer owes us an acknowledgement: data or a FIN is
	unacknowledged, or data its window allows could not be sent (a local
	error). A zero window (persist state) is not counted.
*/
bool
TCPEndpoint::_IsWaitingForPeer() const
{
	if (fSendUnacknowledged < fSendMax)
		return true;

	// (a FIN doesn't need the window)
	return fSendQueue.Used() > 0
		? fSendWindow > 0 : state_needs_finish(fState);
}


/*!	Called when the local address of this connection might have been removed
	from its interface. If no interface has it anymore, the connection can
	never send or receive again: abort it at once instead of letting it
	retransmit until it times out.
	The caller must hold a reference to the socket.
*/
void
TCPEndpoint::AbortIfLocalAddressRemoved()
{
	MutexLocker locker(fLock);

	switch (fState) {
		case SYNCHRONIZE_SENT:
		case SYNCHRONIZE_RECEIVED:
		case ESTABLISHED:
		case FINISH_RECEIVED:
		case WAIT_FOR_FINISH_ACKNOWLEDGE:
		case FINISH_SENT:
		case FINISH_ACKNOWLEDGED:
		case CLOSING:
			break;

		default:
			return;
	}

	if (LocalAddress().IsEmpty(false)
		|| gDatalinkModule->is_local_address(Domain(), *LocalAddress(), NULL,
			NULL)) {
		return;
	}

	_Drop(ECONNABORTED, "local address removed");
}


/*!	SO_KEEPALIVE was set or cleared. */
void
TCPEndpoint::KeepAliveChanged()
{
	MutexLocker locker(fLock);
	_UpdateKeepAliveTimer();
}


void
TCPEndpoint::_UpdateKeepAliveTimer()
{
	if ((socket->options & SO_KEEPALIVE) == 0
		|| (fState != ESTABLISHED && fState != FINISH_RECEIVED)) {
		gStackModule->cancel_timer(&fKeepAliveTimer);
		return;
	}

	bigtime_t delay = fKeepAliveIdle;
	if (fKeepAliveProbes > 0)
		delay = fKeepAliveInterval;
	else if (fLastReceiveTime != 0)
		delay -= system_time() - fLastReceiveTime;
	if (delay < 0)
		delay = 0;

	gStackModule->set_timer(&fKeepAliveTimer, delay);
	T(TimerSet(this, "keepalive", delay));
}


/*!	The keepalive timer: probes a connection that has been idle for
	fKeepAliveIdle every fKeepAliveInterval, and drops it after
	fKeepAliveCount unanswered probes (RFC 1122 4.2.3.6).
*/
void
TCPEndpoint::_KeepAlive()
{
	if ((socket->options & SO_KEEPALIVE) == 0
		|| (fState != ESTABLISHED && fState != FINISH_RECEIVED))
		return;

	bigtime_t delay = fKeepAliveIdle;

	if (fSendQueue.Used() > 0) {
		// The retransmit or persist timer is watching the peer already
		// (as Linux, which doesn't probe with data in flight either).
		fKeepAliveProbes = 0;
	} else {
		const bigtime_t idle = system_time() - fLastReceiveTime;
		if (idle >= fKeepAliveIdle) {
			if ((fUserTimeout > 0 && fKeepAliveProbes > 0
					&& idle >= fUserTimeout)
				|| (fUserTimeout == 0 && fKeepAliveProbes >= fKeepAliveCount)) {
				_Drop(ETIMEDOUT, "keepalive probes unanswered");
				return;
			}

			_SendKeepAlive();
			fKeepAliveProbes++;
			delay = fKeepAliveInterval;
		} else
			delay = fKeepAliveIdle - idle;
	}

	gStackModule->set_timer(&fKeepAliveTimer, delay);
	T(TimerSet(this, "keepalive", delay));
}


/*!	Sends a keepalive probe: an empty segment one below SND.UNA, which is
	outside the peer's window, so that it must answer with an ACK (RFC 1122
	4.2.3.6, RFC 9293 3.10.7.4). The persist timer probes a closed window
	with it too, as Linux does: the answer carries the peer's window.
*/
status_t
TCPEndpoint::_SendKeepAlive()
{
	if (fRoute == NULL)
		return B_ERROR;

	tcp_segment_header segment = _PrepareSendSegment();

	net_buffer* buffer = gBufferModule->create(256);
	if (buffer == NULL)
		return B_NO_MEMORY;

	const tcp_sequence sendNext = fSendNext;
	fSendNext = fSendUnacknowledged.Number() - 1;

	status_t status = _PrepareAndSend(segment, buffer, true);

	fSendNext = sendNext;
	return status;
}


/*!	What could not be sent, for a reason that has nothing to do with the peer,
	is tried again when the retransmit timer runs out.
*/
void
TCPEndpoint::_RetrySendLater()
{
	if (!gStackModule->is_timer_active(&fRetransmitTimer)) {
		gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
		T(TimerSet(this, "retransmit", fRetransmitTimeout));
	}
}


/*!	Sends the FIN flag to the peer when the connection is still open.
	Moves the endpoint to the next state depending on where it was.
*/
status_t
TCPEndpoint::_Disconnect(bool closing)
{
	if (fState == SYNCHRONIZE_RECEIVED || fState == ESTABLISHED) {
		// We "should send a RST if there is any unread received data,
		// or if any new data is received" (RFC 2525 § 2.17). This
		// isn't a TCP state, so use a flag.
		if (closing && fReceiveQueue.Available() > 0)
			fFlags |= FLAG_USER_CLOSED;
		fState = FINISH_SENT;
	} else if (fState == FINISH_RECEIVED)
		fState = WAIT_FOR_FINISH_ACKNOWLEDGE;
	else
		return B_OK;

	T(State(this));

	// If the FIN cannot leave now (the device's queue is full), the
	// retransmit timer sends it later, like data. Going back to the previous
	// state lost it: nothing tried again, shutdown() succeeded, and the peer
	// waited for the end of the stream for ever.
	if (_SendQueued() != B_OK && (fFlags & FLAG_USER_CLOSED) == 0)
		_RetrySendLater();

	if ((fFlags & FLAG_USER_CLOSED) != 0)
		fState = CLOSED;

	return B_OK;
}


void
TCPEndpoint::_MarkEstablished()
{
	fState = ESTABLISHED;
	fFlags |= FLAG_WAS_ESTABLISHED;
	T(State(this));

	fLastReceiveTime = system_time();
	fKeepAliveProbes = 0;
	_UpdateKeepAliveTimer();

	gSocketModule->set_connected(socket);
	if (gSocketModule->has_parent(socket))
		release_sem_etc(fAcceptSemaphore, 1, B_DO_NOT_RESCHEDULE);

	fSendCondition.NotifyAll();
	gSocketModule->notify(socket, B_SELECT_WRITE, _SendQueueFree());
}


status_t
TCPEndpoint::_WaitForEstablished(MutexLocker &locker, bigtime_t timeout)
{
	// TODO: Checking for CLOSED seems correct, but breaks several neon tests.
	// When investigating this, also have a look at _Close() and _HandleReset().
	while (fState < ESTABLISHED/* && fState != CLOSED*/) {
		if (socket->error != B_OK)
			return socket->error;

		status_t status = _WaitForCondition(fSendCondition, locker, timeout);
		if (status < B_OK)
			return status;
	}

	return B_OK;
}


/*!	What a send on a CLOSED endpoint returns. As long as the error that
	ended the connection (reset, timed out, aborted, refused) is pending, every
	send reports it, without a signal, so that a caller learns why the
	connection is gone however often it retries. Without a pending error (an
	orderly close, or getsockopt(SO_ERROR) consumed it) a connection that had
	been established fails with EPIPE and SIGPIPE, as it does in the closing
	states before CLOSED; one that never was reports ENOTCONN.
*/
status_t
TCPEndpoint::_ClosedSendStatus() const
{
	// read it only once: SO_ERROR clears it without holding our lock
	status_t error = socket->error;
	if (error != B_OK)
		return error;

	return (fFlags & FLAG_WAS_ESTABLISHED) != 0 ? EPIPE : ENOTCONN;
}


//	#pragma mark - receive


void
TCPEndpoint::_Close()
{
	_CancelConnectionTimers();
	fState = CLOSED;
	T(State(this));

	fFlags |= FLAG_DELETE_ON_CLOSE;

	fSendCondition.NotifyAll();
	_NotifyReader();

	if (gSocketModule->has_parent(socket)) {
		// We still have a parent - obviously, we haven't been accepted yet,
		// so no one could ever close us.
		_CancelConnectionTimers();
		gSocketModule->set_aborted(socket);
	}
}


void
TCPEndpoint::_HandleReset(status_t error)
{
	_Close();

	gSocketModule->notify(socket, B_SELECT_ERROR, error);
}


void
TCPEndpoint::_DuplicateAcknowledge(tcp_segment_header &segment)
{
	if (fDuplicateAcknowledgeCount == 0)
		fPreviousFlightSize = (fSendMax - fSendUnacknowledged).Number();

	// Limited transmit and recovery send new data at fSendMax. After a
	// timeout, slow start is still resending from fSendNext, behind
	// fSendMax: leaving fSendNext at fSendMax stopped that resend until the
	// next timeout, as the window then counted everything up to fSendMax as
	// in flight - chains of 200 ms stalls (airos-works/haiku#125).
	// Only then: when fSendNext was at fSendMax, putting it back behind the
	// new data just sent made the next send repeat that data, two segments
	// resent for nothing at every reordering (#113).
	const tcp_sequence sendNext = fSendNext;
	const bool resending = fSendNext < fSendMax;

	if (++fDuplicateAcknowledgeCount < 3) {
		if (fSendQueue.Available(fSendMax) != 0 && fSendWindow != 0) {
			fSendNext = fSendMax;
			fCongestionWindow += fDuplicateAcknowledgeCount * fSendMaxSegmentSize;
			_SendQueued();
			TRACE("_DuplicateAcknowledge(): packet sent under limited transmit on receipt of dup ack");
			fCongestionWindow -= fDuplicateAcknowledgeCount * fSendMaxSegmentSize;
			if (resending && sendNext < fSendNext)
				fSendNext = sendNext;
		}
	}

	// Early retransmit (RFC 5827): when the peer reported everything up to
	// fSendMax and nothing more is queued, no further duplicate ACKs can
	// come - with fewer than four segments out, or as the answer to a tail
	// loss probe. (Mid-transfer, a send queue that ran dry for a moment
	// made it cut the window early.)
	if (fDuplicateAcknowledgeCount < 3
		&& (fFlags & (FLAG_OPTION_SACK_PERMITTED | FLAG_RECOVERY))
			== FLAG_OPTION_SACK_PERMITTED
		&& fScoreboardCount > 0
		&& fScoreboard[fScoreboardCount - 1].right == fSendMax
		&& fSendQueue.Available(fSendMax) == 0
		&& ((fFlags & FLAG_PROBE_SENT) != 0
			|| (fSendMax - fSendUnacknowledged).Number()
				< 4 * fSendMaxSegmentSize)) {
		fDuplicateAcknowledgeCount = 3;
	}

	if (fDuplicateAcknowledgeCount == 3) {
		if (tcp_sequence(segment.acknowledge - 1) > fRecover
			|| (fCongestionWindow > fSendMaxSegmentSize
				&& (fSendUnacknowledged - fPreviousHighestAcknowledge).Number()
					<= 4 * fSendMaxSegmentSize)) {
			fFlags |= FLAG_RECOVERY;
			NET_STAT_INC(gStackModule, tcp_fast_recoveries);
			_SaveForUndo();
			fRecover = fSendMax - 1;
			fSlowStartThreshold = _CubicCongestionEvent(fPreviousFlightSize);
			const bool sack = (fFlags & FLAG_OPTION_SACK_PERMITTED) != 0;
			// With SACK the pipe tells what is in flight, so the window is
			// not inflated (RFC 6675); NewReno inflates it by the three
			// segments that left the network.
			fCongestionWindow = fSlowStartThreshold
				+ (sack ? 0 : 3 * fSendMaxSegmentSize);
			_ResendFirstUnacknowledged();
			if (sack) {
				fSendNext = fSendMax;
				_RecoverySend();
			}
			TRACE("_DuplicateAcknowledge(): packet sent under fast restransmit on the receipt of 3rd dup ack");
		} else if ((fFlags & FLAG_OPTION_SACK_PERMITTED) != 0
			&& (fFlags & FLAG_RECOVERY) == 0) {
			// A loss among what the last recovery sent: the window was
			// already reduced for it (RFC 6582 avoids reducing it twice),
			// but with SACK the hole can still be repaired now. Waiting
			// sent hundreds of segments past it and ended in a retransmit
			// timeout (airos-works/haiku#125).
			fFlags |= FLAG_RECOVERY;
			fRecover = fSendMax - 1;
			_ResendFirstUnacknowledged();
			fSendNext = fSendMax;
			_RecoverySend();
		}
	} else if (fDuplicateAcknowledgeCount > 3
		&& (fFlags & FLAG_RECOVERY) != 0
		&& (fFlags & FLAG_OPTION_SACK_PERMITTED) != 0) {
		// RFC 6675: holes first, then new data, while the pipe has room.
		// Inflating the window by a segment per duplicate ACK instead kept
		// the bottleneck queue as full as it was when it overflowed, and
		// the hole retransmissions died in it too - a timeout and a resend
		// of everything (airos-works/haiku#125).
		_RecoverySend();
	} else if (fDuplicateAcknowledgeCount > 3) {
		uint32 flightSize = (fSendMax - fSendUnacknowledged).Number();
		if ((fDuplicateAcknowledgeCount - 3) * fSendMaxSegmentSize <= flightSize)
			fCongestionWindow += fSendMaxSegmentSize;

		// With SACK, every duplicate ACK in recovery may repair one more hole
		// instead of waiting a round trip for each (RFC 6675)
		if ((fFlags & FLAG_RECOVERY) != 0)
			_RetransmitNextHole();

		// a fast retransmit the pacing held back goes before new data:
		// sending new data from fSendMax forgot it until the retransmit
		// timeout
		if ((fFlags & FLAG_RECOVERY) != 0 && !_ResendFirstUnacknowledged())
			return;

		if (fSendQueue.Available(fSendMax) != 0) {
			fSendNext = fSendMax;
			_SendQueued();
			if ((fFlags & FLAG_RECOVERY) == 0 && resending
				&& sendNext < fSendNext)
				fSendNext = sendNext;
		}
	}
}


/*!	Adds the SACK blocks of \a segment to the scoreboard. Blocks outside
	what is in flight (old ones, D-SACK) are ignored. When the scoreboard is
	full, the highest ranges go first: the holes near fSendUnacknowledged
	matter most.
	Returns whether the blocks reported data that was not reported before.
*/
bool
TCPEndpoint::_UpdateScoreboard(const tcp_segment_header& segment)
{
	if ((fFlags & FLAG_OPTION_SACK_PERMITTED) == 0)
		return false;

	bool reported = false;

	for (int i = 0; i < segment.sackCount; i++) {
		tcp_sequence left = segment.sacks[i].left_edge;
		tcp_sequence right = segment.sacks[i].right_edge;
		if (!(left < right) || fSendMax < right
			|| right <= fSendUnacknowledged)
			continue;
		if (left < fSendUnacknowledged)
			left = fSendUnacknowledged;

		// merge with every range it overlaps or touches
		int32 index = 0;
		while (index < fScoreboardCount
			&& fScoreboard[index].right < left)
			index++;
		int32 end = index;
		while (end < fScoreboardCount && !(right < fScoreboard[end].left)) {
			if (fScoreboard[end].left < left)
				left = fScoreboard[end].left;
			if (right < fScoreboard[end].right)
				right = fScoreboard[end].right;
			end++;
		}

		int32 removed = end - index;
		if (removed != 1 || left < fScoreboard[index].left
			|| fScoreboard[index].right < right)
			reported = true;
		if (removed == 0) {
			// a new range at index
			if (fScoreboardCount == kScoreboardSize) {
				if (index == kScoreboardSize)
					continue;
				fScoreboardCount--;
			}
			for (int32 j = fScoreboardCount; j > index; j--)
				fScoreboard[j] = fScoreboard[j - 1];
			fScoreboardCount++;
		} else if (removed > 1) {
			for (int32 j = end; j < fScoreboardCount; j++)
				fScoreboard[j - removed + 1] = fScoreboard[j];
			fScoreboardCount -= removed - 1;
		}
		fScoreboard[index].left = left;
		fScoreboard[index].right = right;
	}

	return reported;
}


/*!	Drops what fSendUnacknowledged passed from the scoreboard. */
void
TCPEndpoint::_PruneScoreboard()
{
	int32 index = 0;
	while (index < fScoreboardCount
		&& fScoreboard[index].right <= fSendUnacknowledged)
		index++;
	if (index > 0) {
		for (int32 j = index; j < fScoreboardCount; j++)
			fScoreboard[j - index] = fScoreboard[j];
		fScoreboardCount -= index;
	}
	if (fScoreboardCount > 0 && fScoreboard[0].left < fSendUnacknowledged)
		fScoreboard[0].left = fSendUnacknowledged;

	if (fHighRetransmitted < fSendUnacknowledged)
		fHighRetransmitted = fSendUnacknowledged;
}


/*!	The next range to retransmit in fast recovery: the first one from
	fHighRetransmitted on that the peer has not reported, below data it did
	report (RFC 6675 NextSeg(), rule 1).
*/
bool
TCPEndpoint::_NextHole(tcp_sequence& start, uint32& length) const
{
	start = fHighRetransmitted;
	if (start < fSendUnacknowledged)
		start = fSendUnacknowledged;

	for (int32 i = 0; i < fScoreboardCount; i++) {
		if (start < fScoreboard[i].left) {
			length = (fScoreboard[i].left - start).Number();
			return true;
		}
		if (start < fScoreboard[i].right)
			start = fScoreboard[i].right;
	}

	return false;
}


/*!	In fast recovery with SACK, retransmits one segment of the next hole.
	Returns false when the scoreboard names no hole (or SACK is not in use),
	so that the caller can fall back to NewReno.
*/
bool
TCPEndpoint::_RetransmitNextHole()
{
	tcp_sequence start;
	uint32 length;
	if (fScoreboardCount == 0 || !_NextHole(start, length))
		return false;

	tcp_segment_header segment = _PrepareSendSegment();
	uint32 optionsLength = tcp_options_length(segment);
	uint32 segmentMaxSize = fSendMaxSegmentSize > optionsLength
		? fSendMaxSegmentSize - optionsLength : 0;
	length = min_c(length, segmentMaxSize);
	length = min_c(length, (uint32)fSendQueue.Available(start));
	if (length == 0)
		return false;

	net_buffer* buffer = gBufferModule->create(256);
	if (buffer == NULL)
		return false;
	if (fSendQueue.Get(buffer, start, length) != B_OK) {
		gBufferModule->free(buffer);
		return false;
	}

	tcp_sequence next = fSendNext;
	fSendNext = start;
	status_t status = _PrepareAndSend(segment, buffer, true);
	fSendNext = next;
	if (status != B_OK)
		return false;

	fHighRetransmitted = start + length;
	fLastHoleResentBefore = fSendMax;
	if (start == fSendUnacknowledged)
		_NoteFirstHoleResent();
	return true;
}


/*!	RFC 6675 pipe: what is in the network. Data above the highest range the
	peer reported is; holes below it are lost, unless they were retransmitted
	(below fHighRetransmitted); reported ranges are not.
*/
uint32
TCPEndpoint::_Pipe() const
{
	if (fScoreboardCount == 0)
		return (fSendMax - fSendUnacknowledged).Number();

	uint32 pipe = (fSendMax - fScoreboard[fScoreboardCount - 1].right).Number();
	tcp_sequence position = fSendUnacknowledged;
	for (int32 i = 0; i < fScoreboardCount; i++) {
		tcp_sequence end = fScoreboard[i].left;
		if (fHighRetransmitted < end)
			end = fHighRetransmitted;
		if (position < end)
			pipe += (end - position).Number();
		position = fScoreboard[i].right;
	}
	return pipe;
}


/*!	Fast recovery with SACK: while the pipe has room for a segment, sends the
	next hole, else a segment of new data (RFC 6675 5, NextSeg rules 1-2).
*/
void
TCPEndpoint::_RecoverySend()
{
	// A lost resend of the first hole (as RACK sees it, RFC 8985): data
	// sent after it was reported, and the hole is still open. Only the
	// retransmit timeout repaired it before, with the window down to one
	// segment (airos-works/haiku#125).
	// When even the last hole resend went before data that was reported
	// since, every resend still open was lost: a queue that overflowed
	// took the whole burst of them, and they came back one per round trip
	// as each became the first hole - seconds, then a timeout. They are
	// all repaired again then.
	if (fFirstHoleResentAt == fSendUnacknowledged
		&& fSendUnacknowledged < fFirstHoleResentBefore
		&& fScoreboardCount > 0
		&& fFirstHoleResentBefore < fScoreboard[fScoreboardCount - 1].right
		&& fLastHoleResentBefore < fScoreboard[fScoreboardCount - 1].right
		&& fSendUnacknowledged < fHighRetransmitted) {
		fHighRetransmitted = fSendUnacknowledged;
	} else if (fFirstHoleResentAt == fSendUnacknowledged
		&& fSendUnacknowledged < fFirstHoleResentBefore
		&& fScoreboardCount > 0
		&& fFirstHoleResentBefore < fScoreboard[fScoreboardCount - 1].right) {
		fSendNext = fSendUnacknowledged;
		_SendQueued();
		const bool sent = fSendUnacknowledged < fSendNext;
		fSendNext = fSendMax;
		if (!sent)
			return;
			// (held back by the pacing, whose timer comes back here)
		_NoteFirstHoleResent();
	}

	for (int32 i = 0; i < 64; i++) {
		if (_Pipe() + fSendMaxSegmentSize > fCongestionWindow)
			return;
		tcp_sequence holeStart;
		uint32 holeLength;
		if (fScoreboardCount > 0 && _NextHole(holeStart, holeLength)) {
			// Resends are paced like everything else: sent at line rate,
			// they flooded the bottleneck again right after the loss that
			// started the recovery (185 frames within a millisecond from
			// the X399, #113).
			if (!_PacingAllows(min_c(holeLength, fSendMaxSegmentSize)))
				return;
			if (_RetransmitNextHole())
				continue;
		}

		if (fSendQueue.Available(fSendMax) == 0 || fSendWindow == 0)
			return;
		// one segment of new data: _SendQueued() measures the window by
		// what was sent, not by the pipe
		const tcp_sequence sendMax = fSendMax;
		const uint32 window = fCongestionWindow;
		fCongestionWindow = (fSendMax - fSendUnacknowledged).Number()
			+ fSendMaxSegmentSize;
		fSendNext = fSendMax;
		_SendQueued();
		fCongestionWindow = window;
		if (fSendMax == sendMax)
			return;
	}
}


/*!	Remembers that the first hole was resent, and how far data had been sent
	then (see _RecoverySend()).
*/
void
TCPEndpoint::_NoteFirstHoleResent()
{
	fFirstHoleResentAt = fSendUnacknowledged;
	fFirstHoleResentBefore = fSendMax;
	fLastHoleResentBefore = fSendMax;
}


/*!	Starts the sequence numbers that loss recovery compares in the send
	space. They were 0, which half of all initial sequence numbers place
	ahead of everything sent: comparisons are modulo 2^32. Until the first
	fast retransmit overwrote it, fHighRetransmitted then said every hole
	was resent already, so the first resend was skipped and only the
	retransmit timeout repaired the loss (airos-works/haiku#125).
*/
void
TCPEndpoint::_InitRecoveryMarks(tcp_sequence initial)
{
	fPreviousHighestAcknowledge = initial;
	fHighRetransmitted = initial;
	fFirstHoleResentAt = initial;
	fFirstHoleResentBefore = initial;
	fLastHoleResentBefore = initial;
	fHystartRoundEnd = initial;
}


/*!	Before fast recovery cuts the window: remembers it, so that it can be
	restored when every resend turns out to have been unnecessary. When an
	earlier recovery still waits for its D-SACKs, the older, larger window
	is kept, and both are undone together.
*/
void
TCPEndpoint::_SaveForUndo()
{
	if (fUndoRetransmits > 0) {
		if (fUndoCongestionWindow < fCongestionWindow)
			fUndoCongestionWindow = fCongestionWindow;
		return;
	}

	fUndoRetransmits = 0;
	fUndoMarker = fSendUnacknowledged;
	fUndoCongestionWindow = fCongestionWindow;
	fUndoSlowStartThreshold = fSlowStartThreshold;
	fUndoCubicMaxWindow = fCubicMaxWindow;
	fUndoCubicOrigin = fCubicOrigin;
	fUndoCubicK = fCubicK;
	fUndoCubicEpochStart = fCubicEpochStart;
}


/*!	A D-SACK (RFC 2883: a first block below the cumulative ACK, or inside
	the second block) reports data the peer got twice. Once all that fast
	recovery resent came back that way, nothing was lost: the path had
	reordered the segments, and the window is restored (RFC 3708, Linux's
	tcp_try_undo_dsack()). Without this, every reordering cut the window
	by 30% for good: 3 s instead of 1 s for 10 MB at 0.5% reordering.
*/
void
TCPEndpoint::_CheckDuplicateSack(const tcp_segment_header& segment)
{
	if (segment.sackCount == 0 || fUndoRetransmits <= 0)
		return;

	tcp_sequence left = segment.sacks[0].left_edge;
	tcp_sequence right = segment.sacks[0].right_edge;
	if (!(left < right))
		return;
	bool duplicate = right <= tcp_sequence(segment.acknowledge);
	if (!duplicate && segment.sackCount > 1) {
		duplicate = !(left < tcp_sequence(segment.sacks[1].left_edge))
			&& !(tcp_sequence(segment.sacks[1].right_edge) < right);
	}
	if (!duplicate || left < fUndoMarker)
		return;

	uint32 segmentSize = fSendMaxSegmentSize > 40
		? fSendMaxSegmentSize - 40 : fSendMaxSegmentSize;
	int32 segments = ((right - left).Number() + segmentSize - 1)
		/ segmentSize;
	fUndoRetransmits -= max_c(segments, (int32)1);
	if (fUndoRetransmits > 0)
		return;

	fUndoRetransmits = -1;
	NET_STAT_INC(gStackModule, tcp_recovery_undos);
	if (fCongestionWindow < fUndoCongestionWindow)
		fCongestionWindow = fUndoCongestionWindow;
	if (fSlowStartThreshold < fUndoSlowStartThreshold)
		fSlowStartThreshold = fUndoSlowStartThreshold;
	fCubicMaxWindow = fUndoCubicMaxWindow;
	fCubicOrigin = fUndoCubicOrigin;
	fCubicK = fUndoCubicK;
	fCubicEpochStart = fUndoCubicEpochStart;
}


/*!	In fast recovery, resends the first unacknowledged segment unless that
	was done already. Returns whether it has gone out: the pacing may hold
	it back, and then the pacing timer or the next duplicate ACK tries
	again (fHighRetransmitted stays below it). Without SACK nothing else
	remembered it: the next duplicate ACK sent new data instead, and only
	the retransmit timeout repaired the loss (airos-works/haiku#125).
	Leaves fSendNext after what it sent.
*/
bool
TCPEndpoint::_ResendFirstUnacknowledged()
{
	if (fSendUnacknowledged < fHighRetransmitted)
		return true;

	fSendNext = fSendUnacknowledged;
	_SendQueued();
	if (!(fSendUnacknowledged < fSendNext))
		return false;

	// the end of what was resent: a segment holds the MSS less the options,
	// so "+ fSendMaxSegmentSize" ran 12 bytes into the next hole, which then
	// counted as resent - a retransmit timeout after every partial ACK
	fHighRetransmitted = fSendNext;
	_NoteFirstHoleResent();
	return true;
}


/*!	The resend after a timeout: moves fSendNext past ranges the peer
	reported and returns how much follows until the next one.
*/
uint32
TCPEndpoint::_SkipReported()
{
	for (int32 i = 0; i < fScoreboardCount; i++) {
		if (fSendNext < fScoreboard[i].left)
			return (fScoreboard[i].left - fSendNext).Number();
		if (fSendNext < fScoreboard[i].right)
			fSendNext = fScoreboard[i].right;
	}
	return UINT32_MAX;
}


void
TCPEndpoint::_UpdateTimestamps(tcp_segment_header& segment,
	size_t segmentLength)
{
	if (fFlags & FLAG_OPTION_TIMESTAMP) {
		tcp_sequence sequence(segment.sequence);

		if (fLastAcknowledgeSent >= sequence
			&& fLastAcknowledgeSent < (sequence + segmentLength))
			fReceivedTimestamp = segment.timestamp_value;
	}
}


/*!	Grows the send queue of a connection whose application keeps it full,
	so that it holds two congestion windows: one in flight, and one the
	application fills meanwhile. With the fixed 64 KB, one connection could
	not have more than 64 KB in flight, which capped an upload at 3 Gbit/s on
	a LAN (airos-works/haiku#125). Linux does the same (tcp_sndbuf_expand()).
*/
void
TCPEndpoint::_UpdateSendBuffer()
{
	if ((fFlags & FLAG_AUTO_SEND_BUFFER_SIZE) == 0
		|| fSendQueue.Size() >= kMaxAutoSendBufferSize)
		return;

	// only while the application is waiting for room
	if (fSendQueue.Free() > fSendQueue.Size() / 2)
		return;

	uint32 window = fCongestionWindow;
	if (fSendMaxWindow > 0 && fSendMaxWindow < window)
		window = fSendMaxWindow;

	size_t target = min_c((size_t)window * 2, kMaxAutoSendBufferSize);
	if (target <= fSendQueue.Size())
		return;

	if (low_resource_state(B_KERNEL_RESOURCE_MEMORY) != B_NO_LOW_RESOURCE
		|| BufferQueue::IsMemoryTight())
		return;

	fSendQueue.SetMaxBytes(target);
	socket->send.buffer_size = target;
		// what SO_SNDBUF reports, and how much of a write the socket layer
		// hands over at once
}


/*!	A connection takes over the buffer sizes its listener was given with
	SO_SNDBUF and SO_RCVBUF, and keeps them. The socket layer reported them
	for the connection already, and the window shift of the SYN-ACK was
	computed from them, while the queues started at their default size and
	sized themselves (airos-works/haiku#173). The listener is also the only
	place to ask for a large window: the SYN-ACK fixes the shift before
	accept() returns the socket.
*/
void
TCPEndpoint::_InheritBufferSizes(TCPEndpoint* parent)
{
	if ((parent->fFlags & FLAG_AUTO_SEND_BUFFER_SIZE) == 0) {
		fSendQueue.SetMaxBytes(socket->send.buffer_size);
		fFlags &= ~FLAG_AUTO_SEND_BUFFER_SIZE;
	}
	if ((parent->fFlags & FLAG_AUTO_RECEIVE_BUFFER_SIZE) == 0) {
		fReceiveQueue.SetMaxBytes(socket->receive.buffer_size);
		fFlags &= ~FLAG_AUTO_RECEIVE_BUFFER_SIZE;
	}
}


void
TCPEndpoint::_UpdateReceiveBuffer()
{
	if (fReceiveWindowShift == 0 || fSmoothedRoundTripTime < 0)
		return;
	if ((fFlags & FLAG_AUTO_RECEIVE_BUFFER_SIZE) == 0)
		return;

	const uint64 maxWindowSize = UINT16_MAX << fReceiveWindowShift;
	if (fReceiveQueue.Size() == maxWindowSize) {
		// The window is already as large as it could be.
		return;
	}

	if (fReceiveSizingTimestamp == 0) {
		fReceiveSizingTimestamp = tcp_now();
		fReceiveSizingReference = fReceiveNext;
		return;
	}

	const uint32 received = (fReceiveNext - fReceiveSizingReference).Number();
	if (received < (fReceiveQueue.Size() / 2))
		return;

	const uint32 since = tcp_diff_timestamp(fReceiveSizingTimestamp);
	if (since == 0 || since < ((uint32)fSmoothedRoundTripTime * 2))
		return;

	fReceiveSizingTimestamp = tcp_now();
	fReceiveSizingReference = fReceiveNext;

	// TODO: add low_resource hook to reduce window sizes.
	if (low_resource_state(B_KERNEL_RESOURCE_MEMORY) != B_NO_LOW_RESOURCE
		|| BufferQueue::IsMemoryTight())
		return;

	// Target a window large enough to fit one second of traffic.
	const uint64 oneSecondReceive = (received * 1000LL) / since;
	if (fReceiveQueue.Size() >= oneSecondReceive)
		return;

	// Don't increase the window size too rapidly.
	uint32 newWindowSize = min_c(oneSecondReceive, UINT32_MAX);
	if (newWindowSize > (fReceiveQueue.Size() * 2))
		newWindowSize = fReceiveQueue.Size() * 2;

	// Round down to whole segments, then to what the window shift can
	// express. In bytes: the segment size used to be shifted first, and one
	// below 1 << shift (a small MTU, or the large shift a large SO_RCVBUF
	// gives) became 0, a kernel divide error (airos-works/haiku#173).
	if (fReceiveMaxSegmentSize > 0)
		newWindowSize -= newWindowSize % fReceiveMaxSegmentSize;
	newWindowSize = (newWindowSize >> fReceiveWindowShift)
		<< fReceiveWindowShift;

	if (newWindowSize > maxWindowSize)
		newWindowSize = maxWindowSize;
	if (fReceiveQueue.Size() >= newWindowSize)
		return;

	fReceiveQueue.SetMaxBytes(newWindowSize);
	TRACE("TCPEndpoint: updated receive buffer size to %" B_PRIu32 "\n", newWindowSize);
}


ssize_t
TCPEndpoint::_AvailableData() const
{
	// TODO: Refer to the FLAG_NO_RECEIVE comment above regarding
	//       the application of FLAG_NO_RECEIVE in listen()ing
	//       sockets.
	if (fState == LISTEN)
		return gSocketModule->count_connected(socket);
	if (fState == SYNCHRONIZE_SENT)
		return 0;

	ssize_t availableData = fReceiveQueue.Available();

	// Reading was shut down: once the queue is empty, that is the end of
	// the stream, also on an accepted socket (which has no FLAG_CAN_NOTIFY).
	if (availableData == 0 && (fFlags & FLAG_NO_RECEIVE) != 0)
		return ESHUTDOWN;
	// The same once the connection cannot bring any more data: the peer is done
	// after we were (CLOSING, TIME_WAIT), or the connection is gone.
	if (availableData == 0 && !_ShouldReceive()
		&& (fFlags & (FLAG_CAN_NOTIFY | FLAG_WAS_ESTABLISHED)) != 0)
		return ENOTCONN;
	if (availableData == 0 && (fState == FINISH_RECEIVED || fState == WAIT_FOR_FINISH_ACKNOWLEDGE))
		return ESHUTDOWN;
	return availableData;
}


void
TCPEndpoint::_NotifyReader()
{
	fReceiveCondition.NotifyAll();
	gSocketModule->notify(socket, B_SELECT_READ, _AvailableData());
}


/*!	Wakes whoever waits for room in the send queue, if there is enough of it.
	SO_SNDLOWAT may be changed at any time, so that is what send() goes by.
*/
void
TCPEndpoint::_NotifyWriter()
{
	const size_t free = _SendQueueFree();
	if (free >= net_socket_send_low_water(socket))
		fSendCondition.NotifyAll();
	gSocketModule->notify(socket, B_SELECT_WRITE, _SendSpace());
}


/*!	What a program that doesn't want to block may write: nothing while there is
	more data waiting than it wants to have (TCP_NOTSENT_LOWAT), so that it can
	still change its mind about what to send next.
*/
size_t
TCPEndpoint::_SendSpace()
{
	if (fNotSentLowWaterMark != 0
		&& fSendQueue.Available(fSendMax) >= fNotSentLowWaterMark)
		return 0;

	return _SendQueueFree();
}


/*!	What the receive queue has room for: less than its size allows for when
	memory is tight, but always enough for SO_RCVLOWAT. Nothing that would be
	refused, see BufferQueue::MemoryExceeded().
*/
size_t
TCPEndpoint::_ReceiveQueueFree() const
{
	const size_t minimum = socket->receive.low_water_mark;
	if (fReceiveQueue.MemoryExceeded(true, minimum))
		return 0;

	// What waits behind a gap lies within the window.
	const size_t size = fReceiveQueue.CurrentSize(minimum);
	const size_t used = fReceiveQueue.Available();
	return size > used ? size - used : 0;
}


/*!	What the send queue has room for: less than its size allows for when memory
	is tight, but always enough for SO_SNDLOWAT once everything is
	acknowledged. Tells the socket about it, too, which decides by the size of
	the queue when it is writable.
*/
size_t
TCPEndpoint::_SendQueueFree()
{
	const size_t size = fSendQueue.CurrentSize(socket->send.low_water_mark);
	socket->send_size_limit = size;
	return size > fSendQueue.Used() ? size - fSendQueue.Used() : 0;
}


bool
TCPEndpoint::_AddData(tcp_segment_header& segment, net_buffer* buffer)
{
	if ((segment.flags & TCP_FLAG_FINISH) != 0) {
		// Remember the position of the finish received flag
		fFinishReceived = true;
		fFinishReceivedAt = segment.sequence + buffer->size;
	}

	fReceiveQueue.Add(buffer, segment.sequence);
	fReceiveNext = fReceiveQueue.NextSequence();

	if (fFinishReceived) {
		// Set or reset the finish flag on the current segment
		if (fReceiveNext < fFinishReceivedAt)
			segment.flags &= ~TCP_FLAG_FINISH;
		else
			segment.flags |= TCP_FLAG_FINISH;
	}

	TRACE("  _AddData(): adding data, receive next = %" B_PRIu32 ". Now have %"
		B_PRIuSIZE " bytes.", fReceiveNext.Number(), fReceiveQueue.Available());

	_UpdateReceiveBuffer();

	if ((segment.flags & TCP_FLAG_PUSH) != 0)
		fReceiveQueue.SetPushPointer();

	return fReceiveQueue.Available() > 0;
}


void
TCPEndpoint::_PrepareReceivePath(tcp_segment_header& segment)
{
	fInitialReceiveSequence = segment.sequence;
	fFinishReceived = false;
	fReceiveSizingTimestamp = 0;

	// count the received SYN
	segment.sequence++;

	fReceiveNext = segment.sequence;
	fReceiveQueue.SetInitialSequence(segment.sequence);

	if ((fOptions & TCP_NOOPT) == 0) {
		if (segment.max_segment_size > 0) {
			// The maximum size of a segment that a TCP endpoint really sends,
			// the "effective send MSS", MUST be the smaller of the send MSS and
			// the largest transmission size permitted by the IP layer:
			fSendMaxSegmentSize = min_c(
				max_c((uint32)segment.max_segment_size, kMinimumSendSegmentSize),
				(uint32)_MaxSegmentSize(*PeerAddress()));
		}

		if (segment.options & TCP_HAS_WINDOW_SCALE) {
			fFlags |= FLAG_OPTION_WINDOW_SCALE;
			fSendWindowShift = segment.window_shift;
		} else {
			fFlags &= ~FLAG_OPTION_WINDOW_SCALE;
			fReceiveWindowShift = 0;
		}

		if (segment.options & TCP_HAS_TIMESTAMPS) {
			fFlags |= FLAG_OPTION_TIMESTAMP;
			fReceivedTimestamp = segment.timestamp_value;
		} else
			fFlags &= ~FLAG_OPTION_TIMESTAMP;

		if ((segment.options & TCP_SACK_PERMITTED) == 0) {
			fFlags &= ~FLAG_OPTION_SACK_PERMITTED;
			fFlags &= ~FLAG_AUTO_RECEIVE_BUFFER_SIZE;
		}
	}

	// RFC 6928: an initial window of ten segments, at most 14600 bytes
	// unless that is less than two segments
	fCongestionWindow = min_c(10 * fSendMaxSegmentSize,
		max_c(2 * fSendMaxSegmentSize, (uint32)14600));

	fSendMaxSegments = fCongestionWindow / fSendMaxSegmentSize;
	// "Arbitrarily high" (RFC 5681 3.1): the first slow start ends at the
	// first loss or when HyStart++ sees the round trip grow. The peer's
	// first window (which a SYN carries unscaled) ended it at a few dozen
	// segments against a receiver that sizes its buffer on the fly, and
	// the rest took one segment per round trip (airos-works/haiku#125).
	fSlowStartThreshold = kInitialSlowStartThreshold;
	fHystartRoundEnd = fSendMax;
}


bool
TCPEndpoint::_ShouldReceive() const
{
	if ((fFlags & FLAG_NO_RECEIVE) != 0)
		return false;

	return fState == ESTABLISHED || fState == FINISH_SENT
		|| fState == FINISH_ACKNOWLEDGED || fState == FINISH_RECEIVED;
}


int32
TCPEndpoint::_Spawn(TCPEndpoint* parent, tcp_segment_header& segment,
	net_buffer* buffer)
{
	MutexLocker locker(fLock);

	TRACE("Spawn()");
	// Reset local address, so we don't end up with an invalid address in case of failure
	(*LocalAddress())->sa_len = 0;

	if (ProtocolSocket::Open() != B_OK) {
		T(Error(this, "opening failed", __LINE__));
		goto abort;
	}

	// spawn_pending_socket() copies the listener's address, but this child
	// has not been entered in the endpoint manager's bound-socket table yet.
	// A failed bind (e.g. the interface went away during shutdown) must not
	// make the destructor try to remove a socket that was never inserted.
	socket->address.ss_len = 0;

	fState = SYNCHRONIZE_RECEIVED;
	T(Spawn(parent, this));

	fManager = parent->fManager;
	fPortOwner = parent->fPortOwner;

	if (fManager->BindChild(this, buffer->destination) != B_OK) {
		T(Error(this, "binding failed", __LINE__));
		goto abort;
	}
	_InheritBufferSizes(parent);
	if (_PrepareSendPath(buffer->source) != B_OK) {
		T(Error(this, "prepare send failed", __LINE__));
		goto abort;
	}

	fOptions = parent->fOptions;
	fUserTimeout = parent->fUserTimeout;
	fKeepAliveIdle = parent->fKeepAliveIdle;
	fKeepAliveInterval = parent->fKeepAliveInterval;
	fKeepAliveCount = parent->fKeepAliveCount;
	fAcceptSemaphore = parent->fAcceptSemaphore;

	_PrepareReceivePath(segment);

	// send SYN+ACK
	if (_SendAcknowledge() != B_OK) {
		T(Error(this, "sending failed", __LINE__));
		goto abort;
	}

	// Arm the retransmit timer for it, exactly as Connect() does for the SYN
	// it sends. Without this, a lost SYN-ACK was repaired only when the peer's
	// own SYN retransmission arrived: the recovery became the peer's RTO
	// rather than ours, and a peer with a shorter connect timeout than our
	// silence took the connection with it. The timer also bounds the lifetime
	// of the half-open connection (see _Retransmit()).
	fRetransmitInitialCount = 0;
	gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
	T(TimerSet(this, "retransmit", fRetransmitTimeout));

	segment.flags &= ~TCP_FLAG_SYNCHRONIZE;
		// we handled this flag now, it must not be set for further processing

	return _Receive(segment, buffer);

abort:
	// No application can accept this incomplete connection. Remove it from
	// the listener's backlog now; set_aborted() can drop its last reference
	// and destroy this endpoint, so release the endpoint lock first.
	fState = CLOSED;
	_CancelConnectionTimers();
	locker.Unlock();
	gSocketModule->set_aborted(socket);
	return DROP;
}


/*!	Creates the connection for the ACK that answered a SYN cookie, as if the
	SYN-ACK had come from this endpoint in SYNCHRONIZE_RECEIVED, and lets the
	ACK complete it.
*/
int32
TCPEndpoint::_SpawnFromCookie(TCPEndpoint* parent, tcp_segment_header& segment,
	net_buffer* buffer, uint16 maxSegmentSize)
{
	MutexLocker locker(fLock);

	(*LocalAddress())->sa_len = 0;

	if (ProtocolSocket::Open() != B_OK)
		goto abort;

	socket->address.ss_len = 0;

	fState = SYNCHRONIZE_RECEIVED;
	T(Spawn(parent, this));

	fManager = parent->fManager;
	fPortOwner = parent->fPortOwner;

	if (fManager->BindChild(this, buffer->destination) != B_OK)
		goto abort;
	_InheritBufferSizes(parent);
	if (_PrepareSendPath(buffer->source) != B_OK)
		goto abort;

	fOptions = parent->fOptions;
	fUserTimeout = parent->fUserTimeout;
	fKeepAliveIdle = parent->fKeepAliveIdle;
	fKeepAliveInterval = parent->fKeepAliveInterval;
	fKeepAliveCount = parent->fKeepAliveCount;
	fAcceptSemaphore = parent->fAcceptSemaphore;

	{
		// the SYN we did not keep: no options but the MSS the cookie held
		tcp_segment_header synchronize(TCP_FLAG_SYNCHRONIZE);
		synchronize.sequence = segment.sequence - 1;
		synchronize.advertised_window = segment.advertised_window;
		synchronize.max_segment_size = maxSegmentSize;
		_PrepareReceivePath(synchronize);

		// our SYN-ACK went out with the cookie as its sequence number
		tcp_sequence initial = segment.acknowledge - 1;
		fInitialSendSequence = initial;
		fSendUnacknowledged = initial;
		fSendUrgentOffset = initial;
		fRecover = initial;
		_InitRecoveryMarks(initial);
		fSendNext = initial + 1;
		fSendMax = initial + 1;
		fSendQueue.SetInitialSequence(initial + 1);

		// what that SYN-ACK told the peer
		fLastAcknowledgeSent = fReceiveNext;
		fReceiveMaxAdvertised = fReceiveNext + 65535;
	}

	return _Receive(segment, buffer);

abort:
	fState = CLOSED;
	_CancelConnectionTimers();
	locker.Unlock();
	gSocketModule->set_aborted(socket);
	return DROP;
}


int32
TCPEndpoint::_ListenReceive(tcp_segment_header& segment, net_buffer* buffer)
{
	TRACE("ListenReceive()");

	// Essentially, we accept only TCP_FLAG_SYNCHRONIZE in this state,
	// but the error behaviour differs
	if (segment.flags & TCP_FLAG_RESET)
		return DROP;
	if (segment.flags & TCP_FLAG_ACKNOWLEDGE) {
		// the answer to a SYN cookie?
		uint16 segmentSize;
		if ((segment.flags & TCP_FLAG_SYNCHRONIZE) == 0
			&& check_syn_cookie(buffer->destination, buffer->source,
				segment.sequence - 1, segment.acknowledge - 1, &segmentSize)) {
			net_socket* newSocket;
			if (gSocketModule->spawn_completed_socket(socket, &newSocket)
					< B_OK) {
				NET_STAT_INC(gStackModule, tcp_connections_refused);
				return DROP;
			}
			NET_STAT_INC(gStackModule, tcp_syn_cookies_accepted);
			return ((TCPEndpoint*)newSocket->first_protocol)->_SpawnFromCookie(
				this, segment, buffer, segmentSize);
		}
		return DROP | RESET;
	}
	if ((segment.flags & TCP_FLAG_SYNCHRONIZE) == 0)
		return DROP;

	// TODO: drop broadcast/multicast

	if (!BufferQueue::CanAddConnection()) {
		// The peer tries again. The connections there are come first.
		NET_STAT_INC(gStackModule, tcp_connections_refused);
		return DROP;
	}

	// spawn new endpoint for accept()
	net_socket* newSocket;
	if (gSocketModule->spawn_pending_socket(socket, &newSocket) < B_OK) {
		// The queue is full, possibly of half-open connections a flood of
		// forged SYNs left behind: answer with a SYN cookie instead of
		// refusing, so that real clients still get through
		// (airos-works/haiku#129).
		T(Error(this, "spawning failed", __LINE__));
		uint16 segmentSize;
		uint32 cookie = make_syn_cookie(buffer->destination, buffer->source,
			segment.sequence, segment.max_segment_size, &segmentSize);
		uint16 ourSize = (uint16)min_c((uint32)segmentSize,
			(uint32)_MaxSegmentSize(buffer->source));
		if (fManager->ReplyWithSynCookie(segment, buffer, cookie, ourSize)
				!= B_OK)
			NET_STAT_INC(gStackModule, tcp_connections_refused);
		return DROP;
	}

	return ((TCPEndpoint *)newSocket->first_protocol)->_Spawn(this,
		segment, buffer);
}


int32
TCPEndpoint::_SynchronizeSentReceive(tcp_segment_header &segment,
	net_buffer *buffer)
{
	TRACE("_SynchronizeSentReceive()");

	if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) != 0
		&& (fInitialSendSequence >= segment.acknowledge
			|| fSendMax < segment.acknowledge)) {
		// RFC 9293 section 3.10.7.3: an unacceptable ACK is answered with
		// <SEQ=SEG.ACK><CTL=RST>, unless it is itself a RST, which is just
		// dropped. Either way the SYN is retransmitted: such a RST typically
		// comes from a peer's TIME_WAIT endpoint of an earlier connection.
		if ((segment.flags & TCP_FLAG_RESET) != 0)
			return DROP;

		// The peer still has a connection on these addresses and ports (we
		// restarted, or it missed our last segments), and our RST ends it
		// (RFC 9293 section 3.5.1): the next SYN is accepted, so do not wait
		// a second for it the first time.
		if (fRetransmitInitialCount == 0) {
			gStackModule->set_timer(&fRetransmitTimer,
				TCP_SYN_AFTER_RESET_TIMEOUT);
		}
		return DROP | RESET;
	}

	if ((segment.flags & TCP_FLAG_RESET) != 0) {
		// Only a reset that acknowledges our SYN is an answer to it (RFC 9293
		// section 3.10.7.3).
		if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) != 0)
			_HandleReset(ECONNREFUSED);
		return DROP;
	}

	if ((segment.flags & TCP_FLAG_SYNCHRONIZE) == 0)
		return DROP;

	// Only an actual acknowledgement may move fSendUnacknowledged: the
	// crossing SYN of a simultaneous open carries none, and its unused
	// acknowledgement field would corrupt our send state -- the
	// acceptable-ACK check in _Receive() that later completes the handshake
	// relies on it still sitting at the ISS.
	if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) != 0)
		fSendUnacknowledged = segment.acknowledge;
	fRetransmitStart = 0;
	_PrepareReceivePath(segment);

	if (segment.flags & TCP_FLAG_ACKNOWLEDGE) {
		// The SYN's round trip: a connection that only receives (a download
		// that sends no request) measures no other, and without one
		// _UpdateReceiveBuffer() never grows the receive window past the
		// socket's initial buffer size. A retransmitted SYN is only timed
		// through the timestamp it echoes (Karn).
		if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0
			&& segment.timestamp_reply != 0) {
			_UpdateRoundTripTime(tcp_diff_timestamp(
				segment.timestamp_reply - fTimestampOffset),
				1);
		} else if (fSendTime != 0 && fRetransmitInitialCount == 0)
			_UpdateRoundTripTime(tcp_diff_timestamp(fSendTime), 1);
		fSendTime = 0;

		// The SYN is acknowledged. _Acknowledged() below finds nothing new,
		// and so left its timer running: on a connection that was silent
		// for its first second it ran out, which counted as a loss, and
		// the connection began with a window of one segment and slow start
		// already over.
		gStackModule->cancel_timer(&fRetransmitTimer);
		T(TimerSet(this, "retransmit", -1));

		_MarkEstablished();
	} else {
		// simultaneous open
		fState = SYNCHRONIZE_RECEIVED;
		T(State(this));

		// The SYN-ACK we owe now gets its own retransmission budget and
		// schedule, as a passive child's does in _Spawn(): the SYN
		// retransmissions spent so far must not count against it.
		fRetransmitInitialCount = 0;
		fRetransmitTimeout = TCP_SYN_RETRANSMIT_TIMEOUT;
	}

	segment.flags &= ~TCP_FLAG_SYNCHRONIZE;
		// we handled this flag now, it must not be set for further processing

	return _Receive(segment, buffer) | IMMEDIATE_ACKNOWLEDGE;
}


/*!	Drops a segment that failed one of the checks of RFC 5961, answering it
	with an ACK at most every 100 ms. The limit is kept per connection: a
	limit shared by all connections lets an attacker count the challenge
	ACKs another connection triggered (CVE-2016-5696).
*/
int32
TCPEndpoint::_ChallengeAcknowledge()
{
	bigtime_t now = system_time();
	if (now - fLastChallengeAcknowledge < 100000)
		return DROP;

	fLastChallengeAcknowledge = now;
	NET_STAT_INC(gStackModule, tcp_challenge_acks);
	return DROP | IMMEDIATE_ACKNOWLEDGE;
}


int32
TCPEndpoint::_Receive(tcp_segment_header& segment, net_buffer* buffer)
{
	// PAWS processing takes precedence over regular TCP acceptability check
	if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0 && (segment.flags & TCP_FLAG_RESET) == 0) {
		if ((segment.options & TCP_HAS_TIMESTAMPS) == 0)
			return DROP;
		if ((int32)(fReceivedTimestamp - segment.timestamp_value) > 0
			&& (fReceivedTimestamp - segment.timestamp_value) <= INT32_MAX)
			return DROP | IMMEDIATE_ACKNOWLEDGE;
	}

	uint32 advertisedWindow = segment.AdvertisedWindow(fSendWindowShift);
	size_t segmentLength = buffer->size;

	// First, handle the most common case for uni-directional data transfer
	// (known as header prediction - the segment must not change the window,
	// and must be the expected sequence, and contain no control flags)

	if (fState == ESTABLISHED
		&& segment.AcknowledgeOnly()
		&& fReceiveNext == segment.sequence
		&& advertisedWindow > 0 && advertisedWindow == fSendWindow
		&& fSendNext == fSendMax
		&& fDuplicateAcknowledgeCount == 0
		&& (fFlags & FLAG_RECOVERY) == 0) {
		_UpdateTimestamps(segment, segmentLength);

		if (segmentLength == 0) {
			// this is a pure acknowledge segment - we're on the sending end
			if (fSendUnacknowledged < segment.acknowledge
				&& fSendMax >= segment.acknowledge) {
				if ((segment.options & TCP_HAS_SACK) != 0)
					_UpdateScoreboard(segment);
				_Acknowledged(segment);
				return DROP;
			}
		} else if (segment.acknowledge == fSendUnacknowledged
			&& fReceiveQueue.IsContiguous()
			&& fReceiveQueue.Free() >= segmentLength
			&& !fReceiveQueue.MemoryExceeded(true,
				socket->receive.low_water_mark)
			&& (fFlags & FLAG_NO_RECEIVE) == 0) {
			if (_AddData(segment, buffer))
				_NotifyReader();

			return KEEP | ((segment.flags & TCP_FLAG_PUSH) != 0
				? IMMEDIATE_ACKNOWLEDGE : ACKNOWLEDGE);
		}
	}

	// The fast path was not applicable, so we continue with the standard
	// processing of the incoming segment

	ASSERT(fState != SYNCHRONIZE_SENT && fState != LISTEN);

	// The window segments are accepted in: what was advertised (RCV.WND),
	// or what the queue has room for, if that is more; it does not shrink.
	// It was only updated below this check, and in-order data takes the
	// fast path above: it stayed at the 64 KB the socket started with
	// while the advertised window grew with the buffer. Everything more
	// than 64 KB past a lost segment was dropped unreported, and the
	// sender repaired it one segment per round trip, for minutes.
	if (fReceiveNext < fReceiveMaxAdvertised) {
		fReceiveWindow = max_c(fReceiveWindow,
			(fReceiveMaxAdvertised - fReceiveNext).Number());
	}
	fReceiveWindow = max_c(fReceiveQueue.Free(), fReceiveWindow);

	if (fState != CLOSED && fState != TIME_WAIT) {
		// Check sequence number
		if (!segment_in_sequence(segment, segmentLength, fReceiveNext,
				fReceiveWindow)) {
			TRACE("  Receive(): segment out of window, next: %" B_PRIu32
				" wnd: %" B_PRIu32, fReceiveNext.Number(), fReceiveWindow);
			if (segmentLength > 0 && (segment.flags & TCP_FLAG_RESET) == 0
				&& fState >= ESTABLISHED
				&& tcp_sequence(segment.sequence + segmentLength)
					<= fReceiveNext) {
				// data we have already: the ACK tells the sender with a
				// D-SACK (RFC 2883), so that it can undo the window
				// reduction of a spurious retransmission (RFC 3708)
				fDuplicateSackLeft = segment.sequence;
				fDuplicateSackRight = segment.sequence + segmentLength;
			} else if (segmentLength > 0)
				NET_STAT_INC(gStackModule, tcp_out_of_window_drops);
			if ((segment.flags & TCP_FLAG_RESET) != 0) {
				// TODO: this doesn't look right - review!
				return DROP;
			}

			const uint8 handshake = TCP_FLAG_SYNCHRONIZE | TCP_FLAG_ACKNOWLEDGE;
			if (fState == SYNCHRONIZE_RECEIVED
				&& (segment.flags & handshake) == handshake
				&& segment.sequence == fInitialReceiveSequence
				&& fSendUnacknowledged < segment.acknowledge
				&& fSendMax >= segment.acknowledge) {
				// The segment itself is unacceptable, but the acknowledgement
				// it carries completes our handshake, so process that before
				// discarding (RFC 9293 section 3.10.7.4 would discard it
				// unseen). This is what lets a simultaneous open converge:
				// the peer's SYN-ACK repeats a SYN we have already counted,
				// so it sits at RCV.NXT - 1 and never becomes acceptable --
				// without this, the only ACK ever offered to us is thrown
				// away here and both ends keep answering each other's
				// SYN-ACKs with SYN-ACKs. The acknowledgement that goes out
				// below is then sent from ESTABLISHED, and is the plain ACK
				// the out-of-window segment must be answered with anyway.
				// Only the peer's retransmitted SYN-ACK qualifies (SYN set,
				// sequence == IRS): a blind out-of-window segment must not
				// be able to establish with the ACK value alone.
				_MarkEstablished();
				_Acknowledged(segment);
			}

			return DROP | IMMEDIATE_ACKNOWLEDGE;
		}
	}

	if ((segment.flags & TCP_FLAG_RESET) != 0) {
		// Is this a valid reset?
		// We generally ignore resets in time wait state (see RFC 1337).
		// RFC 5961 section 3: only a reset at exactly the next expected
		// sequence number resets the connection; any other one in the window
		// gets a challenge ACK, which a peer that really lost the connection
		// answers with a reset at the right number. A blind attacker would
		// otherwise only have to hit the window (airos-works/haiku#127).
		if (fState == TIME_WAIT)
			return DROP;

		if (segment.sequence != fReceiveNext) {
			if (fLastAcknowledgeSent <= segment.sequence
				&& tcp_sequence(segment.sequence) < (fLastAcknowledgeSent
					+ fReceiveWindow)) {
				return _ChallengeAcknowledge();
			}
			return DROP;
		}

		{
			status_t error;
			if (fState == SYNCHRONIZE_RECEIVED)
				error = ECONNREFUSED;
			else if (fState == CLOSING || fState == WAIT_FOR_FINISH_ACKNOWLEDGE)
				error = ENOTCONN;
			else
				error = ECONNRESET;

			_HandleReset(error);
		}

		return DROP;
	}

	if (fState == FINISH_ACKNOWLEDGED && (fFlags & FLAG_CLOSED) != 0
		&& segment.AcknowledgeOnly()
		&& (fReceiveMaxAdvertised - fReceiveNext).Number() == 0
		&& segmentLength == 0
		&& segment.acknowledge == fSendUnacknowledged) {
		// reset the connection - received another ack packet
		// while finish acknowledged and zero receive window
		// Only if the socket was closed, and nobody will ever make room: after
		// a shutdown(SHUT_WR), the program still reads what is in the queue.
		return DROP | RESET;
	}

	if ((segment.flags & TCP_FLAG_SYNCHRONIZE) != 0
		&& fState != SYNCHRONIZE_RECEIVED && fState != CLOSED) {
		// RFC 5961 section 4: a SYN on a synchronized connection no longer
		// resets it; it gets a challenge ACK instead, and a peer that really
		// restarted answers that with a reset (airos-works/haiku#127)
		return _ChallengeAcknowledge();
	}

	if ((segment.flags & TCP_FLAG_SYNCHRONIZE) != 0
		|| (fState == SYNCHRONIZE_RECEIVED
			&& (fInitialReceiveSequence > segment.sequence
				|| ((segment.flags & TCP_FLAG_ACKNOWLEDGE) != 0
					&& (fSendUnacknowledged > segment.acknowledge
						|| fSendMax < segment.acknowledge))))) {
		// reset the connection - either the initial SYN was faulty, or we
		// received a SYN within the data stream
		return DROP | RESET;
	}

	// A segment without ACK is dropped in a synchronized state (RFC 9293
	// section 3.10.7.4), and one that acknowledges data we never sent, or
	// data older than the largest window the peer ever offered (RFC 5961
	// section 5), gets a challenge ACK: neither may deliver data or move
	// the send window (airos-works/haiku#127).
	if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) == 0)
		return DROP;
	if (fState != SYNCHRONIZE_RECEIVED
		&& (fSendMax < segment.acknowledge
			|| segment.acknowledge < fSendUnacknowledged - fSendMaxWindow)) {
		return _ChallengeAcknowledge();
	}

	// trim buffer to be within the receive window
	int32 drop = (int32)(fReceiveNext - segment.sequence).Number();
	if (drop > 0) {
		if ((uint32)drop > buffer->size
			|| ((uint32)drop == buffer->size
				&& (segment.flags & TCP_FLAG_FINISH) == 0)) {
			// don't accidently remove a FIN we shouldn't remove
			segment.flags &= ~TCP_FLAG_FINISH;
			drop = buffer->size;
		}

		// remove duplicate data at the start
		TRACE("* remove %" B_PRId32 " bytes from the start", drop);
		gBufferModule->remove_header(buffer, drop);
		segment.sequence += drop;
	}

	int32 action = KEEP;

	// Immediately acknowledge out-of-order segments, as well as any
	// in-order segments following out-of-order segments, to trigger
	// fast-retransmit and fast-recovery at the sender.
	if (drop != 0 || (drop == 0 && !fReceiveQueue.IsContiguous()))
		action |= IMMEDIATE_ACKNOWLEDGE;

	drop = (int32)(segment.sequence + buffer->size
		- (fReceiveNext + fReceiveWindow)).Number();
	if (drop > 0) {
		// remove data exceeding our window
		if ((uint32)drop >= buffer->size) {
			// if we can accept data, or the segment is not what we'd expect,
			// drop the segment (an immediate acknowledge is always triggered)
			if (fReceiveWindow != 0 || segment.sequence != fReceiveNext) {
				NET_STAT_INC(gStackModule, tcp_out_of_window_drops);
				return DROP | IMMEDIATE_ACKNOWLEDGE;
			}

			action |= IMMEDIATE_ACKNOWLEDGE;
		}

		if ((segment.flags & TCP_FLAG_FINISH) != 0) {
			// we need to remove the finish, too, as part of the data
			drop--;
		}

		segment.flags &= ~(TCP_FLAG_FINISH | TCP_FLAG_PUSH);
		TRACE("* remove %" B_PRId32 " bytes from the end", drop);
		gBufferModule->remove_trailer(buffer, drop);
	}

#ifdef TRACE_TCP
	if (advertisedWindow > fSendWindow) {
		TRACE("  Receive(): Window update %" B_PRIu32 " -> %" B_PRIu32,
			fSendWindow, advertisedWindow);
	}
#endif

	// the window before this segment: a segment that changes it is a window
	// update, not a duplicate ACK (it was compared with itself before)
	const uint32 previousSendWindow = fSendWindow;
	if (advertisedWindow > 0)
		fPersistShift = 0;

	if (fSendWindow < fSendMaxSegmentSize
			&& (advertisedWindow >= fSendMaxSegmentSize
				|| advertisedWindow > (TCP_DEFAULT_MAX_SEGMENT_SIZE * 3))) {
		// Our current send window is less than a segment wide, and the new one
		// is larger, so trigger a send in case there's anything to be sent.
		action |= SEND_QUEUED;

		if (fSendWindow == 0 && fSendUnacknowledged < fSendMax
			&& !gStackModule->is_timer_active(&fRetransmitTimer)) {
			// What was sent before the window closed was dropped, and
			// nothing but the persist timer has been running since.
			fSendNext = fSendUnacknowledged;
			fDuplicateAcknowledgeCount = 0;
		}
	}

	fSendWindow = advertisedWindow;
	if (advertisedWindow > fSendMaxWindow)
		fSendMaxWindow = advertisedWindow;

	// Then look at the acknowledgement for any updates

	if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) != 0) {
		// process acknowledged data
		if (fState == SYNCHRONIZE_RECEIVED)
			_MarkEstablished();

		if (fSendMax < segment.acknowledge)
			return DROP | IMMEDIATE_ACKNOWLEDGE;

		// With SACK, an ACK that reports new data is a duplicate ACK even when
		// the window changed (RFC 6675 2). Linux receivers shrink the window
		// they advertise as their out-of-order queue fills, so the hundreds
		// of ACKs after a burst loss all counted as window updates: no fast
		// retransmit, a retransmit timeout instead, in half of the uploads
		// to a server 24 ms away (#113).
		bool reported = false;
		if ((segment.options & TCP_HAS_SACK) != 0) {
			_CheckDuplicateSack(segment);
			reported = _UpdateScoreboard(segment);
		}

		if (segment.acknowledge == fSendUnacknowledged) {
			// (With a closed window, this answers a probe, or data that had
			// no room any more.)
			if (buffer->size == 0
				&& ((advertisedWindow == previousSendWindow
						&& advertisedWindow > 0) || reported)
				&& (segment.flags & TCP_FLAG_FINISH) == 0 && fSendUnacknowledged != fSendMax) {
				TRACE("Receive(): duplicate ack!");
				_DuplicateAcknowledge(segment);
			}
		} else if (segment.acknowledge < fSendUnacknowledged) {
			return DROP;
		} else {
			// this segment acknowledges in flight data; _Acknowledged()
			// ends fast recovery when it should

			if (fSendMax == segment.acknowledge)
				TRACE("Receive(): all inflight data ack'd!");

			if (segment.acknowledge > fSendQueue.LastSequence()
					&& fState > ESTABLISHED) {
				TRACE("Receive(): FIN has been acknowledged!");

				switch (fState) {
					case FINISH_SENT:
						fState = FINISH_ACKNOWLEDGED;
						T(State(this));
						break;
					case CLOSING:
						fState = TIME_WAIT;
						T(State(this));
						_EnterTimeWait();
						return DROP;
					case WAIT_FOR_FINISH_ACKNOWLEDGE:
						_Close();
						break;

					default:
						break;
				}
			}

			if (fState != CLOSED) {
				tcp_sequence last = fLastAcknowledgeSent;
				_Acknowledged(segment);
				// we just sent an acknowledge, remove from action
				if (last < fLastAcknowledgeSent)
					action &= ~IMMEDIATE_ACKNOWLEDGE;
			}
		}
	}

	if (segment.flags & TCP_FLAG_URGENT) {
		if (fState == ESTABLISHED || fState == FINISH_SENT
			|| fState == FINISH_ACKNOWLEDGED) {
			// TODO: Handle urgent data:
			//  - RCV.UP <- max(RCV.UP, SEG.UP)
			//  - signal the user that urgent data is available (SIGURG)
		}
	}

	bool notify = false;

	// The buffer may be freed if its data is added to the queue, so cache
	// the size as we still need it later.
	const uint32 bufferSize = buffer->size;

	// The window counts the data, but the buffers of small segments take many
	// times that (airos-works/haiku#129). A dropped segment is sent again by
	// the peer, once the gap closes or the application reads.
	const bool inSequence = segment.sequence <= fReceiveNext;
	// (What nobody will read isn't queued, but still acknowledged below.)
	const bool memoryExceeded = bufferSize > 0 && _ShouldReceive()
		&& fReceiveQueue.MemoryExceeded(inSequence,
			socket->receive.low_water_mark);

	if ((bufferSize > 0 || (segment.flags & TCP_FLAG_FINISH) != 0)
		&& _ShouldReceive() && !memoryExceeded)
		notify = _AddData(segment, buffer);
	else if (memoryExceeded) {
		if (inSequence) {
			NET_STAT_INC(gStackModule, tcp_out_of_window_drops);
			// Take back the window: the peer then waits for the update that
			// is sent once the application has read something, instead of
			// trying again after longer and longer timeouts.
			fReceiveMaxAdvertised = fReceiveNext;
		} else
			NET_STAT_INC(gStackModule, tcp_out_of_order_drops);
		action = (action & ~KEEP) | DROP | IMMEDIATE_ACKNOWLEDGE;
		segment.flags &= ~TCP_FLAG_FINISH;
	} else {
		if ((fFlags & FLAG_NO_RECEIVE) != 0)
			fReceiveNext += buffer->size;

		action = (action & ~KEEP) | DROP;
	}

	if ((segment.flags & TCP_FLAG_FINISH) != 0) {
		segmentLength++;
		if (fState != CLOSED && fState != LISTEN && fState != SYNCHRONIZE_SENT) {
			TRACE("Receive(): peer is finishing connection!");
			fReceiveNext++;
			notify = true;

			// FIN implies PUSH
			fReceiveQueue.SetPushPointer();

			// we'll reply immediately to the FIN if we are not
			// transitioning to TIME WAIT so we immediatly ACK it.
			action |= IMMEDIATE_ACKNOWLEDGE;

			// other side is closing connection; change states
			switch (fState) {
				case ESTABLISHED:
				case SYNCHRONIZE_RECEIVED:
					fState = FINISH_RECEIVED;
					T(State(this));
					break;
				case FINISH_SENT:
					// simultaneous close
					fState = CLOSING;
					T(State(this));
					break;
				case FINISH_ACKNOWLEDGED:
					fState = TIME_WAIT;
					T(State(this));
					_EnterTimeWait();
					break;
				case TIME_WAIT:
					_UpdateTimeWait();
					break;

				default:
					break;
			}
		}
	}

	if (notify)
		_NotifyReader();

	if (bufferSize > 0 || (segment.flags & TCP_FLAG_SYNCHRONIZE) != 0)
		action |= ACKNOWLEDGE;

	_UpdateTimestamps(segment, segmentLength);

	TRACE("Receive() Action 0x%" B_PRIx32, action);

	return action;
}


int32
TCPEndpoint::SegmentReceived(tcp_segment_header& segment, net_buffer* buffer)
{
	MutexLocker locker(fLock);

	TRACE("SegmentReceived(): buffer %p (%" B_PRIu32 " bytes) address %s "
		"to %s flags %#" B_PRIx8 ", seq %" B_PRIu32 ", ack %" B_PRIu32
		", wnd %" B_PRIu32, buffer, buffer->size, PrintAddress(buffer->source),
		PrintAddress(buffer->destination), segment.flags, segment.sequence,
		segment.acknowledge,
		(uint32)segment.advertised_window << fSendWindowShift);
	T(Receive(this, segment,
		(uint32)segment.advertised_window << fSendWindowShift, buffer));
	int32 segmentAction = DROP;

	// the peer is still there (keepalive)
	fLastReceiveTime = system_time();
	fKeepAliveProbes = 0;

	switch (fState) {
		case LISTEN:
			segmentAction = _ListenReceive(segment, buffer);
			break;

		case SYNCHRONIZE_SENT:
			segmentAction = _SynchronizeSentReceive(segment, buffer);
			break;

		case SYNCHRONIZE_RECEIVED:
		case ESTABLISHED:
		case FINISH_RECEIVED:
		case WAIT_FOR_FINISH_ACKNOWLEDGE:
		case FINISH_SENT:
		case FINISH_ACKNOWLEDGED:
		case CLOSING:
		case TIME_WAIT:
		case CLOSED:
			segmentAction = _Receive(segment, buffer);
			break;
	}

	// process acknowledge action as asked for by the *Receive() method
	if (segmentAction & IMMEDIATE_ACKNOWLEDGE)
		_SendAcknowledge(true);
	else if (segmentAction & ACKNOWLEDGE)
		DelayedAcknowledge();

	if (segmentAction & SEND_QUEUED)
		_SendQueued();

	// handle RESET action separately to use actual connection
	// to generate the segment information; not in SYNCHRONIZE_SENT, where only
	// SEG.ACK makes the reset acceptable to the peer (the caller sends that
	// one), and where the connection goes on
	if ((segmentAction & RESET) != 0 && fState != SYNCHRONIZE_SENT
		&& _SendReset(true) == B_OK) {
		fState = CLOSED;
		segmentAction &= ~RESET;
	}

	if ((fFlags & (FLAG_CLOSED | FLAG_DELETE_ON_CLOSE))
			== (FLAG_CLOSED | FLAG_DELETE_ON_CLOSE)) {
		// release the reference Free() acquired, but only once: more segments
		// can arrive before the endpoint is gone
		fFlags &= ~FLAG_CLOSED;

		locker.Unlock();
		if (gSocketModule->release_socket(socket))
			segmentAction |= DELETED_ENDPOINT;
	}

	return segmentAction;
}


status_t
TCPEndpoint::ErrorReceived(net_error error, net_error_data* errorData,
	net_buffer* data)
{
	MutexLocker locker(fLock);

	if (error == B_NET_ERROR_MESSAGE_SIZE && errorData != NULL) {
		// RFC 5927 section 4.1: act only on an error that quotes a sequence
		// number we have sent and that is not acknowledged yet; anybody who
		// knows the addresses and ports could forge one otherwise
		// (airos-works/haiku#127)
		tcp_header quoted;
		if (gBufferModule->read(data, 0, &quoted, 8) != B_OK
			|| tcp_sequence(quoted.Sequence()) < fSendUnacknowledged
			|| tcp_sequence(quoted.Sequence()) >= fSendMax) {
			gBufferModule->free(data);
			return B_OK;
		}

		// errorData->mtu is the room left after the IP header; the floor
		// keeps a forged error from shrinking segments to nothing
		uint32 newMaxSegmentSize = errorData->mtu > sizeof(tcp_header)
			? errorData->mtu - sizeof(tcp_header) : 0;
		newMaxSegmentSize = max_c(newMaxSegmentSize, kMinimumSendSegmentSize);
		if (fSendMaxSegmentSize > newMaxSegmentSize) {
			fSendMaxSegmentSize = newMaxSegmentSize;
			gStackModule->set_timer(&fRetransmitTimer, 0);
		}
		gBufferModule->free(data);
		return B_OK;
	}

	return B_ERROR;
}


//	#pragma mark - send


tcp_segment_header
TCPEndpoint::_PrepareSendSegment()
{
	// we don't set FLAG_FINISH here, instead we do it
	// conditionally below depending if we are sending
	// the last bytes of the send queue.

	uint8 flags = 0;
	switch (fState) {
		case CLOSED:
			flags = TCP_FLAG_RESET | TCP_FLAG_ACKNOWLEDGE;
			break;

		case SYNCHRONIZE_SENT:
			flags = TCP_FLAG_SYNCHRONIZE;
			break;

		case SYNCHRONIZE_RECEIVED:
			flags = TCP_FLAG_SYNCHRONIZE | TCP_FLAG_ACKNOWLEDGE;
			break;

		case ESTABLISHED:
		case FINISH_RECEIVED:
		case FINISH_ACKNOWLEDGED:
		case TIME_WAIT:
		case WAIT_FOR_FINISH_ACKNOWLEDGE:
		case FINISH_SENT:
		case CLOSING:
			flags = TCP_FLAG_ACKNOWLEDGE;

		default:
			break;
	}

	tcp_segment_header segment(flags);

	if ((fOptions & TCP_NOOPT) == 0) {
		if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0) {
			segment.options |= TCP_HAS_TIMESTAMPS;
			segment.timestamp_reply = fReceivedTimestamp;

			// The clocks of the CPUs can differ, by a millisecond and more in
			// a virtual machine. The timestamps of a connection must not go
			// back when it is served by another CPU: the peer drops such a
			// segment as an old duplicate (RFC 7323, 5.3).
			uint32 now = tcp_now();
			if (fLastTimestamp - now < 1000)
				now = fLastTimestamp;
			fLastTimestamp = now;
			segment.timestamp_value = now + fTimestampOffset;
		}

		if ((segment.flags & TCP_FLAG_SYNCHRONIZE) != 0
				&& fSendNext == fInitialSendSequence) {
			// add connection establishment options
			segment.max_segment_size = fReceiveMaxSegmentSize;
			if (fFlags & FLAG_OPTION_WINDOW_SCALE) {
				segment.options |= TCP_HAS_WINDOW_SCALE;
				segment.window_shift = fReceiveWindowShift;
			}
			if ((fFlags & FLAG_OPTION_SACK_PERMITTED) != 0)
				segment.options |= TCP_SACK_PERMITTED;
		}

		const bool duplicate = fDuplicateSackLeft < fDuplicateSackRight
			&& (fFlags & FLAG_OPTION_SACK_PERMITTED) != 0;
		if ((!fReceiveQueue.IsContiguous() || duplicate)
				&& (fFlags & FLAG_OPTION_SACK_PERMITTED) != 0) {
			segment.options |= TCP_HAS_SACK;
			int maxSackCount = MAX_SACK_BLKS
				- (((fFlags & FLAG_OPTION_TIMESTAMP) != 0) ? 1 : 0);
			memset(segment.sacks, 0, sizeof(segment.sacks));
			int first = 0;
			if (duplicate) {
				// the D-SACK goes first (RFC 2883 4)
				segment.sacks[0].left_edge = htonl(fDuplicateSackLeft.Number());
				segment.sacks[0].right_edge
					= htonl(fDuplicateSackRight.Number());
				first = 1;
			}
			segment.sackCount = first;
			if (!fReceiveQueue.IsContiguous()) {
				segment.sackCount += fReceiveQueue.PopulateSackInfo(
					fReceiveNext, maxSackCount - first, segment.sacks + first);
			}
		}
		fDuplicateSackLeft = fDuplicateSackRight;
	}

	size_t availableBytes = _ReceiveQueueFree();
	if (fReceiveNext < fReceiveMaxAdvertised) {
		const size_t offered = (fReceiveMaxAdvertised - fReceiveNext).Number();
		if (!fReceiveQueue.IsContiguous()) {
			// window size must remain same for duplicate acknowledgements
			availableBytes = offered;
		} else {
			// when memory is tight, don't take back what the peer was offered
			availableBytes = max_c(availableBytes,
				min_c(fReceiveQueue.Free(), offered));
		}
	}
	segment.SetAdvertisedWindow(availableBytes, fReceiveWindowShift);

	segment.acknowledge = fReceiveNext.Number();

	// Process urgent data
	if (fSendUrgentOffset > fSendNext) {
		segment.flags |= TCP_FLAG_URGENT;
		segment.urgent_offset = (fSendUrgentOffset - fSendNext).Number();
	} else {
		fSendUrgentOffset = fSendUnacknowledged.Number();
			// Keep urgent offset updated, so that it doesn't reach into our
			// send window on overlap
		segment.urgent_offset = 0;
	}

	return segment;
}


status_t
TCPEndpoint::_PrepareAndSend(tcp_segment_header& segment, net_buffer* buffer,
	bool isRetransmit)
{
	LocalAddress().CopyTo(buffer->source);
	PeerAddress().CopyTo(buffer->destination);

	if (isRetransmit && fUndoRetransmits >= 0 && buffer->size > 0)
		fUndoRetransmits++;

	uint32 size = buffer->size, segmentLength = size;
	segment.sequence = fSendNext.Number();

	TRACE("_PrepareAndSend(): buffer %p (%" B_PRIu32 " bytes) address %s to "
		"%s flags %#" B_PRIx8 ", seq %" B_PRIu32 ", ack %" B_PRIu32
		", rwnd %" B_PRIu16 ", cwnd %" B_PRIu32 ", ssthresh %" B_PRIu32
		", len %" B_PRIu32 ", first %" B_PRIu32 ", last %" B_PRIu32,
		buffer, buffer->size, PrintAddress(buffer->source),
		PrintAddress(buffer->destination), segment.flags, segment.sequence,
		segment.acknowledge, segment.advertised_window,
		fCongestionWindow, fSlowStartThreshold, segmentLength,
		fSendQueue.FirstSequence().Number(),
		fSendQueue.LastSequence().Number());
	T(Send(this, segment, buffer, fSendQueue.FirstSequence(),
		fSendQueue.LastSequence()));

	PROBE(buffer, sendWindow);

	// Leave the checksum to a device that can compute it. A segment to this
	// machine does not leave its memory, and nobody looks at the checksum.
	net_device* device = _SendDevice();
	if (fRoute != NULL && (fRoute->flags & RTF_LOCAL) != 0) {
		buffer->buffer_flags |= NET_BUFFER_L4_CHECKSUM_OFFLOAD;
	} else if (device != NULL
		&& (device->offload & NET_DEVICE_OFFLOAD_TX_CHECKSUM_IPV4) != 0
		&& Domain()->family == AF_INET) {
		buffer->buffer_flags |= NET_BUFFER_L4_CHECKSUM_OFFLOAD;
	}

	if (device != NULL && size > 0
		&& (device->offload & NET_DEVICE_COUNTS_SENT) != 0) {
		// see _DeviceAllows()
		if (fSendAccount == NULL)
			fSendAccount = gBufferModule->create_send_account();
		if (fSendAccount != NULL)
			gBufferModule->charge_send_account(fSendAccount, buffer);
	}

	status_t status = add_tcp_header(AddressModule(), segment, buffer);
	if (status != B_OK) {
		gBufferModule->free(buffer);
		return status;
	}

	if (segment.flags & TCP_FLAG_SYNCHRONIZE) {
		segment.options &= ~TCP_HAS_WINDOW_SCALE;
		segment.max_segment_size = 0;
		size++;
	}

	if (segment.flags & TCP_FLAG_FINISH)
		size++;

	status = next->module->send_routed_data(next, fRoute, buffer);
	if (status == B_OK) {
		NET_STAT_INC(gStackModule, tcp_sent);
		if (isRetransmit) {
			NET_STAT_INC(gStackModule, tcp_retransmitted);
			fTotalRetransmits++;
		}
	}
	if (status < B_OK) {
		gBufferModule->free(buffer);
		return status;
	}

	fSendNext += size;
	if (fSendMax < fSendNext) {
		fSendMax = fSendNext;
		if (fNotSentLowWaterMark != 0 && is_writable(fState)) {
			// sending, too, can make the socket writable then
			_NotifyWriter();
		}
	}

	fReceiveMaxAdvertised = fReceiveNext + segment.AdvertisedWindow(fReceiveWindowShift);

	if (segmentLength != 0 && fState == ESTABLISHED)
		--fSendMaxSegments;
	if (segmentLength != 0 && !isRetransmit
		&& segmentLength + tcp_options_length(segment) < fSendMaxSegmentSize) {
		if (fSmallSegments++ == 0)
			fFirstSmallSegment = fSendMax;
	}

	if (fSendTime == 0 && !isRetransmit
			&& (segmentLength != 0 || (segment.flags & TCP_FLAG_SYNCHRONIZE) != 0)) {
		fSendTime = tcp_now();
		fRoundTripStartSequence = segment.sequence;
	}

	if (segment.flags & TCP_FLAG_ACKNOWLEDGE) {
		fLastAcknowledgeSent = segment.acknowledge;
		gStackModule->cancel_timer(&fDelayedAcknowledgeTimer);
	}

	return B_OK;
}


inline bool
TCPEndpoint::_ShouldSendSegment(tcp_segment_header& segment, uint32 length,
	uint32 segmentMaxSize, uint32 flightSize)
{
	if (fState == ESTABLISHED && fSendMaxSegments == 0)
		return false;

	if (length > 0) {
		// Avoid the silly window syndrome - we only send a segment in case:
		// - we have a full segment to send, or
		// - we're at the end of our buffer queue, unless the application has
		//   told us that more is to come (TCP_NOPUSH), or many small ones are
		//   on their way already (the next acknowledgement sends the rest), or
		// - the buffer is at least larger than half of the maximum send window,
		//   or
		// - we're retransmitting data
		if (length >= segmentMaxSize
				// more than one segment: for a device that segments TCP
			|| ((fOptions & TCP_NOPUSH) == 0
				&& fSmallSegments < max_c(kMaxSmallSegments,
					fCongestionWindow / fSendMaxSegmentSize)
				&& tcp_sequence(fSendNext + length)
					== fSendQueue.LastSequence())
			|| (fSendMaxWindow > 0 && length >= fSendMaxWindow / 2))
			return true;
	}

	// check if we need to send a window update to the peer
	if (segment.advertised_window > 0) {
		// correct the window to take into account what already has been advertised
		uint32 window = segment.AdvertisedWindow(fReceiveWindowShift)
			- (fReceiveMaxAdvertised - fReceiveNext).Number();
		if (fReceiveNext == (fReceiveMaxAdvertised + 1))
			window = 0;

		// if the window opened by at least the maximum segment size, or half
		// the maximum buffer size, we send a window update (RFC 1122,
		// 4.2.3.3: min(RCV.BUFF/2, Eff.snd.MSS)); the buffer can be smaller
		// than a segment when memory is tight
		const size_t size = min_c((size_t)socket->receive.buffer_size,
			fReceiveQueue.CurrentSize(socket->receive.low_water_mark));
		if (window >= fReceiveMaxSegmentSize || window >= (size >> 1))
			return true;
	}

	if ((segment.flags & (TCP_FLAG_SYNCHRONIZE | TCP_FLAG_FINISH
			| TCP_FLAG_RESET)) != 0)
		return true;

	// We do have urgent data pending
	if (fSendUrgentOffset > fSendNext)
		return true;

	// there is no reason to send a segment just now
	return false;
}


status_t
TCPEndpoint::_SendAcknowledge(bool force)
{
	if (fRoute == NULL || fState == LISTEN)
		return B_ERROR;

	if (fState == SYNCHRONIZE_RECEIVED && fSendNext != fInitialSendSequence) {
		// Once our SYN has consumed the ISS, answer anything this state would
		// acknowledge with a (re)transmission of the SYN-ACK at the ISS. For
		// a passive child that is every SYN-ACK after the first one _Spawn()
		// sends; in a simultaneous open our SYN already went out from
		// SYNCHRONIZE_SENT, so the first SYN-ACK comes through here too. The
		// plain acknowledgement RFC 9293 section 3.10.7.4 prescribes for an
		// unacceptable segment -- <SEQ=SND.NXT><ACK=RCV.NXT> -- is useless to
		// a peer still in SYN-SENT, which drops any segment carrying neither
		// SYN nor RST (section 3.10.7.3), so the strict exchange livelocks
		// until the peer gives up; Linux (tcp_check_req()) and FreeBSD
		// (syncache_respond()) retransmit the SYN-ACK for the same reason.
		// Sending a fresh segment from here would also be actively wrong:
		// _PrepareAndSend() stamps it with fSendNext -- ISS + 1 by now, which
		// the peer takes for our initial sequence number, putting it one byte
		// ahead of our stream -- and _PrepareSendSegment() only adds the MSS,
		// window-scale and SACK-permitted options at the initial send
		// sequence, so the reply silently withdraws what the handshake had
		// already negotiated. This catches every path that acknowledges in
		// this state: the peer's retransmitted SYN (out of window by
		// construction, a zero-length segment at RCV.NXT - 1), the other
		// out-of-window arms, the PAWS reject, and the delayed acknowledge
		// timer.
		if (fRetransmitInitialCount >= TCP_MAX_SYN_ACKNOWLEDGE_RETRANSMITS) {
			// Out of budget: stop answering, and in particular stop pushing
			// the retransmit timer back, so that the already-armed timer can
			// fire and take the give-up arm in _Retransmit(). Answering here
			// regardless would let a peer that keeps provoking us at sub-RTO
			// intervals hold the half-open connection -- and its slot in the
			// listener's backlog -- open indefinitely.
			return B_OK;
		}

		status_t status = _RetransmitSynchronizeAcknowledge();
		if (status == B_OK) {
			// Push the retransmit timer back and charge the attempt to the
			// same budget the timer uses: the timer measures silence since
			// our last send, and this was a send. Without the push-back it
			// fires an instant later and puts a second identical copy on the
			// wire. In a simultaneous open this also charges the first
			// SYN-ACK, which leaves that end one retransmission fewer.
			fRetransmitInitialCount++;
			gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
			T(TimerSet(this, "retransmit", fRetransmitTimeout));
		}
		return status;
	}

	tcp_segment_header segment = _PrepareSendSegment();

	// Is there actually anything to do?
	if (!force && fState == ESTABLISHED
			&& fLastAcknowledgeSent == fReceiveNext
			&& fReceiveQueue.IsContiguous()
			&& !_ShouldSendSegment(segment, 0, 0, 0))
		return B_OK;

	net_buffer* buffer = gBufferModule->create(256);
	if (buffer == NULL)
		return B_NO_MEMORY;

	return _PrepareAndSend(segment, buffer, false);
}


/*!	Sends a RST with segment information related to the connection. */
status_t
TCPEndpoint::_SendReset(bool force)
{
	if (fRoute == NULL || fState == LISTEN)
		return B_ERROR;

	tcp_segment_header segment = _PrepareSendSegment();

	// Is there actually anything to do?
	if (!force && (fState != FINISH_ACKNOWLEDGED || (fFlags & FLAG_CLOSED) == 0))
		return B_OK;

	segment.flags |= TCP_FLAG_RESET;

	net_buffer* buffer = gBufferModule->create(256);
	if (buffer == NULL)
		return B_NO_MEMORY;

	return _PrepareAndSend(segment, buffer, false);
}


/*!	Retransmits the SYN-ACK of a connection still in SYNCHRONIZE_RECEIVED.

	Both the sequence number and the handshake options follow from fSendNext:
	_PrepareAndSend() stamps it as the segment's sequence, and
	_PrepareSendSegment() adds the MSS, SACK-permitted and window-scale options
	only when it sits at the initial send sequence. So rewinding it to the ISS
	is what makes this a retransmission of the original segment rather than a
	new one, and _PrepareAndSend() counts the SYN's sequence number forward
	again, leaving fSendNext at ISS + 1. (From _Retransmit() fSendNext was
	already rewound to SND.UNA, the ISS, before this is called.)

	_SendQueued() cannot do this: it refuses any state below ESTABLISHED, and
	with an empty send queue it would find nothing to send anyway.
*/
status_t
TCPEndpoint::_RetransmitSynchronizeAcknowledge()
{
	if (fRoute == NULL)
		return B_ERROR;

	ASSERT(fState == SYNCHRONIZE_RECEIVED);

	const tcp_sequence sendNext = fSendNext;
	fSendNext = fInitialSendSequence;
	tcp_segment_header segment = _PrepareSendSegment();

	net_buffer* buffer = gBufferModule->create(256);
	if (buffer == NULL) {
		fSendNext = sendNext;
		return B_NO_MEMORY;
	}

	// isRetransmit: this segment must not be timed. An acknowledgement of it
	// may have been provoked by the SYN-ACK that was already sent, which would
	// report a round trip shorter than the path has.
	status_t status = _PrepareAndSend(segment, buffer, true);
	if (status != B_OK) {
		// _PrepareAndSend() advances fSendNext only once the segment is away,
		// so on failure the rewind above is still in place. Put it back rather
		// than leaving the endpoint ready to reuse a consumed sequence number.
		fSendNext = sendNext;
	} else {
		// Karn's rule (RFC 6298 section 3): the acknowledgement that finally
		// arrives may answer either transmission, so the round trip must not
		// be sampled from the original send time either.
		fSendTime = 0;
	}

	return status;
}


/*!	Sends one or more TCP segments with the data waiting in the queue. */
status_t
TCPEndpoint::_SendQueued(bool force)
{
	if (fRoute == NULL || fState < ESTABLISHED)
		return B_ERROR;

	tcp_segment_header segment = _PrepareSendSegment();

	uint32 sendWindow = fSendWindow;
	if (fCongestionWindow > 0 && fCongestionWindow < sendWindow)
		sendWindow = fCongestionWindow;

	// fSendUnacknowledged
	//  |    fSendNext      fSendMax
	//  |        |              |
	//  v        v              v
	//  -----------------------------------
	//  | effective window           |
	//  -----------------------------------

	// Flight size represents the window of data which is currently in the
	// ether. We should never send data such as the flight size becomes larger
	// than the effective window. Note however that the effective window may be
	// reduced (by congestion for instance), so at some point in time flight
	// size may be larger than the currently calculated window.

	uint32 flightSize = (fSendMax - fSendUnacknowledged).Number();
	uint32 consumedWindow = (fSendNext - fSendUnacknowledged).Number();

	if (consumedWindow > sendWindow) {
		sendWindow = 0;
	} else
		sendWindow -= consumedWindow;

	// whether the congestion window, not the peer's window or the
	// application, holds data back now (see _Acknowledged())
	if (!force) {
		fCongestionWindowLimited = fCongestionWindow > 0
			&& fCongestionWindow < fSendWindow
			&& fSendQueue.Available(fSendNext) > sendWindow;
	}

	uint32 length = min_c(fSendQueue.Available(fSendNext), sendWindow);
	if (!force && length == 0 && !state_needs_finish(fState)) {
		// try to get a window update
		if (sendWindow == 0 && !gStackModule->is_timer_active(&fPersistTimer))
			_StartPersistTimer();

		// Nothing to send.
		return B_OK;
	}

	bool shouldStartRetransmitTimer = fSendNext == fSendUnacknowledged;
	bool retransmit = fSendNext < fSendMax;

	if (fDuplicateAcknowledgeCount != 0) {
		// send at most 1 SMSS of data when under limited transmit, fast transmit/recovery
		length = min_c(length, fSendMaxSegmentSize);
	}

	// A device that segments TCP gets up to NET_DEVICE_MAX_OFFLOAD_SIZE in
	// one buffer, a whole number of segments; not for retransmissions, nor
	// in fast recovery (airos-works/haiku#124)
	net_device* device = _SendDevice();
	const bool segmentation = !retransmit && fDuplicateAcknowledgeCount == 0
		&& fState == ESTABLISHED && Domain()->family == AF_INET
		&& device != NULL
		&& (device->offload & NET_DEVICE_OFFLOAD_TCP_SEGMENTATION_IPV4) != 0;

	do {
		uint32 optionsLength = tcp_options_length(segment);
		uint32 segmentMaxSize = fSendMaxSegmentSize > optionsLength
			? fSendMaxSegmentSize - optionsLength : 0;
		uint32 segmentLength = min_c(length, segmentMaxSize);
		if (segmentation && segmentMaxSize > 0 && length > segmentMaxSize) {
			// leave room for the headers in the device's limit
			uint32 maxLength = (NET_DEVICE_MAX_OFFLOAD_SIZE - 128)
				/ segmentMaxSize * segmentMaxSize;
			segmentLength = min_c(length, maxLength);
			if (segmentLength % segmentMaxSize != 0
				&& fSendNext + segmentLength != fSendQueue.LastSequence()) {
				// whole segments only, unless this is the end of the data:
				// the rest waits for more data or window like any partial
				// segment
				segmentLength -= segmentLength % segmentMaxSize;
			}
		}

		bool holeEnd = false;
		if (retransmit && fDuplicateAcknowledgeCount == 0
			&& fScoreboardCount > 0) {
			// after a timeout, skip what the peer reported
			uint32 untilReported = _SkipReported();
			uint32 available = fSendQueue.Available(fSendNext);
			if (untilReported < segmentLength) {
				segmentLength = untilReported;
				holeEnd = true;
			}
			if (available < segmentLength)
				segmentLength = available;
			// (nothing left but a FIN still goes out below)
		}

		if (retransmit && fDuplicateAcknowledgeCount == 0 && !holeEnd
			&& segmentLength < segmentMaxSize
			&& (segmentLength == 0 || fSendUnacknowledged < fSendNext)
			&& fSendNext + segmentLength < fSendQueue.LastSequence()) {
			// (the end of the data, not fSendMax: that counts a FIN too, so
			// the last, short segment before a FIN was never resent after a
			// timeout and the connection hung - airos-works/haiku#125)
			// After a timeout, slow start resends in full segments: the
			// window counts the MSS with its options, so what is left of it
			// would otherwise go out as a runt of a few bytes. But the first
			// one goes in any case: the peer's window may be that small.
			break;
		}

		if ((fSendNext + segmentLength) == fSendQueue.LastSequence() && !force) {
			if (state_needs_finish(fState))
				segment.flags |= (fFlags & FLAG_USER_CLOSED) != 0 ? TCP_FLAG_RESET : TCP_FLAG_FINISH;
			if (length > 0)
				segment.flags |= TCP_FLAG_PUSH;
		}

		// Determine if we should really send this segment
		if (!force && !retransmit && !_ShouldSendSegment(segment, segmentLength,
				segmentMaxSize, flightSize)) {
			if (fSendQueue.Available()
				&& !gStackModule->is_timer_active(&fPersistTimer)
				&& !gStackModule->is_timer_active(&fRetransmitTimer))
				_StartPersistTimer();
			break;
		}

		// Data stays here while enough of it waits in the device. What has
		// to be sent again does not wait: it is little, and overdue.
		if (!force && !retransmit && segmentLength > 0 && !_DeviceAllows()) {
			// it is not the window that holds it back
			fCongestionWindowLimited = false;
			break;
		}

		// pacing: what the path takes in a round trip spread over it,
		// not sent as one burst (as Linux does)
		if (!force && segmentLength > 0 && !_PacingAllows(segmentLength))
			break;

		net_buffer *buffer = gBufferModule->create(256);
		if (buffer == NULL) {
			_RetrySendLater();
			return B_NO_MEMORY;
		}

		status_t status = B_OK;
		if (segmentLength > 0)
			status = fSendQueue.Get(buffer, fSendNext, segmentLength);
		if (status < B_OK) {
			gBufferModule->free(buffer);
			_RetrySendLater();
			return status;
		}

		if (segmentLength > segmentMaxSize) {
			buffer->buffer_flags |= NET_BUFFER_SEGMENTATION_OFFLOAD;
			buffer->segment_size = (uint16)segmentMaxSize;
		}

		sendWindow -= buffer->size;

		const tcp_sequence previousSendNext = fSendNext;
		status = _PrepareAndSend(segment, buffer, retransmit);
		if (status != B_OK) {
			// Sending failed locally (no route, interface down, no buffers).
			// Let the retransmit timer try again later, so that queued data
			// still leaves once the path is back, and the connection still
			// times out if it never is.
			_RetrySendLater();
			return status;
		}

		if (shouldStartRetransmitTimer && fSendNext != previousSendNext) {
			// Only for what takes sequence space: there is nothing to
			// send again of an empty segment, and when the timer ran out
			// for one, with nothing in flight, that counted as a loss
			// all the same (airos-works/haiku#173).
			TRACE("starting initial retransmit timer of: %" B_PRIdBIGTIME,
				fRetransmitTimeout);
			gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
			T(TimerSet(this, "retransmit", fRetransmitTimeout));
			shouldStartRetransmitTimer = false;
		}
		if (!retransmit && _ProbeArmable()) {
			// a probe timeout counts from the last new data (RFC 8985 7.2)
			_ArmRetransmitOrProbe();
		}

		length -= segmentLength;
		segment.flags &= ~(TCP_FLAG_SYNCHRONIZE | TCP_FLAG_RESET
			| TCP_FLAG_FINISH);

		if (retransmit && fDuplicateAcknowledgeCount != 0) {
			// fast retransmit and recovery send one segment at a time;
			// after a timeout, slow start may send what the window allows
			// (it sent one segment per ACK before, whatever the window)
			break;
		}

		if (segmentLength == 0) {
			// no room for data in a segment: sending again would only repeat
			// this empty one for ever (airos-works/haiku#128)
			break;
		}
	} while (length > 0);

	return B_OK;
}


int
TCPEndpoint::_MaxSegmentSize(const sockaddr* address) const
{
	return next->module->get_mtu(next, address) - sizeof(tcp_header);
}


status_t
TCPEndpoint::_PrepareSendPath(const sockaddr* peer)
{
	// the socket may have been connected to somewhere else before
	gDatalinkModule->put_route(Domain(), fRoute);
	fRoute = gDatalinkModule->get_route(Domain(), peer);
	if (fRoute == NULL)
		return ENETUNREACH;

	if ((fRoute->flags & RTF_LOCAL) != 0)
		fFlags |= FLAG_LOCAL;
	else
		fFlags &= ~FLAG_LOCAL;

	// make sure connection does not already exist
	sockaddr_storage storage;
	status_t status = fManager->SetConnection(this, *LocalAddress(), peer,
		RouteSource(fRoute, peer, storage));
	if (status < B_OK)
		return status;

	// RFC 6528: a 4 microsecond clock plus a keyed hash of the connection,
	// so that one connection's numbers tell nothing about another's
	fInitialSendSequence = connection_hash(*LocalAddress(), peer, 0)
		+ (uint32)(system_time() >> 2);
	fTimestampOffset = connection_hash(*LocalAddress(), peer, 1);
	fSendNext = fInitialSendSequence;
	fSendUnacknowledged = fInitialSendSequence;
	fSendMax = fInitialSendSequence;
	fSendUrgentOffset = fInitialSendSequence;
	fRecover = fInitialSendSequence;
	fSmallSegments = 0;
	_InitRecoveryMarks(fInitialSendSequence);

	// we are counting the SYN here
	fSendQueue.SetInitialSequence(fSendNext + 1);

	fReceiveMaxSegmentSize = _MaxSegmentSize(peer);

	int yes = 1;
	next->module->setsockopt(next, IPPROTO_IP, IP_DONTFRAG, &yes, sizeof(yes));

	// Compute the window shift we advertise to our peer - if it doesn't support
	// this option, this will be reset to 0 (when its SYN is received)
	fReceiveWindowShift = 0;
	while (fReceiveWindowShift < TCP_MAX_WINDOW_SHIFT
			&& (0xffffUL << fReceiveWindowShift) < socket->receive.buffer_size) {
		fReceiveWindowShift++;
	}

	// Increase to a default of 8 (window minimum 256 bytes, maximum 15 MB.)
	// On a local connection, more than what fits into the CPU caches doesn't
	// gain anything (maximum 512 KB), but without a shift the window cannot
	// grow at all, and sender and receiver took turns with each 64 KB.
	fReceiveWindowShift = max_c(fReceiveWindowShift, IsLocal() ? 3 : 8);

	return B_OK;
}


void
TCPEndpoint::_Acknowledged(tcp_segment_header& segment)
{
	TRACE("_Acknowledged(): ack %" B_PRIu32 "; uack %" B_PRIu32 "; next %"
		B_PRIu32 "; max %" B_PRIu32, segment.acknowledge,
		fSendUnacknowledged.Number(), fSendNext.Number(), fSendMax.Number());

	ASSERT(fSendUnacknowledged <= segment.acknowledge);

	if (fSendUnacknowledged < segment.acknowledge) {
		fSendQueue.RemoveUntil(segment.acknowledge);

		uint32 bytesAcknowledged = segment.acknowledge - fSendUnacknowledged.Number();
		fPreviousHighestAcknowledge = fSendUnacknowledged;
		fSendUnacknowledged = segment.acknowledge;
		_PruneScoreboard();
		fScoreboardKeptAtTimeout = false;
		fRetransmitStart = 0;
			// the peer makes progress, restart the give-up clock
		if ((fFlags & FLAG_CLOSED) != 0 && !BufferQueue::IsMemoryTight())
			_UpdateTimeWait();
		uint32 flightSize = (fSendMax - fSendUnacknowledged).Number();
		int32 expectedSamples = flightSize / (fSendMaxSegmentSize << 1);

		// the acknowledgment of the SYN/ACK MUST NOT increase the size of the
		// congestion window
		bool synchronizeOnly = fPreviousHighestAcknowledge == fInitialSendSequence
			&& bytesAcknowledged == 1;

		if ((fFlags & FLAG_RECOVERY) != 0) {
			if (tcp_sequence(segment.acknowledge) > fRecover) {
				// A full acknowledgement ends fast recovery (RFC 6582 3.2,
				// step 3). This used to happen in the slow path of
				// _Receive() only, so an ACK taken by the fast path left
				// recovery on for good (airos-works/haiku#125).
				fCongestionWindow = min_c(fSlowStartThreshold,
					max_c(flightSize, fSendMaxSegmentSize)
						+ fSendMaxSegmentSize);
				fFlags &= ~FLAG_RECOVERY;
				fDuplicateAcknowledgeCount = 0;
				fHighRetransmitted = fSendUnacknowledged;
			} else if ((fFlags & FLAG_OPTION_SACK_PERMITTED) != 0) {
				// a partial acknowledgement with SACK: the window stays at
				// ssthresh, the pipe says what can go (RFC 6675)
				// Only what the scoreboard shows lost is resent (RFC 6675
				// NextSeg()). Resending the first unacknowledged segment
				// when it named no hole, as NewReno does, resent a whole
				// window one segment per ACK after a reordering had started
				// recovery: data the peer had, reported back as D-SACKs,
				// and recovery after recovery cut the window to a
				// crawl (#113).
				if (!(fSendUnacknowledged < fHighRetransmitted))
					_RetransmitNextHole();
				fSendNext = fSendMax;
				_RecoverySend();
			} else {
				// a partial acknowledgement: retransmit the next hole and
				// deflate the window by what was acknowledged (step 4). With
				// SACK, the next hole is the first range not reported and not
				// yet retransmitted; without, it is the first unacknowledged
				// segment.
				if (!_RetransmitNextHole()
					&& !(fSendUnacknowledged < fHighRetransmitted)) {
					// the first unacknowledged segment was not resent yet
					_ResendFirstUnacknowledged();
					fSendNext = fSendMax;
				}

				fCongestionWindow = bytesAcknowledged < fCongestionWindow
					? fCongestionWindow - bytesAcknowledged : 0;
				if (bytesAcknowledged >= fSendMaxSegmentSize)
					fCongestionWindow += fSendMaxSegmentSize;
				fCongestionWindow = max_c(fCongestionWindow,
					fSendMaxSegmentSize);
			}
		} else {
			fDuplicateAcknowledgeCount = 0;

			if (!synchronizeOnly) {
				// RFC 3465 byte counting: slow start grows by what was
				// acknowledged (at most two segments per ACK); counting ACKs
				// instead slowed growth against receivers that acknowledge
				// many segments at once. Congestion avoidance is CUBIC's,
				// which counts bytes too.
				// Only a window in use grows (RFC 7661, Linux's
				// tcp_is_cwnd_limited()): while the peer's window or the
				// application held the flight back, the window grew on
				// regardless, and once the peer opened up it went out as
				// one burst of hundreds of segments - timeouts on a clean
				// 2 ms path with CUBIC (airos-works/haiku#125).
				// A sender that segments in the device holds back the rest
				// of a 64 KB block, so the window counts as used when the
				// last send stopped at it, too.
				const uint32 flightBefore = flightSize + bytesAcknowledged;
				if (fCongestionWindow < fSlowStartThreshold) {
					if (fCongestionWindowLimited
						|| 2 * (uint64)flightBefore >= fCongestionWindow) {
						fCongestionWindow += min_c(bytesAcknowledged,
							2 * fSendMaxSegmentSize);
					}
				} else if (fCongestionWindowLimited
					|| (uint64)flightBefore + 3 * fSendMaxSegmentSize
						>= fCongestionWindow) {
					_CubicIncrease(bytesAcknowledged);
				}
			}
		}

		if (!synchronizeOnly)
			fSendMaxSegments = UINT32_MAX;

		if (fSendNext < fSendUnacknowledged)
			fSendNext = fSendUnacknowledged;
		if (fSendUnacknowledged >= fFirstSmallSegment)
			fSmallSegments = 0;

		if (fFlags & FLAG_OPTION_TIMESTAMP) {
			int32 roundTrip = tcp_diff_timestamp(
				segment.timestamp_reply - fTimestampOffset);
			_UpdateRoundTripTime(roundTrip,
				expectedSamples > 0 ? expectedSamples : 1);
			_HystartSample(roundTrip);
		} else if (fSendTime != 0 && fRoundTripStartSequence < segment.acknowledge) {
			int32 roundTrip = tcp_diff_timestamp(fSendTime);
			_UpdateRoundTripTime(roundTrip, 1);
			_HystartSample(roundTrip);
			fSendTime = 0;
		}

		if (fSendUnacknowledged == fSendMax) {
			TRACE("all acknowledged, cancelling retransmission timer.");
			gStackModule->cancel_timer(&fRetransmitTimer);
			T(TimerSet(this, "retransmit", -1));
		} else {
			TRACE("data acknowledged, resetting retransmission timer to: %"
				B_PRIdBIGTIME, fRetransmitTimeout);
			fFlags &= ~FLAG_PROBE_SENT;
			_ArmRetransmitOrProbe();
		}

		_UpdateSendBuffer();

		if (is_writable(fState)) {
			// notify threads waiting on the socket to become writable again,
			// once it is worth it
			_NotifyWriter();
		} else if (fSendQueue.Used() == 0) {
			// a close() lingering for the queue to drain waits for this;
			// it slept out the whole linger time before
			fSendCondition.NotifyAll();
		}
	}

	// if there is data left to be sent, or a FIN that could not leave when it
	// was due, send it now
	if (fSendQueue.Used() > 0
		|| (state_needs_finish(fState)
			&& fSendMax <= fSendQueue.LastSequence()))
		_SendQueued();
}


void
TCPEndpoint::_Retransmit()
{
	TRACE("Retransmit()");

	if ((fFlags & FLAG_PROBE_ARMED) != 0) {
		fFlags &= ~FLAG_PROBE_ARMED;
		if (fState == ESTABLISHED && fSendUnacknowledged < fSendMax
			&& (fFlags & (FLAG_RECOVERY | FLAG_PROBE_SENT)) == 0) {
			_SendProbe();
			return;
		}
	}

	// Synchronized states give up once the peer has not acknowledged
	// anything for the user timeout (RFC 1122 4.2.3.5 R2, RFC 5482). The
	// SYN_SENT state is limited by the connect timeout instead (see below).
	bigtime_t giveUpIn = -1;
	if (fState >= ESTABLISHED && fState != TIME_WAIT) {
		if (!_IsWaitingForPeer()) {
			// Nothing is in flight, so nothing was lost: the window and the
			// timeout stay as they are. What a closed window holds back is
			// the persist timer's business.
			fRetransmitStart = 0;
			if (fSendQueue.Used() > 0
				&& !gStackModule->is_timer_active(&fPersistTimer))
				_StartPersistTimer();
			return;
		} else {
			const bigtime_t now = system_time();
			if (fRetransmitStart == 0) {
				// the timer was started when the oldest unacknowledged data
				// was sent (or last acknowledged)
				fRetransmitStart = now - fRetransmitTimeout;
			}

			// A peer that closed its window only has to show that it is
			// still there (as Linux does).
			bigtime_t since = fRetransmitStart;
			if (fSendWindow == 0 && fLastReceiveTime > since)
				since = fLastReceiveTime;

			const bigtime_t limit = fUserTimeout > 0
				? fUserTimeout : TCP_MAX_RETRANSMIT_DURATION;
			giveUpIn = since + limit - now;
			if (giveUpIn <= 0) {
				_Drop(ETIMEDOUT, "peer stopped acknowledging data");
				return;
			}
		}
	}

	// a timeout is not undone
	fUndoRetransmits = -1;

	if (fState == SYNCHRONIZE_SENT
		&& system_time() - fRetransmitStart >= TCP_CONNECTION_TIMEOUT) {
		// nobody may wait in connect(): a non-blocking one learns of it here
		_HandleReset(ETIMEDOUT);
		return;
	}

	if (fState < ESTABLISHED && fRetransmitInitialCount < 4) {
		fRetransmitTimeout = TCP_SYN_RETRANSMIT_TIMEOUT;
		fCongestionWindow = fSendMaxSegmentSize;
	} else {
		NET_STAT_INC(gStackModule, tcp_retransmit_timeouts);
		_ResetSlowStart();
		fDuplicateAcknowledgeCount = 0;
		// Do exponential back off of the retransmit timeout
		fRetransmitTimeout *= 2;
		if (fRetransmitTimeout > TCP_MAX_RETRANSMIT_TIMEOUT)
			fRetransmitTimeout = TCP_MAX_RETRANSMIT_TIMEOUT;
	}

	// The resend after a timeout skips what the peer reported (as Linux
	// does): resending all of it filled the queue again with data the peer
	// had (airos-works/haiku#125). A peer may drop data it reported
	// (RFC 2018 "reneging"), so a second timeout without progress clears
	// the scoreboard (RFC 6675 5.1).
	if (fScoreboardKeptAtTimeout)
		fScoreboardCount = 0;
	fScoreboardKeptAtTimeout = fScoreboardCount > 0;
	fHighRetransmitted = fSendUnacknowledged;

	fSendNext = fSendUnacknowledged;
	if (fState == SYNCHRONIZE_SENT) {
		if (_SendAcknowledge() == B_OK)
			fRetransmitInitialCount++;
		const bigtime_t left = max_c(fRetransmitStart
			+ TCP_CONNECTION_TIMEOUT - system_time(), (bigtime_t)0);
		gStackModule->set_timer(&fRetransmitTimer,
			min_c(fRetransmitTimeout, left));
	} else if (fState == SYNCHRONIZE_RECEIVED) {
		// The SYN-ACK. _SendQueued() below cannot retransmit it: it refuses
		// every state under ESTABLISHED, so sending this state there left the
		// timer firing into a function that declined to do anything.
		//
		// The attempt is counted whether or not it got out, unlike the
		// SYNCHRONIZE_SENT arm above, so that a send that keeps failing (no
		// route, no memory) still runs out of attempts. A passive child has
		// nobody waiting on it until it is accepted, so nothing else would
		// end it. An active open that got here by a simultaneous open is
		// also bounded by connect()'s timeout if connect() blocks, but not
		// if the socket is non-blocking.
		if (fRetransmitInitialCount >= TCP_MAX_SYN_ACKNOWLEDGE_RETRANSMITS) {
			// Give up on the half-open connection. ECONNREFUSED is what a
			// reset arriving in this state reports, and this is the same
			// outcome by a slower route: the peer never completed the
			// handshake. For an unaccepted child, _Close() hands the
			// parent's reference back through set_aborted(); the reference
			// _RetransmitTimer() holds keeps that from deleting the endpoint
			// under its own lock.
			_HandleReset(ECONNREFUSED);
			return;
		}

		fRetransmitInitialCount++;
		_RetransmitSynchronizeAcknowledge();
		gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
	} else {
		_SendQueued();

		// While the peer owes us an acknowledgement, a timer has to run, also
		// if nothing could be sent now: a window that was closed after we had
		// shut down our side stopped them all, and a lost window update then
		// left the connection hanging.
		if (fSendUnacknowledged < fSendMax) {
			if (fSendWindow == 0 && fSendQueue.Used() > 0) {
				if (!gStackModule->is_timer_active(&fPersistTimer))
					_StartPersistTimer();
			} else
				_RetrySendLater();
		}
	}

	if (giveUpIn >= 0 && giveUpIn < fRetransmitTimeout
		&& gStackModule->is_timer_active(&fRetransmitTimer)) {
		// don't overshoot the user timeout by up to a backed off RTO
		gStackModule->set_timer(&fRetransmitTimer, giveUpIn);
	}

	fRecover = fSendNext - 1;
	if ((fFlags & FLAG_RECOVERY) != 0)
		fFlags &= ~FLAG_RECOVERY;
}


void
TCPEndpoint::_UpdateRoundTripTime(int32 roundTripTime, int32 expectedSamples)
{
	if (roundTripTime < 0)
		return;

	// RFC 6298 in microseconds. The estimate used to be kept in whole
	// milliseconds and every correction divided by expectedSamples * 8, so
	// with much data in flight (2,900 for 1 MiB) a sample had to be seconds
	// off to move it at all, and the retransmit timeout froze at its first
	// value (airos-works/haiku#125). RFC 7323 appendix G still scales the
	// gains down for the many samples per round trip timestamps give, but
	// no further than to an eighth.
	bigtime_t sample = (bigtime_t)roundTripTime * kTimestampFactor;
	if (sample == 0)
		sample = kTimestampFactor / 2;
		// below the clock's resolution
	if (expectedSamples < 1)
		expectedSamples = 1;
	else if (expectedSamples > 8)
		expectedSamples = 8;

	if (fSmoothedRTT < 0) {
		fSmoothedRTT = sample;
		fRTTVariation = sample / 2;
	} else {
		bigtime_t delta = fSmoothedRTT - sample;
		if (delta < 0)
			delta = -delta;
		fRTTVariation += (delta - fRTTVariation) / (expectedSamples * 4);
		fSmoothedRTT += (sample - fSmoothedRTT) / (expectedSamples * 8);
	}

	fSmoothedRoundTripTime = max_c((int32)(fSmoothedRTT / kTimestampFactor),
		(int32)1);
	fRoundTripVariation = (int32)(fRTTVariation / kTimestampFactor);
	fRetransmitTimeout = fSmoothedRTT
		+ max_c((bigtime_t)100 * kTimestampFactor, 4 * fRTTVariation);

	if (fRetransmitTimeout > TCP_MAX_RETRANSMIT_TIMEOUT)
		fRetransmitTimeout = TCP_MAX_RETRANSMIT_TIMEOUT;

	if (fRetransmitTimeout < TCP_MIN_RETRANSMIT_TIMEOUT)
		fRetransmitTimeout = TCP_MIN_RETRANSMIT_TIMEOUT;

	TRACE("  RTO is now %" B_PRIdBIGTIME " (after rtt %" B_PRId32 "ms)",
		fRetransmitTimeout, roundTripTime);
}


void
TCPEndpoint::_ResetSlowStart()
{
	// As Linux's tcp_enter_loss(): a timeout in fast recovery, or right
	// after another, keeps the threshold the loss already set. Otherwise
	// the window is cut, not what was sent: that counts what the peer
	// reported (SACK), so a timeout after a recovery set the threshold to
	// almost twice what the path holds, and the next slow start overflowed
	// its queue by hundreds of segments.
	if ((fFlags & FLAG_RECOVERY) == 0
		&& fCongestionWindow > fSendMaxSegmentSize) {
		fSlowStartThreshold = _CubicCongestionEvent(min_c(fCongestionWindow,
			(fSendMax - fSendUnacknowledged).Number()));
	}
	fCongestionWindow = fSendMaxSegmentSize;
}


/*!	HyStart++ (RFC 9406 4.2, without its conservative phase, as Linux's
	HyStart): leaves the first slow start once the smallest round trip of a
	round grew by an eighth of the last round's (4 to 16 ms), before the
	window overshoots the path by the whole queue and loses hundreds of
	segments at once.
*/
void
TCPEndpoint::_HystartSample(int32 roundTrip)
{
	if (fSlowStartThreshold != kInitialSlowStartThreshold || roundTrip < 0
		|| fCongestionWindow >= fSlowStartThreshold)
		return;

	if ((uint32)roundTrip < fHystartMinRoundTrip)
		fHystartMinRoundTrip = roundTrip;
	if (fCongestionWindow < 16 * fSendMaxSegmentSize
		&& (uint32)roundTrip - fHystartMinRoundTrip > fHystartJitter)
		fHystartJitter = (uint32)roundTrip - fHystartMinRoundTrip;

	if (!(fSendUnacknowledged < fHystartRoundEnd)) {
		// a new round: what is in flight now is acknowledged at its end
		fHystartLastMinimum = fHystartMinimum;
		fHystartMinimum = UINT32_MAX;
		fHystartSamples = 0;
		fHystartRoundEnd = fSendMax;
	}

	// The first samples of a round are of segments sent at the start of the
	// round before, and a paced slow start builds its queue later in the
	// round: they still saw the path empty when the window had already
	// grown past it. On an 80 ms path the window went from 1 to 1.5 MB with
	// every round's first samples at the smallest round trip, and the next
	// round lost a third of a window. So the queue also counts when the
	// samples stand above the smallest round trip for eight in a row and a
	// quarter of a round trip: a stalled peer (or virtual machine) delays a
	// burst of ACKs at once, and leaving slow start early on a long path
	// costs seconds of growth.
	// The rise has to stand out of the path's own noise, as the first
	// rounds showed it before the window could queue: the X399's path to
	// Sydney wanders by 4 to 7 ms in the evening, and every such step ended
	// slow start at a fraction of the path - uploads took 2 to 5 s where
	// Linux took 0.5 (#113).
	uint32 threshold = max_c(4U, min_c(fHystartMinRoundTrip / 8, 16U));
	threshold = max_c(threshold, min_c(fHystartJitter + 2, 32U));
	if (fHystartLastMinimum != UINT32_MAX
		&& (uint32)roundTrip >= fHystartMinRoundTrip + threshold) {
		const bigtime_t now = system_time();
		if (fHystartHighSamples++ == 0)
			fHystartHighSince = now;
		if (fHystartHighSamples >= 8
			&& now - fHystartHighSince
				>= (bigtime_t)fHystartMinRoundTrip * 1000 / 4
			&& fCongestionWindow >= 16 * fSendMaxSegmentSize) {
			fSlowStartThreshold = fCongestionWindow;
			return;
		}
	} else
		fHystartHighSamples = 0;

	const int32 kSamples = 8;
	if (fHystartSamples >= kSamples)
		return;
	if ((uint32)roundTrip < fHystartMinimum)
		fHystartMinimum = roundTrip;
	fHystartSamples++;

	if (fHystartSamples < kSamples || fHystartLastMinimum == UINT32_MAX
		|| fCongestionWindow < 16 * fSendMaxSegmentSize)
		return;
	threshold = max_c(4U, min_c(fHystartLastMinimum / 8, 16U));
	if (fHystartMinimum >= fHystartLastMinimum + threshold)
		fSlowStartThreshold = fCongestionWindow;
}


//	#pragma mark - pacing


/*!	The rate the connection sends at, in bytes per second: the window per
	round trip, twice that in slow start (it doubles the window each round
	trip) and a quarter more after it, as Linux paces; 0 before there is a
	round trip estimate.
*/
uint64
TCPEndpoint::_PacingRate() const
{
	if (fSmoothedRTT <= 0 || fCongestionWindow == 0
		|| (fFlags & FLAG_LOCAL) != 0)
		return 0;
	uint64 rate = (uint64)fCongestionWindow * 1000000 / fSmoothedRTT;
	return fCongestionWindow < fSlowStartThreshold ? rate * 2 : rate * 5 / 4;
}


/*!	Whether \a bytes may go out now; if not, the pacing timer sends them
	when they may. The sender may get ahead by about a millisecond (at least
	four segments). Without it a whole window left at line rate: 148 frames
	within a millisecond from a 1 Gbit/s link into a slower uplink, a third
	of an upload retransmitted, 0.7-14 MB/s where Linux sent 23 (#113).
*/
bool
TCPEndpoint::_PacingAllows(uint32 bytes)
{
	uint64 rate = _PacingRate();
	if (rate == 0)
		return true;

	const bigtime_t now = system_time();
	const int64 burst = max_c((int64)(rate / 1000),
		(int64)(4 * fSendMaxSegmentSize));
	if (fPacingTime != 0) {
		fPacingBudget += (int64)((uint64)(now - fPacingTime) * rate / 1000000);
		if (fPacingBudget > burst)
			fPacingBudget = burst;
	} else
		fPacingBudget = burst;
	fPacingTime = now;

	// a segmentation block larger than the burst still goes, and the
	// budget goes negative for it
	int64 needed = min_c((int64)bytes, burst);
	if (fPacingBudget >= needed) {
		fPacingBudget -= bytes;
		return true;
	}

	if (!gStackModule->is_timer_active(&fPacingTimer)) {
		bigtime_t wait = (bigtime_t)((needed - fPacingBudget) * 1000000
			/ (int64)rate) + 1;
		gStackModule->set_timer(&fPacingTimer, max_c(wait, (bigtime_t)20));
	}
	return false;
}


//	#pragma mark - device queue


// How long the data of a connection may wait in the device. Wireless devices
// put many frames into one transmission and need some to choose from.
static const bigtime_t kDeviceQueueTime = 2000;
static const bigtime_t kWirelessQueueTime = 8000;
// When a device that did not tell that anything was sent is given more.
static const bigtime_t kDeviceStallTime = 10000;
static const bigtime_t kWirelessStallTime = 50000;
static const uint8 kMaxDeviceLimitShift = 12;
// The most a connection gets because the device ran out of data: twice.
static const uint8 kMaxDryLimitShift = 1;


/*!	The device the connection sends with, NULL if there is none. */
net_device*
TCPEndpoint::_SendDevice() const
{
	if (fRoute == NULL || (fRoute->flags & RTF_LOCAL) != 0
		|| fRoute->interface_address == NULL
		|| fRoute->interface_address->interface == NULL)
		return NULL;

	return fRoute->interface_address->interface->device;
}


/*!	Whether the device has room for more of this connection's data; if not, the
	pacing timer or the next acknowledgement tries again.

	Without a limit, an upload filled the whole ring of the device, and
	everything else waited behind it: a ping took 11 instead of 0.2 ms at
	1 Gbit/s, and more on slower links. What the device cannot send now can as
	well wait here, as with TCP small queues in Linux.

	The device may be slow to tell what it sent (interrupt moderation, or it
	only looks when it sends the next frame), and the connection must not stop
	for that. What the peer acknowledged has left in any case. A device that
	tells nothing for a while gets twice as much. So does one that ran out of
	data while some was held back here: this thread came too late, or the
	acknowledgements did. As with byte queue limits in Linux.

	If a device tells about everything at once, and only every few milliseconds,
	twice may not be enough: the rate estimated below then falls with what was
	let out, again and again. Such a device gets more each time that happens.
	(A link that is only slow finishes one frame after the other, those of this
	connection or of others.)
*/
bool
TCPEndpoint::_DeviceAllows()
{
	net_device* device = _SendDevice();
	if (fSendAccount == NULL || device == NULL
		|| (device->offload & NET_DEVICE_COUNTS_SENT) == 0)
		return true;

	const int32 queued = atomic_get(&fSendAccount->bytes);
	const uint32 flight = (fSendMax - fSendUnacknowledged).Number();
	const uint32 waiting = min_c((uint32)max_c(queued, (int32)0), flight);
	const bigtime_t now = system_time();
	const bool wireless = IFM_TYPE(device->media) == IFM_IEEE80211;
	const bigtime_t queueTime = wireless ? kWirelessQueueTime
		: kDeviceQueueTime;
	if (waiting == 0 && fDeviceWaitStart != 0) {
		const uint8 maxShift = fDeviceTellsLate
			? kMaxDeviceLimitShift : kMaxDryLimitShift;
		if (fDeviceLimitShift <= maxShift) {
			fDeviceLimitShift = min_c(fDeviceLimitShift + 1, maxShift);
			fDeviceLimitRaised = now;
		}
	}
	if (waiting < 2 * fSendMaxSegmentSize || fSmoothedRTT <= 0) {
		fDeviceWaitStart = 0;
		return true;
	}

	// What is in flight takes a round trip, however long its queues are: that
	// is what the path carries. (The congestion window can be much larger.)
	const uint64 rate = max_c((uint64)flight * 1000000 / fSmoothedRTT,
		(uint64)1);
	uint64 limit = rate * queueTime / 1000000;
	limit = max_c(limit, 2 * (uint64)fSendMaxSegmentSize)
		<< fDeviceLimitShift;

	if (waiting < limit) {
		fDeviceWaitStart = 0;
		if (fDeviceLimitShift > 0 && now - fDeviceLimitRaised > 1000000) {
			// it may have been the link, not the device
			fDeviceLimitShift--;
			fDeviceLimitRaised = now;
		}
		return true;
	}

	const bigtime_t drainTime = (bigtime_t)(waiting * 1000000ULL / rate);
	if (fDeviceWaitStart == 0 || queued != fDeviceWaitBytes) {
		fDeviceWaitStart = now;
		fDeviceWaitBytes = queued;
		fDeviceTellsLate = false;
	} else if (now - fDeviceWaitStart > 4 * drainTime
			+ (wireless ? kWirelessStallTime : kDeviceStallTime)) {
		if (fDeviceLimitShift < kMaxDeviceLimitShift)
			fDeviceLimitShift++;
		fDeviceLimitRaised = now;
		fDeviceWaitStart = 0;
		return true;
	} else {
		const bigtime_t since = max_c(fDeviceWaitStart,
			gBufferModule->last_send_release());
		if (now - since > queueTime + queueTime / 2)
			fDeviceTellsLate = true;
	}

	if (!gStackModule->is_timer_active(&fPacingTimer)) {
		// When half of the limit is left. The device may be faster than this
		// connection was so far, and _PacingAllows() does not make up for
		// more than a millisecond.
		gStackModule->set_timer(&fPacingTimer, max_c((bigtime_t)100,
			min_c((bigtime_t)((waiting - limit / 2) * 1000000ULL / rate),
				(bigtime_t)1000)));
	}
	return false;
}


//	#pragma mark - tail loss probe (RFC 8985 7)


/*!	Whether the retransmit timer may run as a probe timeout: established,
	with SACK (the probe's acknowledgement tells what was lost), outside
	recovery, at the tail of what the application wrote, with data in
	flight and no probe sent for it yet.
*/
bool
TCPEndpoint::_ProbeArmable() const
{
	return fState == ESTABLISHED
		&& (fFlags & (FLAG_OPTION_SACK_PERMITTED | FLAG_RECOVERY
			| FLAG_PROBE_SENT)) == FLAG_OPTION_SACK_PERMITTED
		&& fDuplicateAcknowledgeCount == 0 && fSmoothedRTT > 0
		&& fSendUnacknowledged < fSendMax && fSendNext == fSendMax
		&& fSendQueue.Available(fSendMax) == 0;
		// Only at a tail, with nothing more queued: probes in the middle of
		// a bulk transfer fired while slow start grew the queue faster than
		// the round trip estimate, and cost throughput.
}


/*!	Arms the retransmit timer: as a probe timeout of two round trips (plus
	the peer's delayed ACK when one segment is out) where it is shorter
	than the retransmit timeout, else as that.
*/
void
TCPEndpoint::_ArmRetransmitOrProbe()
{
	bigtime_t timeout = fRetransmitTimeout;
	fFlags &= ~FLAG_PROBE_ARMED;
	if (_ProbeArmable()) {
		bigtime_t probe = max_c(2 * fSmoothedRTT, (bigtime_t)10000);
		if ((fSendMax - fSendUnacknowledged).Number() <= fSendMaxSegmentSize)
			probe += 200000;
		if (probe < timeout) {
			timeout = probe;
			fFlags |= FLAG_PROBE_ARMED;
		}
	}
	gStackModule->set_timer(&fRetransmitTimer, timeout);
	T(TimerSet(this, "retransmit", timeout));
}


/*!	The probe: a segment of new data if there is some, else the last
	segment again. Its acknowledgement shows the losses at the tail (with
	SACK), which otherwise only the retransmit timeout repaired, 200 ms or
	more after the fact (airos-works/haiku#125). The window is left alone.
*/
void
TCPEndpoint::_SendProbe()
{
	fFlags |= FLAG_PROBE_SENT;
	NET_STAT_INC(gStackModule, tcp_loss_probes);

	const tcp_sequence sendMax = fSendMax;
	if (fSendQueue.Available(fSendMax) > 0 && fSendWindow > 0) {
		const uint32 window = fCongestionWindow;
		fCongestionWindow = (fSendMax - fSendUnacknowledged).Number()
			+ fSendMaxSegmentSize;
		fSendNext = fSendMax;
		_SendQueued();
		fCongestionWindow = window;
	}
	if (fSendMax == sendMax) {
		// nothing new went out: resend the last segment's data
		tcp_segment_header segment = _PrepareSendSegment();
		uint32 optionsLength = tcp_options_length(segment);
		uint32 segmentMaxSize = fSendMaxSegmentSize > optionsLength
			? fSendMaxSegmentSize - optionsLength : 0;
		tcp_sequence end = fSendQueue.LastSequence();
		if (fSendMax < end)
			end = fSendMax;
		tcp_sequence start = fSendUnacknowledged;
		if ((end - start).Number() > segmentMaxSize)
			start = end - segmentMaxSize;
		uint32 length = (end - start).Number();
		net_buffer* buffer = length > 0 ? gBufferModule->create(256) : NULL;
		if (buffer != NULL) {
			if (fSendQueue.Get(buffer, start, length) == B_OK) {
				const tcp_sequence next = fSendNext;
				fSendNext = start;
				_PrepareAndSend(segment, buffer, true);
				fSendNext = next;
			} else
				gBufferModule->free(buffer);
		}
	}

	gStackModule->set_timer(&fRetransmitTimer, fRetransmitTimeout);
	T(TimerSet(this, "retransmit", fRetransmitTimeout));
}


//	#pragma mark - CUBIC (RFC 9438)


// C = 0.4 segments/s^3, beta = 0.7; windows in bytes, times in ms
static const uint32 kCubicBeta = 717;
	// / 1024
static const uint32 kCubicRenoAlpha = 542;
	// 3 * (1 - beta) / (1 + beta), / 1024
static const uint64 kCubicTimeFactor = 2500000000ULL;
	// 1 / C in ms^3 per segment
static const int64 kCubicMaxOffset = 40000;
	// ms: keeps offset^3 * the segment size in 64 bits


static uint32
cube_root(uint64 value)
{
	uint64 root = 0;
	for (int shift = 63; shift >= 0; shift -= 3) {
		root <<= 1;
		uint64 step = 3 * root * (root + 1) + 1;
		if ((value >> shift) >= step) {
			value -= step << shift;
			root++;
		}
	}
	return (uint32)root;
}


/*!	A loss (fast retransmit or a timeout): remembers the window as W_max
	(less with fast convergence) and returns the new ssthresh, beta times
	the flight size (RFC 9438 4.6, 4.7, 4.8). Halving it, as Reno does,
	recovered too slowly on long, fast paths (airos-works/haiku#125).
*/
uint32
TCPEndpoint::_CubicCongestionEvent(uint32 flightSize)
{
	uint32 window = fCongestionWindow;
	if (window < fCubicMaxWindow) {
		// fast convergence: let newer flows have the bandwidth
		fCubicMaxWindow = (uint32)((uint64)window * (1024 + kCubicBeta)
			/ 2048);
	} else
		fCubicMaxWindow = window;
	fCubicEpochStart = 0;

	return max_c((uint32)((uint64)flightSize * kCubicBeta / 1024),
		2 * fSendMaxSegmentSize);
}


/*!	Congestion avoidance: grows the window along the cubic function of the
	time since the last reduction, or as Reno would where that is faster
	(RFC 9438 4.2-4.4).
*/
void
TCPEndpoint::_CubicIncrease(uint32 bytesAcknowledged)
{
	const uint32 segmentSize = fSendMaxSegmentSize;
	const uint32 window = fCongestionWindow;
	if (window == 0 || segmentSize == 0)
		return;

	const bigtime_t now = system_time() / 1000;
	const bigtime_t roundTrip = fSmoothedRTT > 0 ? fSmoothedRTT / 1000 : 0;

	// An idle connection does not move along the curve (as Linux shifts
	// the epoch): growth continues where it stopped.
	if (fCubicEpochStart != 0
		&& now - fCubicLastAcknowledge > max_c(2 * roundTrip, (bigtime_t)200)) {
		fCubicEpochStart += now - fCubicLastAcknowledge;
	}
	fCubicLastAcknowledge = now;

	if (fCubicEpochStart == 0) {
		fCubicEpochStart = now > 0 ? now : 1;
		fCubicEstimate = (uint64)window << 10;
		fCubicRemainder = 0;
		if (window < fCubicMaxWindow) {
			fCubicK = cube_root((uint64)(fCubicMaxWindow - window)
				* kCubicTimeFactor / segmentSize);
			fCubicOrigin = fCubicMaxWindow;
		} else {
			fCubicK = 0;
			fCubicOrigin = window;
		}
	}

	// the window Reno would have reached (RFC 9438 4.3)
	const uint32 alpha = (fCubicEstimate >> 10) >= fCubicMaxWindow
		? 1024 : kCubicRenoAlpha;
	fCubicEstimate += (uint64)alpha * bytesAcknowledged * segmentSize / window;

	// W_cubic(t + RTT)
	int64 offset = now - fCubicEpochStart + roundTrip - (int64)fCubicK;
	if (offset > kCubicMaxOffset)
		offset = kCubicMaxOffset;
	else if (offset < -kCubicMaxOffset)
		offset = -kCubicMaxOffset;
	int64 target = (int64)fCubicOrigin
		+ offset * offset * offset * (int64)segmentSize
			/ (int64)kCubicTimeFactor;
	if (target > (int64)window + window / 2)
		target = (int64)window + window / 2;

	const uint32 estimate = (uint32)min_c(fCubicEstimate >> 10,
		(uint64)UINT32_MAX);
	if (target < (int64)estimate) {
		// the Reno-friendly region
		if (estimate > window)
			fCongestionWindow = estimate;
		return;
	}

	if (target > (int64)window) {
		fCubicRemainder += (uint64)(target - window) * bytesAcknowledged;
		uint64 increase = fCubicRemainder / window;
		fCubicRemainder -= increase * window;
		fCongestionWindow = (uint32)min_c((uint64)window + increase,
			(uint64)UINT32_MAX / 2);
	}
}


//	#pragma mark - timer


/*static*/ void
TCPEndpoint::_RetransmitTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;
	T(TimerTriggered(endpoint, "retransmit"));

	// Giving up can abort the socket (a connection not accepted yet), which
	// may drop the last reference otherwise. If there is none left, the
	// endpoint is being deleted.
	if (!gSocketModule->acquire_socket(endpoint->socket))
		return;

	MutexLocker locker(endpoint->fLock);
	if (locker.IsLocked() && !gStackModule->is_timer_active(timer)
		&& (endpoint->fFlags & FLAG_DELETING) == 0)
		endpoint->_Retransmit();

	locker.Unlock();
	gSocketModule->release_socket(endpoint->socket);
}


/*static*/ void
TCPEndpoint::_PacingTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;

	MutexLocker locker(endpoint->fLock);
	if (!locker.IsLocked() || endpoint->State() == CLOSED
		|| (endpoint->fFlags & FLAG_DELETING) != 0)
		return;

	if (endpoint->fDeviceWaitStart != 0) {
		// waiting for the device, which may only look when it is asked to
		net_device* device = endpoint->_SendDevice();
		if (device != NULL && device->module->reclaim_sent != NULL)
			device->module->reclaim_sent(device);
	}

	if ((endpoint->fFlags & (FLAG_RECOVERY | FLAG_OPTION_SACK_PERMITTED))
			== (FLAG_RECOVERY | FLAG_OPTION_SACK_PERMITTED)) {
		endpoint->fSendNext = endpoint->fSendMax;
		endpoint->_RecoverySend();
	} else if ((endpoint->fFlags & FLAG_RECOVERY) != 0) {
		// NewReno: the fast retransmit first, if it was held back
		if (endpoint->_ResendFirstUnacknowledged()) {
			endpoint->fSendNext = endpoint->fSendMax;
			endpoint->_SendQueued();
		}
	} else
		endpoint->_SendQueued();
}


/*static*/ void
TCPEndpoint::_PersistTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;
	T(TimerTriggered(endpoint, "persist"));

	MutexLocker locker(endpoint->fLock);
	if (!locker.IsLocked())
		return;

	// the timer might not have been canceled early enough
	if (endpoint->State() == CLOSED
		|| (endpoint->fFlags & FLAG_DELETING) != 0)
		return;

	if (endpoint->fSendWindow == 0) {
		// The peer closed its window: nothing can be sent, so ask for the
		// window. The probe used to be the empty segment _SendQueued() is
		// left with, at SND.NXT, which is what the peer expects and so
		// draws no answer: a lost window update was never repaired. With
		// everything acknowledged that segment also started the retransmit
		// timer, and its expiry was taken for a loss, each time: the
		// timeout doubled, the congestion window fell to one segment, and
		// the back off below never ran (airos-works/haiku#173).
		if (endpoint->fSendQueue.Used() > 0)
			endpoint->_SendKeepAlive();
	} else {
		// what was held back for a full segment's worth goes out now
		endpoint->_SendQueued(true);
	}

	// Keep probing, backing off, while the window stays closed and data
	// waits: a lost window update used to stall the connection after the
	// one probe (airos-works/haiku#125).
	if (endpoint->fSendWindow == 0 && endpoint->fSendQueue.Used() > 0
		&& !gStackModule->is_timer_active(&endpoint->fPersistTimer)
		&& !gStackModule->is_timer_active(&endpoint->fRetransmitTimer)) {
		if (endpoint->fPersistShift < 6)
			endpoint->fPersistShift++;
		gStackModule->set_timer(&endpoint->fPersistTimer,
			TCP_PERSIST_TIMEOUT << endpoint->fPersistShift);
	}
}


/*static*/ void
TCPEndpoint::_DelayedAcknowledgeTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;
	T(TimerTriggered(endpoint, "delayed ack"));

	MutexLocker locker(endpoint->fLock);
	if (!locker.IsLocked())
		return;

	// the timer might not have been canceled early enough
	if (endpoint->State() == CLOSED
		|| (endpoint->fFlags & FLAG_DELETING) != 0)
		return;

	endpoint->_SendAcknowledge();
}


/*static*/ void
TCPEndpoint::_KeepAliveTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;
	T(TimerTriggered(endpoint, "keepalive"));

	// see _RetransmitTimer()
	if (!gSocketModule->acquire_socket(endpoint->socket))
		return;

	MutexLocker locker(endpoint->fLock);
	if (locker.IsLocked() && !gStackModule->is_timer_active(timer)
		&& (endpoint->fFlags & FLAG_DELETING) == 0)
		endpoint->_KeepAlive();

	locker.Unlock();
	gSocketModule->release_socket(endpoint->socket);
}


/*!	A SYN arrived for this connection while it is over: in TIME_WAIT, or CLOSED
	with the application still holding the socket. The peer opens a new
	connection on the same addresses and ports, as a client making many short
	connections does once its ephemeral ports wrap around. If the segment
	clearly belongs to a new incarnation (a newer timestamp, or a sequence
	number past the old connection's end; RFC 1122 4.2.2.13 and RFC 6191),
	this endpoint gives up the addresses and true is returned: the caller hands
	the segment to the listening endpoint. Before, such a SYN was dropped, and
	the peer's connect() hung for up to the whole 2 MSL (two minutes), or until
	the application closed its socket.
*/
bool
TCPEndpoint::MakeWayForNewConnection(const tcp_segment_header& segment)
{
	MutexLocker locker(fLock);
	if (!locker.IsLocked() || (fState != TIME_WAIT && fState != CLOSED))
		return false;
	if ((segment.flags & (TCP_FLAG_SYNCHRONIZE | TCP_FLAG_ACKNOWLEDGE
			| TCP_FLAG_RESET)) != TCP_FLAG_SYNCHRONIZE) {
		return false;
	}

	if (fState == CLOSED) {
		// reset or timed out: nothing of it can be confused with the new one
		fManager->RemoveConnection(this);
		return true;
	}

	const bool newSequence = tcp_sequence(segment.sequence) > fReceiveNext;
	bool newIncarnation;
	if ((fFlags & FLAG_OPTION_TIMESTAMP) != 0
		&& (segment.options & TCP_HAS_TIMESTAMPS) != 0) {
		const int32 age = (int32)(segment.timestamp_value - fReceivedTimestamp);
		newIncarnation = age > 0 || (age == 0 && newSequence);
	} else
		newIncarnation = newSequence;
	if (!newIncarnation)
		return false;

	if ((fFlags & FLAG_CLOSED) == 0) {
		// The application has not closed the socket yet, and may still read
		// what is left: only take the endpoint out of the way.
		fManager->RemoveConnection(this);
		return true;
	}

	// The TIME_WAIT timer holds the last reference of a closed socket; take
	// it over unless the timer is firing right now.
	if (!gStackModule->cancel_timer(&fTimeWaitTimer))
		return false;
	T(TimerSet(this, "time-wait", -1));

	fFlags &= ~FLAG_CLOSED;
	fState = CLOSED;
	T(State(this));
	locker.Unlock();

	gSocketModule->release_socket(socket);
	return true;
}


/*!	The 2MSL timer. If the socket was closed, it also runs in the states before
	TIME_WAIT, and ends the connection.

	What the program wrote before it closed the socket may take longer than that
	to send, though, and nobody would learn that the rest was thrown away. So
	_Acknowledged() starts the timer again whenever the peer took some of it.
	When it expires, the peer took nothing for the whole time, because its
	window is closed, and gets a reset. Linux and FreeBSD limit this case as
	well, with a similar time. While all connections together take too much
	memory, the timer is not started again.
*/
/*static*/ void
TCPEndpoint::_TimeWaitTimer(net_timer* timer, void* _endpoint)
{
	TCPEndpoint* endpoint = (TCPEndpoint*)_endpoint;
	T(TimerTriggered(endpoint, "time-wait"));

	MutexLocker locker(endpoint->fLock);
	if (!locker.IsLocked() || (endpoint->fFlags & FLAG_DELETING) != 0)
		return;
	if (gStackModule->is_timer_active(timer)) {
		// it was started again while this waited for the lock
		return;
	}

	if ((endpoint->fFlags & FLAG_CLOSED) == 0) {
		endpoint->fFlags |= FLAG_DELETE_ON_CLOSE;
		return;
	}

	const tcp_state state = endpoint->fState;
	if (state == FINISH_SENT || state == CLOSING
		|| state == WAIT_FOR_FINISH_ACKNOWLEDGE) {
		// not everything was acknowledged
		endpoint->_CancelConnectionTimers();
		endpoint->fState = CLOSED;
		T(State(endpoint));
		endpoint->fSendNext = endpoint->fSendMax;
		endpoint->_SendReset(true);
	}

	endpoint->fFlags &= ~FLAG_CLOSED;
	locker.Unlock();

	gSocketModule->release_socket(endpoint->socket);
}


/*static*/ status_t
TCPEndpoint::_WaitForCondition(ConditionVariable& condition,
	MutexLocker& locker, bigtime_t timeout)
{
	ConditionVariableEntry entry;
	condition.Add(&entry);

	locker.Unlock();
	status_t result = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT, timeout);
	locker.Lock();

	return result;
}


//	#pragma mark -


void
TCPEndpoint::Dump() const
{
	kprintf("TCP endpoint %p\n", this);
	kprintf("  socket: %p\n", socket);
	kprintf("  state: %s\n", name_for_state(fState));
	kprintf("  flags: 0x%" B_PRIx32 "\n", fFlags);
#if KDEBUG
	kprintf("  lock: { %p, holder: %" B_PRId32 " }\n", &fLock, fLock.holder);
#endif
	kprintf("  accept sem: %" B_PRId32 "\n", fAcceptSemaphore);
	kprintf("  options: 0x%" B_PRIx32 "\n", (uint32)fOptions);
	kprintf("  send\n");
	kprintf("    window shift: %" B_PRIu8 "\n", fSendWindowShift);
	kprintf("    unacknowledged: %" B_PRIu32 "\n",
		fSendUnacknowledged.Number());
	kprintf("    next: %" B_PRIu32 "\n", fSendNext.Number());
	kprintf("    max: %" B_PRIu32 "\n", fSendMax.Number());
	kprintf("    urgent offset: %" B_PRIu32 "\n", fSendUrgentOffset.Number());
	kprintf("    window: %" B_PRIu32 "\n", fSendWindow);
	kprintf("    max window: %" B_PRIu32 "\n", fSendMaxWindow);
	kprintf("    max segment size: %" B_PRIu32 "\n", fSendMaxSegmentSize);
	kprintf("    queue: %" B_PRIuSIZE " / %" B_PRIuSIZE "\n", fSendQueue.Used(),
		fSendQueue.Size());
#if DEBUG_TCP_BUFFER_QUEUE
	fSendQueue.Dump();
#endif
	kprintf("    last acknowledge sent: %" B_PRIu32 "\n",
		fLastAcknowledgeSent.Number());
	kprintf("    initial sequence: %" B_PRIu32 "\n",
		fInitialSendSequence.Number());
	kprintf("  receive\n");
	kprintf("    window shift: %" B_PRIu8 "\n", fReceiveWindowShift);
	kprintf("    next: %" B_PRIu32 "\n", fReceiveNext.Number());
	kprintf("    max advertised: %" B_PRIu32 "\n",
		fReceiveMaxAdvertised.Number());
	kprintf("    window: %" B_PRIu32 "\n", fReceiveWindow);
	kprintf("    max segment size: %" B_PRIu32 "\n", fReceiveMaxSegmentSize);
	kprintf("    queue: %" B_PRIuSIZE " / %" B_PRIuSIZE "\n",
		fReceiveQueue.Available(), fReceiveQueue.Size());
#if DEBUG_TCP_BUFFER_QUEUE
	fReceiveQueue.Dump();
#endif
	kprintf("    initial sequence: %" B_PRIu32 "\n",
		fInitialReceiveSequence.Number());
	kprintf("    duplicate acknowledge count: %" B_PRIu32 "\n",
		fDuplicateAcknowledgeCount);
	kprintf("  smoothed round trip time: %" B_PRId32 " (deviation %" B_PRId32 ")\n",
		fSmoothedRoundTripTime, fRoundTripVariation);
	kprintf("  retransmit timeout: %" B_PRId64 "\n", fRetransmitTimeout);
	kprintf("  retransmitting since: %" B_PRId64 " (user timeout %" B_PRId64
		")\n", fRetransmitStart, fUserTimeout);
	kprintf("  last receive: %" B_PRId64 ", keepalive %" B_PRId64 "/%" B_PRId64
		"/%" B_PRIu32 ", probes sent %" B_PRIu32 "\n", fLastReceiveTime,
		fKeepAliveIdle, fKeepAliveInterval, fKeepAliveCount, fKeepAliveProbes);
	kprintf("  congestion window: %" B_PRIu32 "\n", fCongestionWindow);
	kprintf("  slow start threshold: %" B_PRIu32 "\n", fSlowStartThreshold);
	kprintf("  waiting in the device: %" B_PRId32 " (limit raised %" B_PRIu8
		" times)\n", fSendAccount != NULL ? fSendAccount->bytes : 0,
		fDeviceLimitShift);
}

