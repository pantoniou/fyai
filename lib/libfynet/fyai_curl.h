/*
 * fyai_curl.h - run a curl transfer on the event loop
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_CURL_H
#define FYAI_CURL_H

#include <stdbool.h>

#include <curl/curl.h>

struct fyai_curl_transfer;
struct fyai_diag;
struct fyai_loop;

/*
 * The curl multi handle of a program on its event loop, with the connection
 * pool. The multi handle is made at the first transfer.
 */
struct fyai_curl_pump;

/* A pump on @loop that reports into @diag. Both outlive it. NULL: no memory. */
struct fyai_curl_pump *fyai_curl_pump_create(struct fyai_loop *loop,
					     struct fyai_diag *diag);
/*
 * Cancel the transfers and release the multi handle and its sources. A later
 * transfer makes a new one. NULL is permitted.
 */
void fyai_curl_pump_release(struct fyai_curl_pump *pump);
/*
 * In a forked child: forget the multi handle, which the parent owns. Nothing
 * is closed. NULL is permitted.
 */
void fyai_curl_pump_abandon(struct fyai_curl_pump *pump);
/* Release and free @pump. NULL is permitted. */
void fyai_curl_pump_destroy(struct fyai_curl_pump *pump);
/* Whether the pump has a multi handle. */
bool fyai_curl_pump_started(const struct fyai_curl_pump *pump);

typedef void (*fyai_curl_complete_fn)(struct fyai_curl_transfer *transfer,
				      void *userdata);

/*
 * Submit @easy to the curl multi handle of @pump. Completion is latched
 * before @complete is called. Completion is deferred through the event loop,
 * so @complete cannot run before this function returns. The caller owns @easy
 * and must keep it alive until the transfer is destroyed.
 */
struct fyai_curl_transfer *
fyai_curl_submit(struct fyai_curl_pump *pump, CURL *easy,
		 fyai_curl_complete_fn complete, void *userdata);

void fyai_curl_cancel(struct fyai_curl_transfer *transfer);
bool fyai_curl_done(const struct fyai_curl_transfer *transfer);
CURLcode fyai_curl_collect(const struct fyai_curl_transfer *transfer);
void fyai_curl_transfer_destroy(struct fyai_curl_transfer *transfer);

/* Return true when a later request can succeed without a configuration change. */
bool fyai_http_transient(CURLcode rc, long status);

/* True for an https URL, or an http URL to a loopback host, with no
 * userinfo and no control characters. */
bool fyai_http_url_safe(const char *url);

#endif
