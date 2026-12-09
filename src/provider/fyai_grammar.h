/* SPDX-License-Identifier: MIT */
#ifndef FYAI_GRAMMAR_H
#define FYAI_GRAMMAR_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai.h"

/*
 * The interface between the provider-independent core and the wire grammar
 * of a provider API. A grammar lives in one file and exports one table. The
 * core reaches the grammar of a configuration through fyai_grammar(); nothing
 * else names a grammar.
 *
 *   Responses          fyai_grammar_responses.c
 *   Chat Completions   fyai_grammar_chat.c
 *   Anthropic Messages fyai_grammar_messages.c
 *   Claude Code CLI    fyai_grammar_claude_code.c
 *
 * A grammar is selected at run time by the `api` configuration key, so all
 * of them are linked into every build.
 */

struct fyai_grammar;

/* A header that every request of a grammar carries. */
struct fyai_grammar_header {
	const char *name;
	const char *value;
};

/*
 * What the core decides for one model request. The grammar puts it on the
 * wire.
 */
struct fyai_grammar_request {
	fy_generic messages;		/* the canonical messages */
	/* The input in wire form, when the caller made it; else fy_invalid. */
	fy_generic input;
	const char *instructions;	/* the system prompt */
	/* The response this request continues, or fy_invalid. */
	fy_generic previous_response_id;
	long long max_tokens;		/* the output limit */
	bool temperature;		/* the model takes a temperature */
	bool extents_lp;		/* ask for logprobs of the text */
};

/*
 * The state of one streamed reply, which a grammar parses into. The core
 * owns it and presents what the grammar hands it through the
 * fyai_stream_*() functions.
 */
struct fyai_stream_parse {
	struct fyai_ctx *ctx;
	const struct fyai_grammar *grammar;	/* the grammar of the request */
	struct fy_generic_builder *gb;	/* lives as long as the request */
	void *state;			/* stream_state_size bytes of the grammar */
	fy_generic content_chunks;	/* the answer text, as it arrived */
	/*
	 * Tool slots by index: {id, type, name, function: {name_chunks,
	 * argument_chunks}}.
	 */
	fy_generic tool_calls;
	fy_generic metadata;		/* id, model and the like of the reply */
	fy_generic finish_reason;
	fy_generic usage;		/* as the provider reports it */
	/*
	 * Token extents: {text, pos, lp} per logprob token. extents_pos is
	 * the byte offset into the joined text; extents_lp says that logprobs
	 * delimit them.
	 */
	fy_generic token_extents;
	size_t extents_pos;
	bool extents_lp;
	bool done;			/* the reply ended */
	bool failed;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_stream_parse_ctx(const struct fyai_stream_parse *o)
{
	return o->ctx;
}

struct fyai_grammar {
	enum fyai_api_mode mode;
	const char *name;		/* the value of the `api` key */
	const char *alias;		/* another accepted spelling, or NULL */
	const char *protocol;		/* the catalogue endpoint protocol */
	const char *title;		/* the name of the API in a message */
	const char *default_url;
	const char *default_model;
	const char *default_provider;
	/* The header of the API key; NULL is "Authorization: Bearer". */
	const char *key_header;
	/* The headers that every request carries, ended by a NULL name. */
	const struct fyai_grammar_header *headers;

	/*
	 * The canonical messages in the shape of the request input, in the
	 * transient builder. The system message is not part of it.
	 */
	fy_generic (*input)(struct fyai_ctx *ctx, fy_generic messages);
	/*
	 * The input in a split for the request cache: the first *stable items
	 * stay as they are when messages follow @messages. The other items
	 * are made from the messages at index *from. NULL when the grammar
	 * cannot say this.
	 */
	fy_generic (*input_split)(struct fyai_ctx *ctx, fy_generic messages,
				  size_t *stable, size_t *from);
	/* The tool declarations of the configuration, in ctx->gb. */
	fy_generic (*make_tools)(struct fyai_ctx *ctx);
	/* One function tool, given as {type: function, function: ...}. */
	fy_generic (*tool_def)(struct fyai_ctx *ctx, fy_generic spec);
	/* An image part of the canonical content. */
	fy_generic (*image_part)(struct fyai_ctx *ctx, fy_generic part);
	/* The body of a model request, in the transient builder. */
	fy_generic (*build_request)(struct fyai_ctx *ctx,
				    const struct fyai_grammar_request *req);
	/*
	 * The grammar that reads the streamed reply of this one, or NULL for
	 * this one. Its stream operations below are then not used.
	 */
	const struct fyai_grammar *stream;
	/* The size of the stream state of the grammar, and its setup. */
	size_t stream_state_size;
	void (*stream_init)(struct fyai_stream_parse *p);
	/* One SSE event of a streamed reply. */
	int (*stream_event)(struct fyai_stream_parse *p, fy_generic event);
	/* The streamed reply as the document of a buffered reply, in p->gb. */
	fy_generic (*stream_finish)(struct fyai_stream_parse *p);
	/*
	 * The canonical response of a reply document, in the transient
	 * builder:
	 *
	 *   id:       the response id, or ""
	 *   text:     the answer text
	 *   calls:    the function_call and shell_call items
	 *   messages: the canonical messages that the turn stores
	 *   final:    true when the turn ends here
	 *   usage:    {input, cached, cache_write, output, reasoning, total,
	 *              cost}, or null
	 *   wire:     the provider stream of the turn, or null
	 *   doc:      the reply document
	 */
	fy_generic (*response)(struct fyai_ctx *ctx, fy_generic doc);
	/* True when a failed reply says that the previous response is gone. */
	bool (*chain_miss)(long status, const char *body);
	/*
	 * Wire messages of the grammar as canonical messages: the inverse of
	 * the input. *lossesp collects what the canonical form cannot hold,
	 * as {kind, content_type}; NULL drops it.
	 */
	fy_generic (*history)(struct fyai_ctx *ctx, fy_generic wire,
			      fy_generic *lossesp);
	/* The compact URL of the endpoint; NULL when there is none. */
	bool (*compact_url)(const struct fyai_cfg *cfg, char *out, size_t size);
	/*
	 * What a process that runs the model connection of this grammar needs
	 * beyond what a view gives an agent runtime: a sequence of {path, mode}
	 * in @gb, mode "rw" or "ro". NULL when it needs nothing: an HTTP
	 * grammar reaches its provider over the network alone.
	 */
	fy_generic (*sandbox_grants)(const struct fyai_cfg *cfg,
				     struct fy_generic_builder *gb);

	bool reasoning;			/* reasoning options are sent */
	bool logprobs;			/* token log probabilities are returned */
	bool builtin_shell;		/* a provider can accept the native shell */
	bool chaining;			/* a request can name the previous response */
	bool chatgpt;			/* a ChatGPT subscription can serve it */
	/*
	 * A local program serves it (fyai_claude_cli.c): no URL, no API key,
	 * no catalogue endpoint, and every reply is streamed.
	 */
	bool cli;
	/*
	 * The catalogue provider whose offerings name the models that the
	 * program takes, from the configuration @cfg, or NULL. Completion
	 * offers them as default_provider/MODEL, and model resolution maps
	 * a catalogue name to the id that the provider gives it.
	 */
	const char *(*catalog_provider)(const struct fyai_cfg *cfg);
};

extern const struct fyai_grammar fyai_grammar_responses;
extern const struct fyai_grammar fyai_grammar_chat;
extern const struct fyai_grammar fyai_grammar_messages;
extern const struct fyai_grammar fyai_grammar_claude_code;

/* The grammar of @mode. Never NULL for a valid mode. */
const struct fyai_grammar *fyai_grammar_get(enum fyai_api_mode mode);

/* The grammar that @cfg selects. */
static inline const struct fyai_grammar *
fyai_grammar(const struct fyai_cfg *cfg)
{
	return fyai_grammar_get(cfg->api_mode);
}

/* The grammar named @name or its alias, or NULL. */
const struct fyai_grammar *fyai_grammar_find(const char *name);

/*
 * The grammar after @grammar in order of preference: the first for NULL, and
 * NULL after the last.
 */
const struct fyai_grammar *fyai_grammar_next(const struct fyai_grammar *grammar);

/* Walk the grammars in order of preference. @grammar is NULL after the walk. */
#define fyai_grammar_foreach(grammar) \
	for ((grammar) = fyai_grammar_next(NULL); (grammar); \
	     (grammar) = fyai_grammar_next(grammar))

/* True when @url is the built-in default URL of a grammar. */
bool fyai_grammar_default_url(const char *url);

/* True when reasoning options are configured. */
bool fyai_grammar_reasoning_set(const struct fyai_cfg *cfg);

/*
 * The operations of the grammar that the configuration selects. The core
 * calls these, never a member of the table; an operation that the grammar
 * does not have does nothing.
 */

/* The canonical @messages as the request input, in the transient builder. */
fy_generic fyai_grammar_input(struct fyai_ctx *ctx, fy_generic messages);

/* True when the grammar can split its input for the request cache. */
bool fyai_grammar_input_splits(struct fyai_ctx *ctx);

/* The input of @messages and its split, as the operation above. */
fy_generic fyai_grammar_input_split(struct fyai_ctx *ctx, fy_generic messages,
				    size_t *stable, size_t *from);

/* The tool declarations of the configuration, in ctx->gb. */
fy_generic fyai_grammar_make_tools(struct fyai_ctx *ctx);

/* One function tool @spec, given as {type: function, function: ...}. */
fy_generic fyai_grammar_tool_def(struct fyai_ctx *ctx, fy_generic spec);

/* An image part of the canonical content. */
fy_generic fyai_grammar_image_part(struct fyai_ctx *ctx, fy_generic part);

/* The body of a model request, in the transient builder. */
fy_generic fyai_grammar_build_request(struct fyai_ctx *ctx,
				      const struct fyai_grammar_request *req);

/*
 * Give @p the grammar of the configuration and its stream state; free the
 * state with fyai_grammar_stream_close(). The stream operations use that
 * grammar, so a reply is read in the grammar of its request.
 */
int fyai_grammar_stream_open(struct fyai_ctx *ctx, struct fyai_stream_parse *p);
void fyai_grammar_stream_close(struct fyai_stream_parse *p);

/* One SSE event of a streamed reply. */
int fyai_grammar_stream_event(struct fyai_stream_parse *p, fy_generic event);

/* The streamed reply as the document of a buffered reply, in p->gb. */
fy_generic fyai_grammar_stream_finish(struct fyai_stream_parse *p);

/* The canonical response of the reply document @doc. */
fy_generic fyai_grammar_response(struct fyai_ctx *ctx, fy_generic doc);

/*
 * True when a request that continued a response failed because the
 * provider no longer has that response.
 */
bool fyai_grammar_chain_miss(struct fyai_ctx *ctx, long status,
			     const char *body);

/*
 * Wire messages in the shape of @grammar as canonical messages. A file of
 * another program names its grammar; it is not the one the configuration
 * selects, so the caller names it too.
 */
fy_generic fyai_grammar_history(const struct fyai_grammar *grammar,
				struct fyai_ctx *ctx, fy_generic wire,
				fy_generic *lossesp);

/*
 * The sandbox grants of the grammar of @cfg, as its operation states them;
 * an empty sequence when it has none.
 */
fy_generic fyai_grammar_sandbox_grants(const struct fyai_cfg *cfg,
				       struct fy_generic_builder *gb);

/*
 * The catalogue provider of the models of @grammar, a grammar that a local
 * program serves, for @cfg; NULL when it names none or @cfg is NULL.
 */
const char *fyai_grammar_catalog_provider(const struct fyai_grammar *grammar,
					  const struct fyai_cfg *cfg);

/* True when an endpoint of the grammar can offer /compact. */
bool fyai_grammar_compacts(const struct fyai_cfg *cfg);

/* The compact URL of the endpoint of @cfg; false when there is none. */
bool fyai_grammar_compact_url(const struct fyai_cfg *cfg, char *out,
			      size_t size);

/*
 * The helpers that the grammars share (fyai_grammar.c, fyai_provider.c).
 */

/* True when the request declares function tools. */
bool fyai_grammar_tools_wanted(struct fyai_ctx *ctx);
/*
 * The tool choice of a request in the terms of every grammar: auto,
 * required or none, or the name of a tool that the request offers in
 * @namep. A name the request does not offer is auto.
 */
enum fyai_tool_choice {
	FYAI_TOOL_CHOICE_AUTO,
	FYAI_TOOL_CHOICE_REQUIRED,
	FYAI_TOOL_CHOICE_NONE,
	FYAI_TOOL_CHOICE_NAMED,
};
enum fyai_tool_choice fyai_grammar_tool_choice(struct fyai_ctx *ctx,
					       const char **namep);

/* @request with "stream" and @options, when the configuration streams. */
fy_generic fyai_grammar_add_stream(struct fyai_ctx *ctx, fy_generic request,
				   fy_generic options);

/* Report @what when @v is invalid; return @v. */
fy_generic fyai_provider_result(struct fyai_ctx *ctx, fy_generic v,
				const char *what);

/* An agent message as attributed user text. */
fy_generic fyai_agent_wire_text(struct fyai_ctx *ctx, fy_generic message);

/* A tool result as the text that every grammar takes. */
fy_generic fyai_wire_tool_text(struct fyai_ctx *ctx, fy_generic output);
/* A tool result with its images in the parts of the grammar. */
fy_generic fyai_wire_tool_output(struct fyai_ctx *ctx, fy_generic output,
				 const char *text_type);

/* Canonical content with each image part in the shape of the grammar. */
fy_generic fyai_wire_content(struct fyai_ctx *ctx, fy_generic content,
			     const char *text_type);

/* Text of the answer: end the reasoning, record and present @text. */
int fyai_stream_content(struct fyai_stream_parse *p, const char *text);

/* Text of reasoning, presented when the configuration shows it. */
void fyai_stream_reasoning(struct fyai_stream_parse *p, const char *text);

/* The reply ended. */
void fyai_stream_done(struct fyai_stream_parse *p);

/* Make tool slots up to @index. */
int fyai_stream_tool_slot(struct fyai_stream_parse *p, size_t index);

/* Start the call item @call of slot @index, one time. */
int fyai_stream_tool_emit(struct fyai_stream_parse *p, size_t index,
			  fy_generic call);

/*
 * Report @len bytes of streamed argument @text for tool slot @index. @name is
 * the tool name, or "" until known; an initial event may supply @name with
 * zero bytes. Drives only the live tool-intake indicator.
 */
void fyai_stream_tool_partial(struct fyai_stream_parse *p, size_t index,
			      const char *name, const char *text, size_t len);

/* Present a tool that ran at the provider. */
int fyai_stream_hosted(struct fyai_stream_parse *p, const char *name,
		       fy_generic args, bool ok, const char *cause);

/* Report a failure event of the provider and fail the reply. */
void fyai_stream_fail(struct fyai_stream_parse *p, fy_generic type,
		      fy_generic event);

/* Record a loss of @kind for content of @type when @lossesp is not NULL. */
void fyai_wire_loss(struct fyai_ctx *ctx, fy_generic *lossesp,
		    const char *kind, fy_generic type);

/*
 * The words of the content parts of a wire message. With @lossesp, a part
 * that is not text is a loss and leaves a placeholder in the text.
 */
fy_generic fyai_wire_parts_text(struct fyai_ctx *ctx, fy_generic content,
				fy_generic *lossesp);

/* The output of a tool result as text. */
fy_generic fyai_wire_output_text(struct fyai_ctx *ctx, fy_generic output);

/*
 * @content as canonical content. The content blocks of another grammar, which
 * a paused Messages turn keeps, are reduced to their words; the calls among
 * them are stored as call items of their own.
 */
fy_generic fyai_wire_canonical_content(struct fyai_ctx *ctx, fy_generic content);

/* The call items of the canonical @messages. */
fy_generic fyai_wire_calls(struct fyai_ctx *ctx, fy_generic messages);

/*
 * The canonical messages as Anthropic Messages blocks, without the cache
 * marker. The Claude SDK layer also writes this shape.
 */
fy_generic fyai_messages_blocks(struct fyai_ctx *ctx, fy_generic messages);

/* The names of the grammars, for a message. */
#define FYAI_GRAMMAR_NAMES "responses|chat-completions|messages|claude-code"

#endif
