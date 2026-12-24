/*
 * Copyright 2006-2012 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef NETINET_TCP_H
#define NETINET_TCP_H


#include <endian.h>
#include <stdint.h>


struct tcphdr {
	uint16_t	th_sport;	/* source port */
	uint16_t	th_dport;	/* destination port */
	uint32_t	th_seq;
	uint32_t	th_ack;

#if BIG_ENDIAN
	uint8_t		th_off : 4;	/* data offset */
	uint8_t		th_x2 : 4;	/* unused */
#else
	uint8_t		th_x2 : 4;
	uint8_t		th_off : 4;
#endif
	uint8_t		th_flags;
	uint16_t	th_win;
	uint16_t	th_sum;
	uint16_t	th_urp;		/* end of urgent data offset */
} _PACKED;

#if 0
#define	TH_FIN	0x01
#define	TH_SYN	0x02
#define	TH_RST	0x04
#define	TH_PUSH	0x08
#define	TH_ACK	0x10
#define	TH_URG	0x20
#define	TH_ECE	0x40
#define	TH_CWR	0x80

#define	TCPOPT_EOL				0
#define	TCPOPT_NOP				1
#define	TCPOPT_MAXSEG			2
#define	TCPOPT_WINDOW			3
#define	TCPOPT_SACK_PERMITTED	4
#define	TCPOPT_SACK				5
#define	TCPOPT_TIMESTAMP		8
#define	TCPOPT_SIGNATURE		19

#define	MAX_TCPOPTLEN			40
	/* absolute maximum TCP options length */

#define	TCPOLEN_MAXSEG			4
#define	TCPOLEN_WINDOW			3
#define	TCPOLEN_SACK			8
#define	TCPOLEN_SACK_PERMITTED	2
#define	TCPOLEN_TIMESTAMP		10
#define	TCPOLEN_TSTAMP_APPA		(TCPOLEN_TIMESTAMP + 2)
	/* see RFC 1323, appendix A */
#define	TCPOLEN_SIGNATURE		18

#define TCPOPT_TSTAMP_HDR \
    (TCPOPT_NOP << 24 | TCPOPT_NOP << 16 | TCPOPT_TIMESTAMP << 8 | TCPOLEN_TIMESTAMP)

#define TCP_MSS					536
#define TCP_MAXWIN				65535
#define TCP_MAX_WINSHIFT		14

#endif

/* options that can be set using setsockopt() and level IPPROTO_TCP */

#define	TCP_NODELAY				0x01
	/* don't delay sending smaller packets */
#define	TCP_MAXSEG				0x02
	/* set maximum segment size */
#define TCP_NOPUSH				0x04
	/* int: hold back the last, incomplete segment until the option is cleared,
	   the socket shut down, or a second has passed */
#define TCP_NOOPT				0x08
	/* don't use any TCP options */
#define TCP_USER_TIMEOUT		0x12
	/* unsigned int: milliseconds transmitted data may stay unacknowledged
	   before the connection is dropped (0: system default) */
#define TCP_INFO				0x20
	/* struct tcp_info: the state of the connection (read only) */
#define TCP_NOTSENT_LOWAT		0x80
	/* int: only report the socket writable while there is less data than this
	   that hasn't been sent yet (0: no limit) */
#define TCP_KEEPIDLE			0x100
	/* int: seconds of idle time before keepalive probes are sent */
#define TCP_KEEPINTVL			0x200
	/* int: seconds between keepalive probes */
#define TCP_KEEPCNT				0x400
	/* int: unanswered keepalive probes before the connection is dropped */


/* The structure of TCP_INFO, as on Linux. Times are in microseconds, except for
   the tcpi_last_* ones (milliseconds). What isn't known is 0; new members will
   only be added at the end. */
struct tcp_info {
	uint8_t		tcpi_state;
		/* TCPI_STATE_* */
	uint8_t		tcpi_ca_state;
	uint8_t		tcpi_retransmits;
		/* timeouts since the last acknowledgement */
	uint8_t		tcpi_probes;
	uint8_t		tcpi_backoff;
	uint8_t		tcpi_options;
		/* TCPI_OPT_* */
	uint8_t		tcpi_snd_wscale : 4;
	uint8_t		tcpi_rcv_wscale : 4;

	uint32_t	tcpi_rto;
	uint32_t	tcpi_ato;
	uint32_t	tcpi_snd_mss;
	uint32_t	tcpi_rcv_mss;

	/* in segments */
	uint32_t	tcpi_unacked;
	uint32_t	tcpi_sacked;
	uint32_t	tcpi_lost;
	uint32_t	tcpi_retrans;
	uint32_t	tcpi_fackets;

	uint32_t	tcpi_last_data_sent;
	uint32_t	tcpi_last_ack_sent;
	uint32_t	tcpi_last_data_recv;
	uint32_t	tcpi_last_ack_recv;

	uint32_t	tcpi_pmtu;
	uint32_t	tcpi_rcv_ssthresh;
	uint32_t	tcpi_rtt;
	uint32_t	tcpi_rttvar;
	uint32_t	tcpi_snd_ssthresh;
	uint32_t	tcpi_snd_cwnd;
		/* in segments */
	uint32_t	tcpi_advmss;
	uint32_t	tcpi_reordering;

	uint32_t	tcpi_rcv_rtt;
	uint32_t	tcpi_rcv_space;

	uint32_t	tcpi_total_retrans;
};

#define TCPI_OPT_TIMESTAMPS		0x01
#define TCPI_OPT_SACK			0x02
#define TCPI_OPT_WSCALE			0x04

#define TCPI_STATE_ESTABLISHED	1
#define TCPI_STATE_SYN_SENT		2
#define TCPI_STATE_SYN_RECV		3
#define TCPI_STATE_FIN_WAIT1	4
#define TCPI_STATE_FIN_WAIT2	5
#define TCPI_STATE_TIME_WAIT	6
#define TCPI_STATE_CLOSE		7
#define TCPI_STATE_CLOSE_WAIT	8
#define TCPI_STATE_LAST_ACK		9
#define TCPI_STATE_LISTEN		10
#define TCPI_STATE_CLOSING		11

#endif	/* NETINET_TCP_H */
