/*
 * fyai_uistream.c - the UI model as a stream of frames
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <string.h>

#include "fyai.h"
#include "fyai_uimodel.h"
#include "fyai_uistream.h"

static void uistream_change(void *data, enum fyai_ui_store store,
			    unsigned long long seq, fy_generic root)
{
	struct fyai_uistream *s = data;

	s->emit(s->data, fy_mapping("type", "fyai", "subtype", "store",
				    "store", fyai_ui_store_name(store),
				    "seq", (long long)seq, "root", root));
}

static void uistream_text(void *data, long long id, size_t offset,
			  const char *bytes, size_t len, bool closed)
{
	struct fyai_uistream *s = data;

	if (closed)
		s->emit(s->data, fy_mapping("type", "fyai", "subtype", "text",
					    "id", id, "closed", true));
	else
		s->emit(s->data, fy_mapping("type", "fyai", "subtype", "text",
					    "id", id,
					    "offset", (long long)offset,
					    "data", fy_string_size(bytes, len)));
}

int fyai_uistream_start(struct fyai_uistream *s)
{
	if (!fyai_uimodel_subscribe(s->source, uistream_change, s) &&
	    !fyai_uimodel_text_subscribe(s->source, uistream_text, s))
		return 0;
	fyai_uistream_stop(s);
	return -1;
}

void fyai_uistream_stop(struct fyai_uistream *s)
{
	if (!s->source)
		return;
	fyai_uimodel_unsubscribe(s->source, uistream_change, s);
	fyai_uimodel_text_unsubscribe(s->source, uistream_text, s);
}

void fyai_uistream_texts(struct fyai_uistream *s)
{
	fyai_uimodel_text_foreach(s->source, uistream_text, s);
}

void fyai_uistream_store(struct fyai_uistream *s, enum fyai_ui_store store)
{
	fy_generic root = fyai_uimodel_get(s->source, store);

	if (fy_is_valid(root))
		uistream_change(s, store, fyai_uimodel_seq(s->source, store),
				root);
}

int fyai_uistream_apply(struct fyai_ctx *ctx, fy_generic frame)
{
	const char *subtype = fy_get(frame, "subtype", "");
	const char *data;

	if (!strcmp(subtype, "store"))
		return fyai_uimodel_mirror_store(ctx,
				fy_get(frame, "store", ""),
				fy_get(frame, "root", fy_invalid));
	if (strcmp(subtype, "text"))
		return -1;
	data = fy_get(frame, "data", "");
	return fyai_uimodel_mirror_text(ctx, fy_get(frame, "id", 0LL),
					fy_get(frame, "offset", (size_t)0),
					data, strlen(data),
					fy_get(frame, "closed", false));
}
