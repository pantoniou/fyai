/*
 * fynet_peer.h - the far end of a connection, driven by the test
 *
 * A test holds a plain non-blocking descriptor as the peer of the code under
 * test, and runs the event loop between two reads of it.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYNET_PEER_H
#define FYNET_PEER_H

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "fyai_event.h"
#include "fyai_net.h"
#include "fyai_test.h"

/* The bound of every wait: it fails a test that cannot end. */
#define FYNET_WAIT_MS 10000

/* The bytes that a peer got, NUL terminated. */
struct fynet_got {
	char data[32768];
	size_t len;
	bool eof;
};

static inline void fynet_block_sigpipe(void)
{
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGPIPE);
	FYAI_TCHECK(!sigprocmask(SIG_BLOCK, &set, NULL));
}

/* A blocking socket connected to @bound, which is 127.0.0.1:PORT. */
static inline int fynet_peer_connect(const char *bound)
{
	struct sockaddr_in sa = { .sin_family = AF_INET };
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	FYAI_TCHECK(fd >= 0);
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = htons((unsigned short)atoi(strrchr(bound, ':') + 1));
	FYAI_TCHECK(!connect(fd, (struct sockaddr *)&sa, sizeof(sa)));
	return fd;
}

static inline void fynet_peer_send(int fd, const void *data, size_t n)
{
	const unsigned char *p = data;
	ssize_t put;

	while (n) {
		put = send(fd, p, n, MSG_NOSIGNAL);
		FYAI_TCHECK(put > 0);
		p += put;
		n -= (size_t)put;
	}
}

static inline void fynet_peer_text(int fd, const char *text)
{
	fynet_peer_send(fd, text, strlen(text));
}

/* Run @el one time and take what waits on @fd. */
static inline void fynet_peer_pump(struct fyai_event_loop *el, int fd,
				   struct fynet_got *got)
{
	ssize_t n;

	FYAI_TCHECK(fyai_event_loop_step(el, 5) >= 0);
	if (fd < 0 || got->eof || got->len >= sizeof(got->data) - 1)
		return;
	n = recv(fd, got->data + got->len, sizeof(got->data) - 1 - got->len,
		 MSG_DONTWAIT);
	if (n > 0) {
		got->len += (size_t)n;
		got->data[got->len] = '\0';
	} else if (!n || (errno != EAGAIN && errno != EWOULDBLOCK)) {
		got->eof = true;
	}
}

/* Pump until @cond holds, and fail the test when it never does. */
#define FYNET_PUMP_UNTIL(el, fd, got, cond)				\
	do {								\
		fyai_event_ms_t until_ = fyai_event_now_ms() +		\
					 FYNET_WAIT_MS;			\
		while (!(cond)) {					\
			FYAI_TCHECK(fyai_event_now_ms() < until_);	\
			fynet_peer_pump((el), (fd), (got));		\
		}							\
	} while (0)

#endif
