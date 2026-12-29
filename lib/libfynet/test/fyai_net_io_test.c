/*
 * fyai_net_io_test.c - connections, addresses, TLS and the curl helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>

#include <openssl/err.h>
#include <openssl/x509v3.h>

#include "libfydiag.h"
#include "fyai_httputil.h"
#include "fyai_tls.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fynet_peer.h"
#include "fynet_test.h"

FYAI_TEST_ENTRY(netio, plain_read_write, netio_plain)
FYAI_TEST_ENTRY(netio, flags_and_peer_text, netio_flags)
FYAI_TEST_ENTRY(netio, listen_and_connect, netio_connect)
FYAI_TEST_ENTRY(netio, url_limits, netio_url_limits)
FYAI_TEST_ENTRY(tls, generate, tls_generate_files)
FYAI_TEST_ENTRY(tls, server_context, tls_server_context)
FYAI_TEST_ENTRY(tls, client_checks, tls_client_checks)
FYAI_TEST_ENTRY(httputil, headers_and_body, httputil_helpers)

int netio_plain(void)
{
	struct fyai_buf_queue q = { 0 };
	struct fyai_netio a, b;
	char buf[64], chunk[4096] = { 0 };
	size_t queued;
	int sv[2], i;
	ssize_t n;

	fynet_block_sigpipe();
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	fyai_netio_init(&a, sv[0]);
	fyai_netio_init(&b, sv[1]);
	/* With no TLS there is no handshake and nothing held back. */
	FYAI_TCHECK(fyai_netio_handshake(&a) == 1);
	FYAI_TCHECK(!fyai_netio_buffered(&a));
	FYAI_TCHECK(fyai_netio_send(&a, "abc", 3) == 3);
	FYAI_TCHECK(fyai_netio_recv(&b, buf, sizeof(buf)) == 3);
	FYAI_TCHECK(!memcmp(buf, "abc", 3));
	FYAI_TCHECK(!fyai_netio_send_all(&a, "defg", 4));
	FYAI_TCHECK(fyai_netio_recv(&b, buf, sizeof(buf)) == 4);

	FYAI_TCHECK(!fyai_netio_flush(&a, &q));
	FYAI_TCHECK(!fyai_buf_queue_append(&q, "queued", 6));
	FYAI_TCHECK(!fyai_netio_flush(&a, &q));
	FYAI_TCHECK(!fyai_buf_queue_len(&q));
	FYAI_TCHECK(fyai_netio_recv(&b, buf, sizeof(buf)) == 6);

	/* A full socket makes the queue wait, with the rest kept. */
	FYAI_TCHECK(!fyai_net_nonblock(sv[0]));
	for (i = 0; i < 1024; i++)
		FYAI_TCHECK(!fyai_buf_queue_append(&q, chunk, sizeof(chunk)));
	queued = fyai_buf_queue_len(&q);
	FYAI_TCHECK(!fyai_netio_flush(&a, &q));
	FYAI_TCHECK(fyai_buf_queue_len(&q) > 0 &&
		    fyai_buf_queue_len(&q) < queued);
	n = fyai_netio_send(&a, chunk, sizeof(chunk));
	FYAI_TCHECK(n < 0 && errno == EAGAIN);
	FYAI_TCHECK(fyai_netio_send_all(&a, chunk, sizeof(chunk)) < 0);

	/* The peer has left: the queue and the reader say so. */
	fyai_netio_close(&b);
	FYAI_TCHECK(b.fd == -1);
	FYAI_TCHECK(fyai_netio_flush(&a, &q) < 0);
	fyai_buf_queue_free(&q);
	fyai_netio_close(&a);
	fyai_netio_close(&a);

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	fyai_netio_init(&a, sv[0]);
	close(sv[1]);
	FYAI_TCHECK(!fyai_netio_recv(&a, buf, sizeof(buf)));
	fyai_netio_close(&a);
	return 0;
}

int netio_flags(void)
{
	struct sockaddr_in6 v6 = { .sin6_family = AF_INET6 };
	socklen_t len = sizeof(v6);
	char text[80];
	int p[2], l, c, s;

	FYAI_TCHECK(!pipe(p));
	FYAI_TCHECK(!fyai_net_cloexec(p[0]));
	FYAI_TCHECK(fcntl(p[0], F_GETFD) & FD_CLOEXEC);
	FYAI_TCHECK(!fyai_net_nonblock(p[0]));
	FYAI_TCHECK(fcntl(p[0], F_GETFL) & O_NONBLOCK);
	/* Nothing to set on a pipe; it must not fail or change the flags. */
	fyai_net_nosigpipe(p[0]);
	/* Not a socket: no address. */
	fyai_net_peer_text(p[0], text, sizeof(text));
	FYAI_TCHECK(!strcmp(text, "?:?"));
	close(p[0]);
	close(p[1]);
	FYAI_TCHECK(fyai_net_cloexec(p[0]) < 0);
	FYAI_TCHECK(fyai_net_nonblock(p[0]) < 0);

	l = socket(AF_INET6, SOCK_STREAM, 0);
	v6.sin6_addr = in6addr_loopback;
	if (l < 0 || bind(l, (struct sockaddr *)&v6, sizeof(v6))) {
		if (l >= 0)
			close(l);
		return FYAI_TEST_SKIP;
	}
	FYAI_TCHECK(!listen(l, 1));
	FYAI_TCHECK(!getsockname(l, (struct sockaddr *)&v6, &len));
	c = socket(AF_INET6, SOCK_STREAM, 0);
	FYAI_TCHECK(c >= 0 && !connect(c, (struct sockaddr *)&v6, sizeof(v6)));
	s = accept(l, NULL, NULL);
	FYAI_TCHECK(s >= 0);
	fyai_net_peer_text(c, text, sizeof(text));
	FYAI_TCHECK(!strncmp(text, "[::1]:", 6));
	FYAI_TCHECK(atoi(text + 6) == ntohs(v6.sin6_port));
	close(s);
	close(c);
	close(l);
	return 0;
}

int netio_connect(void)
{
	const char *const bad[] = {
		"127.0.0.1", "[::1]", "[::1", "localhost:0", "127.0.0.1:x",
		"192.0.2.1:0",	/* not an address of this host */
	};
	struct fynet_test ft;
	char bound[64], other[64], *port;
	int l, c, s, v6;
	size_t i;

	fynet_test_setup(&ft);
	for (i = 0; i < sizeof(bad) / sizeof(*bad); i++)
		FYAI_TCHECK(fyai_net_listen(ft.diag, bad[i], other,
					    sizeof(other)) < 0);
	v6 = fyai_net_listen(ft.diag, "[::1]:0", other, sizeof(other));
	if (v6 >= 0) {
		FYAI_TCHECK(!strncmp(other, "[::1]:", 6));
		close(v6);
	}

	l = fyai_net_listen(ft.diag, "127.0.0.1:0", bound, sizeof(bound));
	FYAI_TCHECK(l >= 0);
	FYAI_TCHECK(fcntl(l, F_GETFL) & O_NONBLOCK);
	FYAI_TCHECK(fcntl(l, F_GETFD) & FD_CLOEXEC);
	/* The address is taken. */
	FYAI_TCHECK(fyai_net_listen(ft.diag, bound, other, sizeof(other)) < 0);
	port = strrchr(bound, ':') + 1;

	c = fyai_net_connect(ft.diag, "127.0.0.1", port);
	FYAI_TCHECK(c >= 0 && !(fcntl(c, F_GETFL) & O_NONBLOCK));
	close(c);
	s = accept(l, NULL, NULL);
	if (s >= 0)
		close(s);

	c = fyai_net_connect_start(ft.diag, "127.0.0.1", port);
	FYAI_TCHECK(c >= 0);
	FYAI_TCHECK(fcntl(c, F_GETFL) & O_NONBLOCK);
	FYAI_TCHECK(fcntl(c, F_GETFD) & FD_CLOEXEC);
	FYAI_TCHECK(!fyai_net_connect_finish(ft.diag, c, "127.0.0.1", port));
	close(c);
	FYAI_TCHECK(fyai_net_connect_finish(ft.diag, c, "127.0.0.1",
					    port) < 0);

	close(l);
	FYAI_TCHECK(fyai_net_connect(ft.diag, "127.0.0.1", port) < 0);
	/* A service that does not exist is not resolved. */
	FYAI_TCHECK(fyai_net_connect(ft.diag, "127.0.0.1", "no-such-port") < 0);
	FYAI_TCHECK(fyai_net_connect_start(ft.diag, "127.0.0.1",
					   "no-such-port") < 0);
	fyai_diag_reset(ft.diag);
	fynet_test_teardown(&ft);
	return 0;
}

int netio_url_limits(void)
{
	struct fyai_net_url u;
	struct fynet_test ft;
	char url[600], host[300];

	fynet_test_setup(&ft);
	memset(host, 'a', sizeof(host) - 1);
	host[sizeof(host) - 1] = '\0';
	snprintf(url, sizeof(url), "http://%s/", host);
	FYAI_TCHECK(fyai_net_url_parse(ft.diag, url, &u) < 0);
	host[255] = '\0';
	snprintf(url, sizeof(url), "http://%s:65535/", host);
	FYAI_TCHECK(!fyai_net_url_parse(ft.diag, url, &u));
	FYAI_TCHECK(strlen(u.host) == 255 && !strcmp(u.port, "65535"));
	FYAI_TCHECK(strlen(u.authority) == 261);
	FYAI_TCHECK(fyai_net_url_parse(ft.diag, "http://h:99999/", &u) < 0);
	fyai_diag_reset(ft.diag);
	fynet_test_teardown(&ft);
	return 0;
}

static void write_text(const char *path, const char *text, mode_t mode)
{
	FILE *f = fopen(path, "w");

	FYAI_TCHECK(f);
	FYAI_TCHECK(fputs(text, f) >= 0);
	FYAI_TCHECK(!fclose(f));
	FYAI_TCHECK(!chmod(path, mode));
}

/* A path in a new scratch directory, removed with it. */
static void scratch_path(char *path, size_t size, const char *dir,
			 const char *name)
{
	snprintf(path, size, "%s/%s", dir, name);
	FYAI_TCHECK(!fyai_test_scratch_add(path));
}

int tls_generate_files(void)
{
	const char *const names[] = {
		"example.test", "", "192.0.2.7", "2001:db8::1", NULL
	};
	const char *const bad[] = { "a b", NULL };
	char path[512], again[512], fp[FYAI_TLS_FP_SIZE], fp2[FYAI_TLS_FP_SIZE];
	char longname[400];
	const char *too_long[] = { longname, NULL };
	struct fynet_test ft;
	const char *dir;
	struct stat st;
	X509 *cert;
	FILE *f;

	fynet_test_setup(&ft);
	dir = fyai_test_scratch_dir("tlsgen");
	scratch_path(path, sizeof(path), dir, "a.pem");
	scratch_path(again, sizeof(again), dir, "b.pem");

	FYAI_TCHECK(!fyai_tls_generate(ft.diag, path, names));
	FYAI_TCHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600);
	f = fopen(path, "r");
	FYAI_TCHECK(f);
	cert = PEM_read_X509(f, NULL, NULL, NULL);
	fclose(f);
	FYAI_TCHECK(cert);
	FYAI_TCHECK(X509_check_host(cert, "localhost", 0, 0, NULL) == 1);
	FYAI_TCHECK(X509_check_host(cert, "example.test", 0, 0, NULL) == 1);
	FYAI_TCHECK(X509_check_host(cert, "other.test", 0, 0, NULL) == 0);
	FYAI_TCHECK(X509_check_ip_asc(cert, "127.0.0.1", 0) == 1);
	FYAI_TCHECK(X509_check_ip_asc(cert, "::1", 0) == 1);
	FYAI_TCHECK(X509_check_ip_asc(cert, "192.0.2.7", 0) == 1);
	FYAI_TCHECK(X509_check_ip_asc(cert, "2001:db8::1", 0) == 1);
	X509_free(cert);

	/* Each key is new; the fingerprint is of the key. */
	FYAI_TCHECK(!fyai_tls_generate(ft.diag, again, NULL));
	FYAI_TCHECK(!fyai_tls_file_fingerprint(ft.diag, path, fp));
	FYAI_TCHECK(!fyai_tls_file_fingerprint(ft.diag, again, fp2));
	FYAI_TCHECK(!strncmp(fp, "sha256:", 7) && strlen(fp) == 71);
	FYAI_TCHECK(strcmp(fp, fp2));

	FYAI_TCHECK(fyai_tls_generate(ft.diag, path, bad) < 0);
	memset(longname, 'a', sizeof(longname) - 1);
	longname[sizeof(longname) - 1] = '\0';
	FYAI_TCHECK(fyai_tls_generate(ft.diag, path, too_long) < 0);
	FYAI_TCHECK(fyai_tls_generate(ft.diag, "/nonexistent/x.pem", NULL) < 0);
	/* A failure leaves the old file as it was. */
	FYAI_TCHECK(!fyai_tls_file_fingerprint(ft.diag, path, fp2));
	FYAI_TCHECK(!strcmp(fp, fp2));

	FYAI_TCHECK(fyai_tls_file_fingerprint(ft.diag, "/nonexistent", fp) < 0);
	write_text(again, "not a certificate\n", 0600);
	FYAI_TCHECK(fyai_tls_file_fingerprint(ft.diag, again, fp) < 0);
	fyai_diag_reset(ft.diag);
	fynet_test_teardown(&ft);
	return 0;
}

int tls_server_context(void)
{
	char path[512], junk[512], fp[FYAI_TLS_FP_SIZE], fp2[FYAI_TLS_FP_SIZE];
	struct fynet_test ft;
	const char *dir;
	struct stat st;
	SSL_CTX *tls;

	fynet_test_setup(&ft);
	dir = fyai_test_scratch_dir("tlsctx");
	scratch_path(path, sizeof(path), dir, "key.pem");
	scratch_path(junk, sizeof(junk), dir, "junk.pem");

	/* A missing file is made, and then taken as it is. */
	tls = fyai_tls_server_ctx(ft.diag, NULL, NULL, path, NULL, fp);
	FYAI_TCHECK(tls);
	SSL_CTX_free(tls);
	FYAI_TCHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600);
	tls = fyai_tls_server_ctx(ft.diag, NULL, NULL, path, NULL, fp2);
	FYAI_TCHECK(tls && !strcmp(fp, fp2));
	SSL_CTX_free(tls);
	tls = fyai_tls_server_ctx(ft.diag, path, path, NULL, NULL, fp2);
	FYAI_TCHECK(tls && !strcmp(fp, fp2));
	SSL_CTX_free(tls);

	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, path, NULL, NULL, NULL, fp2));
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, NULL, path, NULL, NULL, fp2));
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, NULL, NULL, NULL, NULL, fp2));
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, NULL, NULL,
					 "/nonexistent/k.pem", NULL, fp2));
	write_text(junk, "junk\n", 0600);
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, junk, junk, NULL, NULL, fp2));
	/* Others may not read the key. */
	FYAI_TCHECK(!chmod(path, 0640));
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, path, path, NULL, NULL, fp2));
	FYAI_TCHECK(!fyai_tls_server_ctx(ft.diag, NULL, NULL, path, NULL, fp2));
	fyai_diag_reset(ft.diag);
	fynet_test_teardown(&ft);
	return 0;
}

struct tls_peer {
	int fd;
	SSL_CTX *tls;
};

/* Accept one handshake, send a greeting and wait for the client to end. */
static void *tls_peer_main(void *data)
{
	struct tls_peer *p = data;
	struct fyai_netio io;
	char byte;

	fyai_netio_init(&io, p->fd);
	FYAI_TCHECK(!fyai_netio_tls_accept(&io, p->tls));
	if (!fyai_netio_send_all(&io, "hi", 2))
		(void)fyai_netio_recv(&io, &byte, 1);
	fyai_netio_close(&io);
	return NULL;
}

/*
 * One connection with fyai_tls_connect(). Returns what it returned, and checks
 * the data of a connection that was made.
 */
static int tls_try(struct fynet_test *ft, SSL_CTX *server, const char *host,
		   const char *pin, const char *ca_file)
{
	struct tls_peer peer = { .tls = server };
	struct fyai_netio io;
	pthread_t thread;
	SSL *ssl = NULL;
	char buf[2];
	int sv[2], rc;

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
	peer.fd = sv[1];
	FYAI_TCHECK(!pthread_create(&thread, NULL, tls_peer_main, &peer));
	rc = fyai_tls_connect(ft->diag, sv[0], host, pin, ca_file, &ssl);
	fyai_netio_init(&io, sv[0]);
	if (!rc) {
		FYAI_TCHECK(ssl);
		fyai_netio_tls_adopt(&io, ssl);
		FYAI_TCHECK(io.handshaken);
		FYAI_TCHECK(fyai_netio_handshake(&io) == 1);
		FYAI_TCHECK(fyai_netio_recv(&io, buf, 1) == 1);
		/* The rest of the record waits inside TLS. */
		FYAI_TCHECK(fyai_netio_buffered(&io));
		FYAI_TCHECK(fyai_netio_recv(&io, buf + 1, 1) == 1);
		FYAI_TCHECK(!memcmp(buf, "hi", 2));
		FYAI_TCHECK(!fyai_netio_buffered(&io));
	} else {
		FYAI_TCHECK(!ssl);
	}
	fyai_netio_close(&io);
	FYAI_TCHECK(!pthread_join(thread, NULL));
	return rc;
}

int tls_client_checks(void)
{
	char path[512], fp[FYAI_TLS_FP_SIZE], colon[128], wrong[FYAI_TLS_FP_SIZE];
	struct fynet_test ft;
	const char *dir;
	SSL_CTX *tls;
	size_t i, n;
	SSL *ssl;

	fynet_block_sigpipe();
	fynet_test_setup(&ft);
	dir = fyai_test_scratch_dir("tlscli");
	scratch_path(path, sizeof(path), dir, "key.pem");
	tls = fyai_tls_server_ctx(ft.diag, NULL, NULL, path, NULL, fp);
	FYAI_TCHECK(tls);

	FYAI_TCHECK(!tls_try(&ft, tls, "localhost", fp, NULL));
	/* A pin in capitals, with colons and without its prefix. */
	for (i = 7, n = 0; fp[i]; i++) {
		colon[n++] = (char)toupper((unsigned char)fp[i]);
		if (i % 2 == 0 && fp[i + 1])
			colon[n++] = ':';
	}
	colon[n] = '\0';
	FYAI_TCHECK(!tls_try(&ft, tls, "localhost", colon, NULL));
	/* The pin is the whole check: no name need match. */
	FYAI_TCHECK(!tls_try(&ft, tls, "other.test", fp, NULL));

	snprintf(wrong, sizeof(wrong), "%s", fp);
	wrong[10] = wrong[10] == '0' ? '1' : '0';
	FYAI_TCHECK(tls_try(&ft, tls, "localhost", wrong, NULL) < 0);

	/* The certificate as its own root, for the names that it holds. */
	FYAI_TCHECK(!tls_try(&ft, tls, "localhost", NULL, path));
	FYAI_TCHECK(!tls_try(&ft, tls, "127.0.0.1", NULL, path));
	FYAI_TCHECK(tls_try(&ft, tls, "other.test", NULL, path) < 0);
	FYAI_TCHECK(tls_try(&ft, tls, "192.0.2.9", NULL, path) < 0);
	/* The system roots do not know it. */
	FYAI_TCHECK(tls_try(&ft, tls, "localhost", NULL, NULL) < 0);
	FYAI_TCHECK(tls_try(&ft, tls, "localhost", NULL, "") < 0);
	fyai_diag_reset(ft.diag);

	/* Refused before anything is sent. */
	FYAI_TCHECK(!fyai_tls_client_new(ft.diag, "localhost", "sha256:12",
					 NULL, NULL));
	FYAI_TCHECK(!fyai_tls_client_new(ft.diag, "localhost", "zz", NULL, NULL));
	FYAI_TCHECK(!fyai_tls_client_new(ft.diag, "localhost", NULL,
					 "/nonexistent", NULL));
	FYAI_TCHECK(!fyai_tls_client_verify(ft.diag, NULL, "localhost", NULL));
	FYAI_TCHECK(fyai_tls_client_verify(ft.diag, NULL, "localhost",
					   "zz") < 0);
	{
		ssl = fyai_tls_client_new(ft.diag, "localhost", fp, NULL,
						 NULL);

		/* No handshake was run: there is no certificate to check. */
		FYAI_TCHECK(ssl);
		FYAI_TCHECK(fyai_tls_client_verify(ft.diag, ssl, "localhost",
						   fp) < 0);
		fyai_tls_client_error(ft.diag, ssl, "localhost", fp);
		SSL_free(ssl);
	}
	SSL_CTX_free(tls);
	fyai_diag_reset(ft.diag);
	fynet_test_teardown(&ft);
	return 0;
}

int httputil_helpers(void)
{
	struct curl_slist *list = NULL;
	struct fyai_buf buf = { 0 };
	char ab[] = "abcd", *header;

	FYAI_TCHECK(!fynet_write_response(ab, 1, 0, &buf));
	FYAI_TCHECK(!buf.len);
	FYAI_TCHECK(fynet_write_response(ab, 2, 2, &buf) == 4);
	FYAI_TCHECK(fynet_write_response(ab, 1, 2, &buf) == 2);
	FYAI_TCHECK(buf.len == 6 && !strcmp(buf.data, "abcdab"));
	fyai_buf_free(&buf);

	/* A document has a bound, to the last byte. */
	header = calloc(1, FYNET_DOCUMENT_MAX);
	FYAI_TCHECK(header);
	FYAI_TCHECK(fynet_write_document(header, 1, FYNET_DOCUMENT_MAX - 1,
					 &buf) == FYNET_DOCUMENT_MAX - 1);
	FYAI_TCHECK(!fynet_write_document(header, 1, 2, &buf));
	FYAI_TCHECK(fynet_write_document(header, 1, 1, &buf) == 1);
	FYAI_TCHECK(!fynet_write_document(header, 1, 1, &buf));
	FYAI_TCHECK(!fynet_write_document(header, 2, SIZE_MAX / 2 + 1, &buf));
	free(header);
	fyai_buf_free(&buf);

	FYAI_TCHECK(!fynet_make_header("Authorization: Bearer ", NULL));
	header = fynet_make_header("Authorization: Bearer ", "tok");
	FYAI_TCHECK(header && !strcmp(header, "Authorization: Bearer tok"));
	FYAI_TCHECK(!fynet_append_header(&list, header));
	FYAI_TCHECK(!fynet_append_header(&list, "X-Two: 2"));
	FYAI_TCHECK(!strcmp(list->data, "Authorization: Bearer tok"));
	FYAI_TCHECK(!strcmp(list->next->data, "X-Two: 2") && !list->next->next);
	curl_slist_free_all(list);
	free(header);
	return 0;
}
