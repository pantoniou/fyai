/* SPDX-License-Identifier: MIT */
#ifndef FYAI_FLEET_STREAM_H
#define FYAI_FLEET_STREAM_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_ctx;
struct fyai_fleet_stream;

/*
 * The state of the fleet as a stream of events (doc/fyai-fleet-sdd.md,
 * section 11.3). The stream subscribes to the server of each project that
 * runs one, patches the rows of `fleet list` with each frame of its live
 * sessions, and reads `fleet list` again when a session appears or goes, and
 * every few seconds for the stored and lost sessions and the servers that
 * start later. Each change of the rows is an event, given to @fn with a
 * mapping {seq, time, event, ...} that is valid for the call:
 *
 *   snapshot          {sessions}             the first event: every row
 *   member.added      {name, session}
 *   member.removed    {name}
 *   member.restarted  {name, generation, session}
 *   state             {name, state, from, session}
 *   question.opened   {name, question}
 *   question.closed   {name, id}
 *
 * @seq counts the events of this stream from 1, with no gap.
 */
typedef void (*fyai_fleet_stream_fn)(void *data, fy_generic event);

/* Open a stream on the event loop of @ctx; the snapshot goes to @fn now. */
struct fyai_fleet_stream *fyai_fleet_stream_open(struct fyai_ctx *ctx,
						 fyai_fleet_stream_fn fn,
						 void *data);

/*
 * Do what came since the last call: call it after each step of the event
 * loop. Returns the ms until it wants to run again, for the wait of the
 * caller.
 */
long long fyai_fleet_stream_service(struct fyai_fleet_stream *st);

/* Read `fleet list` at the next service, as after a command of the user. */
void fyai_fleet_stream_refresh(struct fyai_fleet_stream *st);

/* The rows now, valid until the next service. */
fy_generic fyai_fleet_stream_rows(struct fyai_fleet_stream *st);

/* The number of servers that the stream hears now. */
unsigned int fyai_fleet_stream_servers(struct fyai_fleet_stream *st);

void fyai_fleet_stream_close(struct fyai_fleet_stream *st);

#endif
