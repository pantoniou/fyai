/* SPDX-License-Identifier: MIT */
/*
 * The registry, the merge of grants, the frames and the control channel: what
 * the other transport tests leave out.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transport.h"
#include "fyai_transport_ctl.h"
#include "fyai_transport_msg.h"
#include "fyai_transport_sock.h"

FYAI_TEST_ENTRY(transport_core, registry_reports, core_registry_reports)
FYAI_TEST_ENTRY(transport_core, grant_merge, core_grant_merge)
FYAI_TEST_ENTRY(transport_core, grant_argument_checks, core_grant_arguments)
FYAI_TEST_ENTRY(transport_core, frames_and_verdicts, core_frames_and_verdicts)
FYAI_TEST_ENTRY(transport_core, oversize_message, core_oversize_message)
FYAI_TEST_ENTRY(transport_core, request_codec, core_request_codec)
FYAI_TEST_ENTRY(transport_core, response_codec, core_response_codec)
FYAI_TEST_ENTRY(transport_core, control_replies_and_errors, core_control)
FYAI_TEST_ENTRY(transport_core, control_profiles, core_control_profiles)
FYAI_TEST_ENTRY(transport_core, control_empty_with_fd, core_control_empty_fd)

/* A child that only waits: a second process to register. */
static pid_t idle_child(void)
{
	pid_t pid = fork();

	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		pause();
		_exit(0);
	}
	return pid;
}

static void idle_end(pid_t pid)
{
	kill(pid, SIGKILL);
	FYAI_TCHECK(waitpid(pid, NULL, 0) == pid);
}

static int open_fds(void)
{
	int fd, n = 0;

	for (fd = 0; fd < 512; fd++)
		n += fcntl(fd, F_GETFD) >= 0;
	return n;
}

int core_registry_reports(void)
{
	struct fyai_transport_registry *reg;
	struct fyai_transport_allow allow[] = { { "a", NULL }, { "b", "m" } };
	struct fyai_transport_allow twice[] = { { "a", NULL }, { "a", NULL } };
	struct fyai_transport_allow empty_model[] = { { "a", "" } };
	struct fyai_transport_allow bad_name[] = { { "a b", NULL } };
	struct fyai_transport_ns_req ns = { .mask = 1u << FYAI_NS_COUNT };
	struct fyai_transport_exec *e;
	const char *model;
	uint64_t id, parent;
	pid_t pid, child;
	int sv[2], sv2[2];

	reg = fyai_transport_registry_create(FYAI_TL_B, NULL);
	FYAI_TCHECK(reg);
	FYAI_TCHECK(fyai_transport_registry_level(reg) == FYAI_TL_B);
	FYAI_TCHECK(!fyai_transport_registry_count(reg));
	FYAI_TCHECK(!fyai_transport_registry_exec_info(reg, 0, &id, &parent,
						       &pid));
	FYAI_TCHECK(!fyai_transport_socketpair(sv));
	FYAI_TCHECK(!fyai_transport_socketpair(sv2));
	FYAI_TCHECK(fcntl(sv[0], F_GETFD) & FD_CLOEXEC);
	FYAI_TCHECK(fcntl(sv[1], F_GETFD) & FD_CLOEXEC);
	child = idle_child();

	/* Refusals leave the channel with the caller. */
	FYAI_TCHECK(fyai_transport_register(reg, 0, 0, getpid(), getuid(),
					    sv[1], allow, 2, NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, 0, getuid(), sv[1],
					    allow, 2, NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, getpid(), getuid(), -1,
					    allow, 2, NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					    sv[1], allow, 2, &ns) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					    sv[1], twice, 2, NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					    sv[1], empty_model, 1,
					    NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					    sv[1], bad_name, 1,
					    NULL) == -EINVAL);
	FYAI_TCHECK(fyai_transport_register_pidfd(reg, 1, 0, -1, getuid(),
						  sv[1], allow, 2,
						  NULL) == -EINVAL);
	FYAI_TCHECK(fcntl(sv[1], F_GETFD) >= 0);
	FYAI_TCHECK(!fyai_transport_registry_count(reg));

	FYAI_TCHECK(!fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					     sv[1], allow, 2, NULL));
	/* The id, the process and the channel each name one execution. */
	FYAI_TCHECK(fyai_transport_register(reg, 1, 0, child, getuid(), sv2[1],
					    NULL, 0, NULL) == -EEXIST);
	FYAI_TCHECK(fyai_transport_register(reg, 2, 0, getpid(), getuid(),
					    sv2[1], NULL, 0, NULL) == -EEXIST);
	FYAI_TCHECK(fyai_transport_register(reg, 2, 0, child, getuid(), sv[1],
					    NULL, 0, NULL) == -EEXIST);
	FYAI_TCHECK(!fyai_transport_register(reg, 2, 1, child, getuid(), sv2[1],
					     NULL, 0, NULL));

	FYAI_TCHECK(fyai_transport_registry_count(reg) == 2);
	/* The newest comes first. */
	FYAI_TCHECK(fyai_transport_registry_exec_info(reg, 0, &id, &parent,
						      &pid));
	FYAI_TCHECK(id == 2 && parent == 1 && pid == child);
	FYAI_TCHECK(fyai_transport_registry_exec_info(reg, 1, &id, &parent,
						      &pid));
	FYAI_TCHECK(id == 1 && parent == 0 && pid == getpid());
	FYAI_TCHECK(!fyai_transport_registry_exec_info(reg, 2, &id, &parent,
						       &pid));

	e = fyai_transport_find(reg, 1);
	FYAI_TCHECK(e && fyai_transport_find_channel(reg, sv[1]) == e);
	FYAI_TCHECK(fyai_transport_exec_id(e) == 1);
	FYAI_TCHECK(fyai_transport_exec_pid(e) == getpid());
	FYAI_TCHECK(!fyai_transport_find(reg, 3));
	FYAI_TCHECK(!fyai_transport_find_channel(reg, sv[0]));
	FYAI_TCHECK(fyai_transport_exec_allows(e, "b", &model));
	FYAI_TCHECK(model && !strcmp(model, "m"));
	FYAI_TCHECK(fyai_transport_exec_allows(e, "a", &model) && !model);
	FYAI_TCHECK(!fyai_transport_exec_allows(e, "c", &model) && !model);
	FYAI_TCHECK(!fyai_transport_exec_allows(e, NULL, &model));

	/* A refused grant leaves the old one; an empty one reaches nothing. */
	FYAI_TCHECK(fyai_transport_set_grant(reg, 1, twice, 2) == -EINVAL);
	FYAI_TCHECK(fyai_transport_exec_allows(e, "b", &model));
	FYAI_TCHECK(fyai_transport_set_grant(reg, 3, allow, 2) == -ENOENT);
	FYAI_TCHECK(!fyai_transport_set_grant(reg, 1, NULL, 0));
	FYAI_TCHECK(!fyai_transport_exec_allows(e, "a", &model));

	/* Retiring closes the channel. */
	FYAI_TCHECK(!fyai_transport_retire(reg, 1));
	FYAI_TCHECK(fcntl(sv[1], F_GETFD) < 0 && errno == EBADF);
	FYAI_TCHECK(fyai_transport_retire(reg, 1) == -ENOENT);
	FYAI_TCHECK(fyai_transport_registry_count(reg) == 1);
	idle_end(child);
	fyai_transport_registry_destroy(reg);
	FYAI_TCHECK(fcntl(sv2[1], F_GETFD) < 0);
	fyai_transport_registry_destroy(NULL);
	close(sv[0]);
	close(sv2[0]);
	return 0;
}

int core_grant_merge(void)
{
	struct fyai_transport_grant dst = { 0 }, src = { 0 };
	const struct fyai_transport_profile *p;
	struct fyai_transport_profile_spec prog = {
		.name = "cli", .program = "claude", .api_billing = true,
		.codex_limits = true, .model = "pm",
	};
	struct fyai_transport_profile_spec web = {
		.name = "web", .url = "http://lan.example/v1",
		.auth = FYAI_TA_HEADER, .header = "x-key",
		.credential = "env:K", .session_header = "x-sess",
		.plain_http = true, .tag = "t",
	};

	FYAI_TCHECK(!fyai_transport_grant_add(&dst, "keep", "https://k.example/",
					      NULL, NULL, FYAI_TA_NONE, NULL,
					      NULL));
	FYAI_TCHECK(!fyai_transport_grant_add(&dst, "web", "https://old.example/",
					      NULL, NULL, FYAI_TA_BEARER, NULL,
					      "env:OLD"));
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&src, &web));
	FYAI_TCHECK(!fyai_transport_grant_add_header(&src, "web", "X-V", "  a: b"));
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&src, &prog));

	FYAI_TCHECK(!fyai_transport_grant_merge(&dst, &src));
	/* The copy does not share the strings of the source. */
	fyai_transport_grant_clear(&src);
	FYAI_TCHECK(dst.count == 3);
	FYAI_TCHECK(fyai_transport_grant_find(&dst, "keep"));
	p = fyai_transport_grant_find(&dst, "web");
	FYAI_TCHECK(p && !strcmp(p->url, "http://lan.example/v1"));
	FYAI_TCHECK(p->auth == FYAI_TA_HEADER && !strcmp(p->header, "x-key"));
	FYAI_TCHECK(!strcmp(p->credential, "env:K") && !strcmp(p->tag, "t"));
	FYAI_TCHECK(p->plain_http && !strcmp(p->session_header, "x-sess"));
	FYAI_TCHECK(p->nheaders == 1 && !strcmp(p->headers[0], "X-V: a: b"));
	p = fyai_transport_grant_find(&dst, "cli");
	FYAI_TCHECK(p && !p->url && !strcmp(p->program, "claude"));
	FYAI_TCHECK(p->api_billing && p->codex_limits && !strcmp(p->model, "pm"));
	FYAI_TCHECK(!fyai_transport_grant_find(&dst, NULL));
	fyai_transport_grant_clear(&dst);
	FYAI_TCHECK(!dst.count && !dst.profiles);
	return 0;
}

int core_grant_arguments(void)
{
	struct fyai_transport_grant g = { 0 };
	struct fyai_transport_profile_spec s;
	const struct fyai_transport_profile_spec bad[] = {
		{ .name = "p", .program = "" },
		{ .name = "p", .program = "a\nb" },
		{ .name = "p", .program = "c", .url = "https://h/" },
		{ .name = "p", .program = "c", .auth = FYAI_TA_BEARER },
		{ .name = "p", .program = "c", .plain_http = true },
		{ .name = "p", .program = "c", .session_header = "x" },
		{ .name = "p", .url = "https://h/", .session_header = "a b" },
		{ .name = "p", .url = "https://h/",
		  .session_header = "Authorization" },
		{ .name = "p", .url = "https://h/", .auth = FYAI_TA_HEADER,
		  .header = "X-K", .credential = "env:K",
		  .session_header = "x-k" },
		{ .name = "p", .url = "https://h/", .auth = 7,
		  .credential = "env:K" },
		{ .name = "p", .url = "https://h/", .credential = "env:K" },
		{ .name = "p", .url = "https://h/", .auth = FYAI_TA_BEARER },
		{ .name = "p", .url = "https://h/", .auth = FYAI_TA_BEARER,
		  .header = "X", .credential = "env:K" },
		{ .name = "p", .url = "https://h/", .plain_http = true },
		{ .name = "p" },
	};
	size_t i;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		s = bad[i];
		FYAI_TCHECK(fyai_transport_grant_add_spec(&g, &s) == -EINVAL);
		FYAI_TCHECK(!g.count);
	}
	FYAI_TCHECK(!fyai_transport_grant_add(&g, "p", "https://h/", NULL, NULL,
					      FYAI_TA_NONE, NULL, NULL));
	FYAI_TCHECK(fyai_transport_grant_add(&g, "p", "https://i/", NULL, NULL,
					     FYAI_TA_NONE, NULL,
					     NULL) == -EEXIST);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "p", "Host",
						    "x") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "p", "content-length",
						    "1") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "p", "Bad Name",
						    "1") == -EINVAL);
	FYAI_TCHECK(fyai_transport_grant_add_header(&g, "p", "X",
						    NULL) == -EINVAL);
	FYAI_TCHECK(!g.profiles[0].nheaders);
	fyai_transport_grant_clear(&g);
	return 0;
}

/* Send a frame with a descriptor attached to it. */
static void send_with_fd(int sock, const struct fyai_transport_hdr *h, int fd)
{
	uint8_t buf[FYAI_TRANSPORT_HDR_SIZE];
	union {
		struct cmsghdr align;
		char raw[CMSG_SPACE(sizeof(int))];
	} ctl;
	struct iovec iov = { .iov_base = buf, .iov_len = sizeof(buf) };
	struct msghdr mh = {
		.msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = ctl.raw, .msg_controllen = sizeof(ctl.raw),
	};
	struct cmsghdr *c;

	fyai_transport_hdr_encode(buf, h);
	memset(&ctl, 0, sizeof(ctl));
	c = CMSG_FIRSTHDR(&mh);
	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &fd, sizeof(int));
	FYAI_TCHECK(sendmsg(sock, &mh, 0) == (ssize_t)sizeof(buf));
}

int core_frames_and_verdicts(void)
{
	struct fyai_transport_registry *reg;
	struct fyai_transport_hdr h = { .kind = FYAI_TK_CANCEL, .exec_id = 1,
					.request_id = 5 };
	struct fyai_transport_msg msg;
	const char *names[FYAI_TV_ERROR + 1];
	int sv[2], i, j, before;

	for (i = 0; i <= FYAI_TV_ERROR; i++) {
		names[i] = fyai_transport_verdict_str(i);
		FYAI_TCHECK(names[i] && strcmp(names[i], "unknown verdict"));
		for (j = 0; j < i; j++)
			FYAI_TCHECK(strcmp(names[i], names[j]));
	}
	FYAI_TCHECK(!strcmp(fyai_transport_verdict_str(99), "unknown verdict"));
	FYAI_TCHECK(!strcmp(fyai_transport_level_name(99), "unknown"));

	reg = fyai_transport_registry_create(FYAI_TL_B, NULL);
	FYAI_TCHECK(reg && !fyai_transport_socketpair(sv));
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) ==
		    FYAI_TV_UNKNOWN_CHANNEL);
	FYAI_TCHECK(!fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					     sv[1], NULL, 0, NULL));
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) == FYAI_TV_AGAIN);

	/* A descriptor that an agent passes is closed, never kept. */
	before = open_fds();
	send_with_fd(sv[0], &h, sv[0]);
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) == FYAI_TV_OK);
	FYAI_TCHECK(msg.hdr.kind == FYAI_TK_CANCEL && msg.hdr.request_id == 5);
	FYAI_TCHECK(!msg.len && fyai_transport_exec_id(msg.exec) == 1);
	FYAI_TCHECK(open_fds() == before);

	/* Only a request has fragments. */
	h.flags = FYAI_TF_MORE;
	FYAI_TCHECK(!fyai_transport_send_frame(sv[0], &h, NULL));
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) ==
		    FYAI_TV_BAD_FRAME);
	FYAI_TCHECK(!msg.exec);

	/* A frame shorter than a header. */
	FYAI_TCHECK(send(sv[0], "FYT1", 4, 0) == 4);
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) ==
		    FYAI_TV_BAD_FRAME);

	h.flags = 0;
	h.len = FYAI_TRANSPORT_MAX_PAYLOAD + 1;
	FYAI_TCHECK(fyai_transport_send_frame(sv[0], &h, "") == -EMSGSIZE);
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) == FYAI_TV_AGAIN);

	close(sv[0]);
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) == FYAI_TV_CLOSED);
	h.len = 0;
	FYAI_TCHECK(fyai_transport_send_frame(sv[0], &h, NULL) == -EBADF);
	FYAI_TCHECK(fyai_transport_send_message(sv[0], FYAI_TK_REQUEST, 1, 1,
						"x", 1) == -EBADF);
	fyai_transport_registry_destroy(reg);
	return 0;
}

int core_oversize_message(void)
{
	struct fyai_transport_registry *reg;
	struct fyai_transport_hdr h = { .kind = FYAI_TK_REQUEST, .exec_id = 1,
					.request_id = 1,
					.flags = FYAI_TF_MORE,
					.len = FYAI_TRANSPORT_MAX_PAYLOAD };
	struct fyai_transport_msg msg;
	enum fyai_transport_verdict v;
	uint8_t *chunk;
	size_t total = 0;
	int sv[2];

	chunk = calloc(1, FYAI_TRANSPORT_MAX_PAYLOAD);
	reg = fyai_transport_registry_create(FYAI_TL_B, NULL);
	FYAI_TCHECK(chunk && reg && !fyai_transport_socketpair(sv));
	FYAI_TCHECK(!fyai_transport_register(reg, 1, 0, getpid(), getuid(),
					     sv[1], NULL, 0, NULL));
	for (;;) {
		FYAI_TCHECK(!fyai_transport_send_frame(sv[0], &h, chunk));
		v = fyai_transport_recv(reg, sv[1], &msg);
		if (v != FYAI_TV_MORE)
			break;
		total += h.len;
		h.seq++;
		FYAI_TCHECK(total <= FYAI_TRANSPORT_MAX_MESSAGE);
	}
	FYAI_TCHECK(v == FYAI_TV_TOO_LARGE);
	FYAI_TCHECK(total + h.len > FYAI_TRANSPORT_MAX_MESSAGE);

	/* The channel starts over with the next message. */
	h.seq = 0;
	h.flags = 0;
	h.len = 3;
	FYAI_TCHECK(!fyai_transport_send_frame(sv[0], &h, "abc"));
	FYAI_TCHECK(fyai_transport_recv(reg, sv[1], &msg) == FYAI_TV_OK);
	FYAI_TCHECK(msg.len == 3 && !memcmp(msg.payload, "abc", 3));
	fyai_transport_registry_destroy(reg);
	close(sv[0]);
	free(chunk);
	return 0;
}

static int parse_header(struct fy_generic_builder *gb, const char *json,
			struct fyai_transport_request *rq, const char **why)
{
	size_t n = strlen(json), i;
	uint8_t buf[8192];

	FYAI_TCHECK(n + 4 <= sizeof(buf));
	for (i = 0; i < 4; i++)
		buf[i] = (n >> (8 * i)) & 0xff;
	memcpy(buf + 4, json, n);
	*why = NULL;
	return fyai_transport_request_parse(gb, buf, n + 4, rq, why);
}

int core_request_codec(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	static const char id[] = "0123456789abcdef0123456789abcdef";
	const struct {
		const char *json, *why;
	} bad[] = {
		{ "[1]", "not a JSON mapping" },
		{ "nonsense{", "not a JSON mapping" },
		{ "{}", "names no profile" },
		{ "{\"profile\":\"\"}", "not a name" },
		{ "{\"profile\":3}", "not a name" },
		{ "{\"profile\":\"p\",\"timeout_ms\":-1}", "out of range" },
		{ "{\"profile\":\"p\",\"timeout_ms\":\"1\"}", "out of range" },
		{ "{\"profile\":\"p\",\"timeout_ms\":86400001}", "out of range" },
		{ "{\"profile\":\"p\",\"conversation_id\":\"x\"}", "invalid" },
		{ "{\"profile\":\"p\",\"method\":\"PUT\"}", "not allowed" },
		{ "{\"profile\":\"p\",\"accept\":\"text/html\"}", "not allowed" },
		{ "{\"profile\":\"p\",\"content_type\":\"a/b\"}", "not allowed" },
		{ "{\"profile\":\"p\",\"method\":1}", "not allowed" },
		{ "{\"profile\":\"p\",\"url\":\"http://x\"}", "not allowed" },
		{ "{\"profile\":\"p\",\"headers\":{}}", "not allowed" },
	};
	struct fyai_transport_request rq = {
		.profile = "p", .method = "GET", .accept = "application/json",
		.content_type = "application/x-www-form-urlencoded",
		.conversation_id = id, .timeout_ms = 1234,
		.body = (const uint8_t *)"body", .body_len = 4,
	}, out;
	struct fyai_transport_request no;
	const char *why = NULL;
	uint8_t *p = NULL;
	char *big;
	size_t len = 0, i;

	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_request_encode(gb, &rq, &p, &len));
	FYAI_TCHECK(!fyai_transport_request_parse(gb, p, len, &out, &why));
	FYAI_TCHECK(!strcmp(out.profile, "p") && !strcmp(out.method, "GET"));
	FYAI_TCHECK(!strcmp(out.accept, "application/json"));
	FYAI_TCHECK(!strcmp(out.content_type, rq.content_type));
	FYAI_TCHECK(!strcmp(out.conversation_id, id) && out.timeout_ms == 1234);
	FYAI_TCHECK(out.body_len == 4 && !memcmp(out.body, "body", 4));
	free(p);

	/* What the parser would refuse is not encoded. */
	no = (struct fyai_transport_request){ .profile = "" };
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	no.profile = NULL;
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	no = rq;
	no.timeout_ms = -1;
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	no = rq;
	no.method = "DELETE";
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	no = rq;
	no.conversation_id = "short";
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	big = malloc(FYAI_TRANSPORT_MAX_REQ_HEADER + 1);
	FYAI_TCHECK(big);
	memset(big, 'a', FYAI_TRANSPORT_MAX_REQ_HEADER);
	big[FYAI_TRANSPORT_MAX_REQ_HEADER] = '\0';
	no = (struct fyai_transport_request){ .profile = big };
	FYAI_TCHECK(fyai_transport_request_encode(gb, &no, &p, &len) == -EINVAL);
	free(big);

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		FYAI_TCHECK(parse_header(gb, bad[i].json, &out, &why) == -EPROTO);
		FYAI_TCHECK(why && strstr(why, bad[i].why));
	}
	FYAI_TCHECK(!parse_header(gb, "{\"profile\":\"p\"}", &out, &why));
	FYAI_TCHECK(!strcmp(out.method, "POST") && !out.body_len &&
		    !out.timeout_ms);
	/* The length prefix cannot reach past the datagram. */
	FYAI_TCHECK(fyai_transport_request_parse(gb, (const uint8_t *)"ab", 2,
						 &out, &why) == -EPROTO);
	FYAI_TCHECK(fyai_transport_request_parse(gb,
			(const uint8_t *)"\x05\0\0\0{}", 6, &out,
			&why) == -EPROTO);
	fy_generic_builder_destroy(gb);
	return 0;
}

int core_response_codec(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	struct fyai_transport_response rs = { .status = 204,
					      .retry_after_s = -1 };
	struct fyai_transport_response out;
	struct fyai_transport_error er = { .code = 28, .transient = true }, eo;
	struct fyai_transport_ratelimit rl = { 0 };
	const char *json;
	char line[256];
	int i;

	FYAI_TCHECK(gb);
	json = fyai_transport_response_encode(gb, &rs);
	FYAI_TCHECK(json);
	FYAI_TCHECK(!fyai_transport_response_parse(gb, (const uint8_t *)json,
						   strlen(json), &out));
	FYAI_TCHECK(out.status == 204 && out.retry_after_s == -1);
	FYAI_TCHECK(!out.content_type && !out.tag && !out.model &&
		    !out.rate_limit.count);
	json = "{\"status\":0}";
	FYAI_TCHECK(fyai_transport_response_parse(gb, (const uint8_t *)json,
						  strlen(json), &out) == -EPROTO);
	json = "[200]";
	FYAI_TCHECK(fyai_transport_response_parse(gb, (const uint8_t *)json,
						  strlen(json), &out) == -EPROTO);
	/* A limit that is not a string is left out. */
	json = "{\"status\":200,\"rate_limit\":{\"a\":1,\"b\":\"2\"}}";
	FYAI_TCHECK(!fyai_transport_response_parse(gb, (const uint8_t *)json,
						   strlen(json), &out));
	FYAI_TCHECK(out.rate_limit.count == 1 &&
		    !strcmp(out.rate_limit.item[0].name, "b"));

	json = fyai_transport_error_encode(gb, &er);
	FYAI_TCHECK(json);
	FYAI_TCHECK(!fyai_transport_error_parse(gb, (const uint8_t *)json,
						strlen(json), &eo));
	FYAI_TCHECK(eo.code == 28 && eo.transient && !strcmp(eo.message, ""));
	FYAI_TCHECK(fyai_transport_error_parse(gb, (const uint8_t *)"7", 1,
					       &eo) == -EPROTO);

	FYAI_TCHECK(fyai_transport_ratelimit_header("RateLimit-Reset", 15));
	FYAI_TCHECK(!fyai_transport_ratelimit_header("ratelimit-", 10));
	FYAI_TCHECK(!fyai_transport_ratelimit_header("retry-after", 11));
	FYAI_TCHECK(!fyai_transport_ratelimit_add(&rl, "ratelimit-x 1", 13));
	strcpy(line, "ratelimit-");
	memset(line + 10, 'n', FYAI_TRANSPORT_RL_NAME);
	strcpy(line + 10 + FYAI_TRANSPORT_RL_NAME, ":1");
	FYAI_TCHECK(!fyai_transport_ratelimit_add(&rl, line, strlen(line)));
	strcpy(line, "ratelimit-v:");
	memset(line + 12, '1', FYAI_TRANSPORT_RL_VALUE);
	line[12 + FYAI_TRANSPORT_RL_VALUE] = '\0';
	FYAI_TCHECK(!fyai_transport_ratelimit_add(&rl, line, strlen(line)));
	FYAI_TCHECK(!rl.count);
	for (i = 0; i < FYAI_TRANSPORT_RL_MAX; i++)
		FYAI_TCHECK(fyai_transport_ratelimit_add(&rl,
				"RateLimit-A: \t v \t\r\n", 20));
	FYAI_TCHECK(!fyai_transport_ratelimit_add(&rl, "ratelimit-b:1", 13));
	FYAI_TCHECK(rl.count == FYAI_TRANSPORT_RL_MAX);
	FYAI_TCHECK(!strcmp(rl.item[0].name, "ratelimit-a") &&
		    !strcmp(rl.item[0].value, "v"));
	fy_generic_builder_destroy(gb);
	return 0;
}

int core_control(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	fy_generic doc, ok, err;
	struct fyai_transport_allow out[2];
	struct fyai_transport_allow in[] = { { "a", NULL }, { "b", "m" } };
	char *big;
	size_t count = 9;
	int sv[2], fd = -1;

	FYAI_TCHECK(gb && !fyai_transport_socketpair(sv));
	ok = fyai_ctl_reply_ok(gb, 41);
	err = fyai_ctl_reply_error(gb, 42, "why not");
	FYAI_TCHECK(!fyai_ctl_send(sv[0], ok, -1, 0));
	FYAI_TCHECK(!fyai_ctl_send(sv[0], err, -1, 0));
	FYAI_TCHECK(!fyai_ctl_recv(sv[1], gb, &doc, &fd) && fd == -1);
	FYAI_TCHECK(fy_equal(fy_get(doc, "op"), "ok") &&
		    fy_get(doc, "seq", 0LL) == 41);
	FYAI_TCHECK(!fyai_ctl_recv(sv[1], gb, &doc, NULL));
	FYAI_TCHECK(fy_equal(fy_get(doc, "op"), "error") &&
		    fy_get(doc, "seq", 0LL) == 42 &&
		    fy_equal(fy_get(doc, "message"), "why not"));

	FYAI_TCHECK(fyai_ctl_recv(sv[1], gb, &doc, NULL) == -EAGAIN);
	FYAI_TCHECK(fyai_ctl_recv(-1, gb, &doc, NULL) == -EBADF);
	FYAI_TCHECK(fyai_ctl_send(-1, ok, -1, 0) == -EBADF);
	/* The second descriptor has no place without the first. */
	FYAI_TCHECK(fyai_ctl_send2(sv[0], ok, -1, sv[0], 0) == -EINVAL);
	big = malloc(FYAI_CTL_MAX + 1);
	FYAI_TCHECK(big);
	memset(big, 'a', FYAI_CTL_MAX);
	big[FYAI_CTL_MAX] = '\0';
	doc = fy_mapping(gb, "op", "x", "pad", fy_value(gb, big));
	FYAI_TCHECK(fyai_ctl_send(sv[0], doc, -1, 0) == -EMSGSIZE);
	free(big);

	FYAI_TCHECK(!fyai_ctl_grant_parse(gb, fyai_ctl_grant_encode(gb, in, 2),
					  out, 2, &count));
	FYAI_TCHECK(count == 2 && !strcmp(out[0].profile, "a") && !out[0].model);
	FYAI_TCHECK(!strcmp(out[1].profile, "b") && !strcmp(out[1].model, "m"));
	FYAI_TCHECK(fyai_ctl_grant_parse(gb, fyai_ctl_grant_encode(gb, in, 2),
					 out, 1, &count) == -EINVAL && !count);
	FYAI_TCHECK(fyai_ctl_grant_parse(gb, fy_value(gb, "a"), out, 2,
					 &count) == -EINVAL);
	FYAI_TCHECK(fyai_ctl_grant_parse(gb, fy_sequence(gb, "a"), out, 2,
					 &count) == -EINVAL);
	FYAI_TCHECK(fyai_ctl_grant_parse(gb,
			fy_sequence(gb, fy_mapping(gb, "profile", 1)), out, 2,
			&count) == -EINVAL);
	FYAI_TCHECK(fyai_ctl_grant_parse(gb,
			fy_sequence(gb, fy_mapping(gb, "profile", "a",
						   "model", 1)), out, 2,
			&count) == -EINVAL);
	close(sv[0]);
	FYAI_TCHECK(fyai_ctl_recv(sv[1], gb, &doc, NULL) == -ECONNRESET);
	close(sv[1]);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* The lowest descriptor number that is free. */
static int next_fd(void)
{
	int fd = dup(STDOUT_FILENO);

	FYAI_TCHECK(fd >= 0);
	close(fd);
	return fd;
}

/* An empty datagram with a descriptor is refused and the descriptor closed. */
int core_control_empty_fd(void)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	union {
		struct cmsghdr align;
		char raw[CMSG_SPACE(sizeof(int))];
	} ctl = { 0 };
	struct iovec iov = { .iov_base = &ctl, .iov_len = 0 };
	struct msghdr mh = {
		.msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = ctl.raw, .msg_controllen = sizeof(ctl.raw),
	};
	struct cmsghdr *c;
	fy_generic doc;
	int sv[2], fd = -1, before;

	FYAI_TCHECK(gb && !fyai_transport_socketpair(sv));
	c = CMSG_FIRSTHDR(&mh);
	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &sv[0], sizeof(int));
	FYAI_TCHECK(!sendmsg(sv[0], &mh, 0));
	before = next_fd();
	FYAI_TCHECK(fyai_ctl_recv(sv[1], gb, &doc, &fd) == -ECONNRESET);
	FYAI_TCHECK(fd == -1 && next_fd() == before);
	close(sv[0]);
	close(sv[1]);
	fy_generic_builder_destroy(gb);
	return 0;
}

static void profiles_refused(struct fy_generic_builder *gb, fy_generic profiles,
			     const char *want)
{
	struct fyai_transport_grant g = { 0 };
	const char *why = NULL;

	(void)gb;

	FYAI_TCHECK(fyai_ctl_profiles_parse(profiles, &g, &why) == -EINVAL);
	FYAI_TCHECK(why && strstr(why, want));
	FYAI_TCHECK(!g.count && !g.profiles);
}

int core_control_profiles(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	struct fyai_transport_grant g = { 0 }, back = { 0 };
	struct fyai_transport_profile_spec prog = {
		.name = "cli", .program = "codex", .api_billing = true,
		.codex_limits = true,
	};
	struct fyai_transport_profile_spec web = {
		.name = "web", .url = "http://lan.example/v1", .tag = "t",
		.model = "m", .auth = FYAI_TA_BEARER, .credential = "env:K",
		.session_header = "x-sess", .plain_http = true,
	};
	const struct fyai_transport_profile *p;
	fy_generic base, one;
	const char *why = NULL;

	FYAI_TCHECK(gb);
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&g, &prog));
	FYAI_TCHECK(!fyai_transport_grant_add_spec(&g, &web));
	FYAI_TCHECK(!fyai_transport_grant_add_header(&g, "web", "X-V", "1"));
	FYAI_TCHECK(!fyai_ctl_profiles_parse(fyai_ctl_profiles_encode(gb, &g),
					     &back, &why));
	FYAI_TCHECK(back.count == 2);
	p = fyai_transport_grant_find(&back, "cli");
	FYAI_TCHECK(p && !strcmp(p->program, "codex") && !p->url);
	FYAI_TCHECK(p->api_billing && p->codex_limits && !p->plain_http);
	p = fyai_transport_grant_find(&back, "web");
	FYAI_TCHECK(p && p->plain_http && p->auth == FYAI_TA_BEARER);
	FYAI_TCHECK(!strcmp(p->session_header, "x-sess") &&
		    !strcmp(p->tag, "t") && !strcmp(p->model, "m"));
	FYAI_TCHECK(p->nheaders == 1 && !strcmp(p->headers[0], "X-V: 1"));
	fyai_transport_grant_clear(&g);
	fyai_transport_grant_clear(&back);

	base = fy_mapping(gb, "name", "a", "url", "https://h/", "auth", "none");
	profiles_refused(gb, fy_value(gb, "x"), "not a sequence");
	profiles_refused(gb, fy_sequence(gb, "x"), "not a mapping");
	profiles_refused(gb, fy_sequence(gb, fy_mapping(gb, "url", "https://h/",
							"auth", "none")),
			 "needs a name");
	profiles_refused(gb, fy_sequence(gb, fy_mapping(gb, "name", "a",
							"auth", "none")),
			 "url or a program");
	one = fy_assoc(gb, base, "program", "c");
	profiles_refused(gb, fy_sequence(gb, one), "url or a program");
	profiles_refused(gb, fy_sequence(gb, fy_mapping(gb, "name", "a",
							"url", "https://h/")),
			 "needs a name");
	one = fy_assoc(gb, base, "auth", "digest");
	profiles_refused(gb, fy_sequence(gb, one), "auth is not");
	one = fy_assoc(gb, base, "tag", 1);
	profiles_refused(gb, fy_sequence(gb, one), "wrong type");
	one = fy_assoc(gb, base, "plain_http", "yes");
	profiles_refused(gb, fy_sequence(gb, one), "plain_http");
	one = fy_assoc(gb, base, "api_billing", "yes");
	profiles_refused(gb, fy_sequence(gb, one), "api_billing");
	one = fy_assoc(gb, base, "codex_limits", "yes");
	profiles_refused(gb, fy_sequence(gb, one), "codex_limits");
	one = fy_assoc(gb, base, "headers", "x");
	profiles_refused(gb, fy_sequence(gb, one), "headers is not");
	one = fy_assoc(gb, base, "headers", fy_mapping(gb, "X", 1));
	profiles_refused(gb, fy_sequence(gb, one), "not a string");
	one = fy_assoc(gb, base, "headers", fy_mapping(gb, "Host", "x"));
	profiles_refused(gb, fy_sequence(gb, one), "header is not valid");
	one = fy_assoc(gb, base, "url", "ftp://h/");
	profiles_refused(gb, fy_sequence(gb, one), "not valid");
	/* A refusal drops the profiles that came before it. */
	profiles_refused(gb, fy_sequence(gb, base, base), "repeated");
	fy_generic_builder_destroy(gb);
	return 0;
}
