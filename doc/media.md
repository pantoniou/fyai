# Attachments and image input

An attachment is binary data that a model reads as media rather than as text.
This document describes how fyai transports it, where the bytes live, and what
a message records. It is the design of the storage and of the wire part; the
rendering of an attachment in the terminal is a separate, later step.

## What is supported

Images today: PNG, JPEG, GIF, and WebP. The set is closed and stated in one
place, `enum fyai_media_type` (`src/core/fyai_media.h`). A model reads an
attachment as an image part only when its catalogue entry lists the image
modality; see *Capability* below.

A text file is an attachment too: a UTF-8 file of at most 256 KiB, or
`media/max_bytes` when that is smaller, with no control character other than
tab, newline, vertical tab, form feed and carriage return. A NUL byte or an
escape sequence makes a file binary. Its text goes to the model after the
words of the message, as `File: PATH` over a fenced block, and the transcript
shows one row for it, `[file: PATH, 12 lines, 340 B]`. The row keeps no bytes:
the model reads the text of the part. An empty file is a part of no lines. Any
other file is refused. The type is read from the bytes of one open of the
file: the magic bytes of an image, then whether the rest is text. Mapping more
types, e.g. through `file --mime-type`, is a later step.

Attachments are added explicitly. A path in a typed line is text unless `@`
comes before it. The ways in are:

- `@PATH` in a typed line, e.g. `look at @shot.png`. The path stays in the
  words, without the `@`. A path with blanks is quoted, `@"my shot.png"` or
  `@'my shot.png'`, or escapes them, `@my\ shot.png`. `\@` and `@@` are a
  literal `@`. A mention starts the line or follows a blank, so `a@b.com` is
  text, and a bare `@WORD` that names no file stays as typed. A quote that
  does not close makes no mention, so `what does @" mean?` is text. A quoted
  or escaped path that names no file is an error, and so is an empty one
  (`@""`) or a file of another kind: the line is not sent, and nothing of it
  is attached, in a session and in a one-shot prompt alike. Two mentions of
  one file attach it twice, and each counts against `media/max_per_message`.
  Only a line that the user typed has mentions: a prompt that starts with `/`
  names a command and has none, and neither has the task of a sub-agent.
  Tab completes the word that ends the line, when it starts with `@`:
  `look at @sh` to `look at @shot.png `. The names are listed in order, and
  a blank, a backslash or a quote in one is escaped, not quoted. A directory
  ends with `/` and takes no blank, so that a second Tab goes on inside it.
  A `!` line is a command of the shell and completes no path, and a name
  that does not fit the buffer of the completion is left out;
- `/attach PATH`, which takes a file by what it holds as `@PATH` does;
- `/image add PATH` and `/image paste`, for an image; or
- the `--image PATH` option of an invocation.

A path that starts with `~/` is under the home directory. `/image list` shows
what waits, a text file among the images, and `/image clear` drops it.

## Storage

The bytes are an arena value. An image part holds them as a binary string,
`data`, in the message that carries the image, so they live and are collected
with the conversation, and there is nothing beside the arena. A file part is
the same: it holds its text in the part, in the arena, and has no digest of a
blob. An export writes the part into the directive of its message, and an
import reads it back as it is, the text with it:

```text
<project>/.fyai/arena                the durable root, the image bytes included
```

An attachment reads the file once, copies its bytes into the builder of the
invocation, and waits in the context until the next user message takes it. The
publish of that message writes the bytes with the rest of it; no reader finds a
reference whose bytes are elsewhere, and a dropped attachment leaves nothing
behind. `media/max_bytes` bounds what one attachment adds to the arena.

`--root` reads one published state and writes nothing, so an attachment there
is refused with a cause: the next message would be a write.

A string that is mostly bytes that are not UTF-8 is still a string to libfyaml.
Where it is written as text, the bytes travel without loss: YAML output writes
it as `!!binary` base64 (`FYOPEF_BINARY_BASE64`), and JSON output escapes each
such byte as a lone surrogate `\uDC80`-`\uDCFF`. Both read back as the same
bytes.

## The canonical part

A message `content` is a string when it holds text only, as it always was. With
an attachment, it becomes a sequence of parts:

```yaml
role: user
content:
  - {type: text, text: "what is wrong in this screenshot?"}
  - {type: image, media_type: image/png, digest: "ab12...", width: 1024,
     height: 768, bytes: 98304, data: !!binary "iVBORw0KGgo...",
     name: "clipboard"}
```

- `data` is the bytes of the image.
- `digest` is the BLAKE3-256 digest of the bytes. It is the identity: two
  parts with the same digest hold the same bytes, and the transcript row names
  the image by it.
- `width`, `height`, and `bytes` are read once, from the header of the image,
  and stored beside the bytes so a reader can describe the image without
  decoding it. They are metadata, not identity, and they are not what the
  digest is computed over.
- `name` is what the user called it. It is provenance; nothing reads the
  filesystem again from it.
- `media_type` is the type of the bytes as they were read. A caller that
  states a type is checked against them: a mismatch is an error, not a retype,
  because the digest must name one interpretation of the bytes.

A reader that needs the words of a message takes them through
`fyai_media_text()`, and a reader that needs every image part takes it through
`fyai_media_parts()`; neither walks `content` itself. This keeps the sequence
form in one place. `fyai_media_text()` is the words alone: the text of a file
part is not in it. What the model reads is `fyai_media_model_text()`, the
words and then each file, and what a person reads is
`fyai_media_text_references()`, the words and then one row for each
attachment.

## The wire form

Each provider grammar carries the image in its own shape, derived at the
request boundary from the canonical part by the `image_part` operation of the
grammar (`doc/provider-grammars.md`), exactly as tool calls are:

| Grammar | Image part |
| --- | --- |
| Responses | `{type: input_image, image_url: "data:image/png;base64,..."}` beside `{type: input_text, text: ...}` |
| Chat Completions | `{type: image_url, image_url: {url: "data:image/png;base64,..."}}` beside `{type: text, text: ...}` |
| Messages | `{type: image, source: {type: base64, media_type: image/png, data: ...}}` |

The bytes are encoded when the request is built, so a conversation that gained
an image on one grammar continues on another. Nothing of the wire form is
stored: the arena keeps the canonical part only. This is the
same rule the provider boundary follows for every other canonical item.

Tool results are less portable. Messages carries an image block inside a
`tool_result`, and Responses carries one in the content of a
`function_call_output`; a Chat Completions tool message is a string.
`read_file` on an image of a supported type returns a result of parts: its
words (`image: NAME, image/png 1024x768, 98 KiB (100352 bytes)`), then the
image part. A model that takes no image modality, or `format` set, gets the
text report instead. A result of parts is stored as it is, and each grammar
builds its wire form at the request boundary:

| Grammar | Image of a tool result |
| --- | --- |
| Responses | `output` is a list of `input_text` and `input_image` |
| Messages | `content` of the `tool_result` is a list of `text` and `image` blocks |
| Chat Completions | The tool message holds the words. A user message with the image follows the last tool message of the turn |

A reader that cannot draw the image, such as an export or a grammar that is
given a model with no image modality, reads the words and the name of the
image. `read_file` also takes `format` `hex` or `base64` to read the bytes of
any file, and `write_file` takes `encoding` `base64` or `hex` to write them.

## Capability

Image input is a property of the model. The catalogue lists `image` in the
model's `modalities` when the model accepts images.
`fyai_config_resolve_model()` derives `cfg->image_input_supported` from that
list. A model absent from the catalogue has no declared image support.
Each request builder encodes image parts for its grammar.

A request with an image fails before it is sent when the selected model has
no image modality. The diagnostic names the model. `/image add` reports the
same restriction when it attaches the image.

## Limits

| Key | Default | Meaning |
| --- | --- | --- |
| `media/max_bytes` | 4194304 | Bytes of one attachment. A text file is also bounded by 256 KiB: the smaller of the two applies. |
| `media/max_per_message` | 8 | Attachments of one message. |
| `media/clipboard_command` | empty | A program that writes image bytes to standard output, in place of the detected one. |
| `media/clipboard_timeout_ms` | 5000 | Time limit for that program and for OSC 5522 terminal clipboard replies. |
| `media/terminal_clipboard` | `auto` | Query the terminal via kitty OSC 5522 before local helpers: `auto`, `on`, or `off`. |
| `media/paste_fit` | `auto` | Downscale pasted images exceeding `media/max_bytes`: `auto` or `off`. |
| `media/convert` | `auto` | How a JPEG, GIF or WebP becomes a PNG for the terminal: `auto`, the name of a converter, `off`, or a shell command of your own that reads the image on standard input and writes a PNG to standard output. |
| `media/convert_size` | `2048` | The most pixels of a side of the image that a converter writes (`{size}` in a command). |
| `media/converters` | the built-in list | The converters, in place of the list of `data/converters.yaml`. |
| `media/convert_timeout_ms` | 10000 | Time limit of the converter. |
| `media/image_cache_bytes` | 33554432 | Bytes of images that the UI keeps to draw a card again. 0 removes the bound. |

A file above the limit is refused with a cause that names the size and the
limit. Nothing is downscaled: resampling an image needs a codec, and that is a
decision of its own.

## Drawing an image

On a terminal that draws kitty graphics, the interactive UI draws an image
attachment inside the bubble of the card of the message that was just sent,
under its text row. It does not draw one for a resumed session, in `history`
or `view`, or in a one-shot run: the card there keeps its text row, as it does
on every other terminal. fyai links no decoder. The terminal decodes the PNG,
and another type goes through an external converter first. Only the drawing
changes: the attachment, the stored bytes and what the model reads stay as
they were.

The converter runs in the background, on the event loop of the UI, so the
session does not wait. A grey framed placeholder holds the box while it runs.
The PNG then takes its place under the same id, in every cell that shows it.
When no converter makes a PNG, the placeholder is crossed out. With no
converter at all, the card keeps its text row.

The image is drawn with unicode placeholder cells (`src/front/fyai_gfx.c`), so
it scrolls and clips like text. The owner
of the model sends the bytes to the display with the document of the card
(`fyai_output.c`). The display keeps them by digest in a deduplicating arena
of its own, for the branch that is shown. A switch to another branch forgets
them. When the bytes pass `media/image_cache_bytes`, the images drawn longest
ago go, and their cards show as text.

The theme says where the image stands in the line that is left of it:
`image.align` is `left`, `center` or `right`. A libfymd4c theme sets it in its
`image:` section, and a libfypalette theme as the `image.align` parameter,
which replaces the one of the Markdown theme. The default is `left`; `ember`,
the default theme, centres. The same alignment applies to the card and to
`fyai render`.

The box is as large as the image, within 80 columns, the width left in the
card and 20 rows, with the ratio of the image kept. The id of an image is the
foreground colour of its cells, and it names the image in one box
(`fyai_gfx_id()`). A change of the window width that changes the box sends the
image again for the new box. The rows already in the scrollback keep theirs.
An image keeps at most four boxes in the terminal: the box drawn longest ago is
deleted when a fifth comes.

The converters are data. `data/converters.yaml` holds the built-in list, and
`media/converters` of the configuration replaces it. Each entry has a `name`,
a `program`, the media `types` that it reads, and a `command`. The command is
run by `sh -c`: it reads the image on standard input and writes a PNG to
standard output, so no file is written. `{size}` in it is `media/convert_size`.
The converters of the built-in list:

| Name | Program | Reads | Command |
|---|---|---|---|
| `magick` | `magick` | jpeg gif webp | `magick -[0] -auto-orient -resize '{size}x{size}>' png:-` |
| `convert` | `convert` | jpeg gif webp | `convert -[0] -auto-orient -resize '{size}x{size}>' png:-` |
| `gm` | `gm` | jpeg gif | `gm convert -[0] -auto-orient -resize '{size}x{size}>' png:-` |
| `ffmpeg` | `ffmpeg` | jpeg gif webp | `ffmpeg -v error -i pipe:0 -frames:v 1 -vf 'scale=min({size}\,iw):-2' -f image2pipe -c:v png -` |
| `dwebp` | `dwebp` | webp | `dwebp -o - -- -` |

A converter for another type is an entry of `media/converters` with that media
type in `types`, such as `rsvg-convert` for `image/svg+xml`, once the type is
one that fyai recognises (`fyai_media_type`).

The program of a converter is its probe: it is available when an executable of
that name is on `PATH` (`fyai_imgconv_available()`). `auto` takes the first
converter, in the order of the list, that is available and reads the type. A
name in `media/convert` takes that converter only, and another value is a
command of your own: it needs no entry in the list. The first frame of an
animation is the image. The commands run as jobs of the event loop
(`src/core/fyai_cmdjob.c`): the image goes to the standard input in the
background, and `media/convert_timeout_ms` kills a command that runs past it.

### Images in an answer

On terminals that support kitty graphics, the transcript renders standalone
Markdown image lines in assistant answers when the target resolves inside the
working directory (`src/front/fyai_mdimage.c`, `fyai_mdimage_refs()`). Because
the model supplies the path, `fyai` leaves paths outside the working directory,
URIs with a scheme, and non-image files as plain text. Each answer renders at
most eight images.

These images serve display only: the model never receives their bytes, and the
stored answer omits raw data. When an answer completes, the session owner reads
each file and records an `image` fragment containing the target path, BLAKE3
digest, media type, and dimensions. Live UI mirrors receive the same fragment
with image bytes attached. Interactive replay re-reads each file and renders it
only when its current digest matches the stored digest; missing or modified
files remain plain text. Non-PNG images run through the configured converter,
matching attachment rendering.

### `fyai render`

`fyai render` draws the images of a document on the same terminals
(`src/front/fyai_mdimage.c`), in the interactive UI or not. An image is drawn when it is alone on its line,
also in a list item or a quote, and names a local file, relative to the
directory of the document (the working directory for standard input). Nothing
fetches: a target with a scheme stays as its text, as does an image inside
a line of text, a table, a fenced block or a comment, a file that cannot be read, and one
above `media/max_bytes`. A document takes at most 32 images. The output must
be a terminal, and `display/markdown` must be on; the input can be a pipe.
`render` runs without the arena, so it takes its settings from the
configuration files, not from `--set`.

A file that is an image is drawn as the whole output, as `kitten icat` does:
`fyai render photo.jpg`, or `fyai render - < photo.jpg`. The bytes decide, not
the name (`fyai_media_sniff()`). The image is scaled to the width and the
height of the terminal, with the ratio kept and the alignment of
`image.align`. fyai sends a PNG as it is, and another type goes through the
converter, behind a placeholder, as for a document. On a terminal that does
not draw kitty graphics, the command fails with an error and writes none of
the bytes.

An SVG and an HTML page are drawn the same way, found by their text
(`fyai_media_sniff_document()`): `<svg`, also after an XML prolog, and
`<!doctype html` or `<html`. They are not images that a model can take, so
only `fyai render` knows them: an attachment is unchanged. They have no size
until they are a PNG, so `render` waits for the converter, with no
placeholder, and sizes the box by the PNG. The converters of the built-in list
that read them:

| Name | Program | Reads | Command |
|---|---|---|---|
| `magick-svg` | `magick` | image/svg+xml | `magick -background none -density 300 -[0] -resize '{size}x{size}>' png:-` |
| `convert-svg` | `convert` | image/svg+xml | `convert -background none -density 300 -[0] -resize '{size}x{size}>' png:-` |
| `rsvg` | `rsvg-convert` | image/svg+xml | `rsvg-convert -w {size}` |
| `google-chrome` | `google-chrome` | text/html | a headless screenshot of the page, 1280 by 960 |
| `chromium` | `chromium` | text/html | the same with `chromium` |

A file that the page names loads only when `render` has its location: a file
or a directory (its `index.html`) goes as a `file:` URL, a URL needs
`--network` or `media/render_network`, and standard input goes as a `data:` URL. A script
runs. `fyai render` is not in the sandbox, so the page runs with your rights:
`render_network` and `render_file_access` are requests to the browser, not
boundaries. Draw only pages that you trust. Put another browser or a tool such as `wkhtmltoimage` in
`media/converters`, with `text/html` in `types`.

## The clipboard

OSC 52 writes a clipboard without reading it back, whereas the kitty clipboard
protocol (OSC 5522) supports reads. When `media/terminal_clipboard` is `auto`
(enabled only when the terminal probe confirms DECRQM mode 5522) or `on` (query
any terminal), `/image paste` requests `image/png` from the terminal first.
Because the terminal may prompt the user for permission, the UI handles the
reply asynchronously and attaches the image when it arrives. User denial stops
the paste; timeouts (`media/clipboard_timeout_ms`) or clipboards without a PNG
fall back to local helpers. The terminal reader caps incoming bytes at the
request limit.

When `media/paste_fit` is `auto`, `fyai` downscales pasted images larger than
`media/max_bytes` to `media/convert_size` pixels on the longest side using the
`media/convert` converter, and attaches the output if it fits. Downscaling
applies only to pastes; `/image add` and pastes within `media/max_bytes` pass
through unchanged. Without a working converter, or if the result still exceeds
the limit, `fyai` rejects the paste and reports the cause.

When terminal clipboard reads are unavailable or return no image, `fyai` runs a
local clipboard helper in a sanitized child process:

- Wayland: `wl-paste --type image/png` (then the other types),
- X11: `xclip -selection clipboard -t image/png -o`, else `xsel`,
- macOS: `pngpaste -`.

`media/clipboard_command` replaces the search. Otherwise each helper that this
system could have is tried in turn: one whose display variable is unset is
skipped, because it cannot work. The child is sanitized with
`fyai_env_sanitize()` like every other program fyai starts, and it is stopped
at the time limit. A failure reports what was tried and what each attempt did:
a helper that wrote nothing, one that wrote something that is not an image, and
one that overran the time limit are different causes, and one message names
every one of them.

A helper that writes more than `media/max_bytes` is refused when its output is
published, not while it runs: the capture buffers what the program writes. A
clipboard holds an image the user put there, so this is a bound on what is
stored rather than a bound on the memory of the read.

Pasted file paths provide a second route. Terminals, upload clients (such as
rex), and file drops paste shell-quoted paths (`Screenshot\ from\ 2026.png`,
quoted strings, or `file:` URIs). When every word in a bracketed paste resolves
to an image file, the UI reads each file locally, attaches its bytes, and
replaces the paths with `[image N]` placeholders. Because a sandboxed session
or remote worker may not reach client-local paths, the model never sees those
paths; remote clients send the bytes via `fyai_attach`. Any paste containing a
non-path word or a non-image file stays plain text. Use `/image add PATH` to
attach a file explicitly.

An empty bracketed paste—which some terminals emit when the clipboard holds no
text—attaches the clipboard image and inserts `[image N]` at the cursor,
querying the terminal first when the probe confirmed OSC 5522 support and
falling back to local helpers otherwise. Binding a key to `fyai.image.paste`
under `display/keys` (`prompt: {Ctrl-v: fyai.image.paste}`) triggers the same
action; `fyai` binds no key by default.

The `[image N]` placeholder lives as ordinary text in the prompt line. Before
sending a message, `fyai` drops any pasted attachment whose placeholder no
longer appears in the line. Unslotted attachments from `/image add` always send.

## The transcript

The user card shows one row for each attachment, as a Markdown image whose alt
text describes it:

```markdown
![image: PNG 1024x768, 96 KiB](fyai-media:ab12...)
```

`fyai_media_text_references()` produces that row for every reader that shows a
message to a person: the user card as it is drawn, the stored output so an
offline view says the same, and `fyai export`. The renderer prints the alt text
today, so the row reads as a summary. The `fyai-media:` scheme is the one hook
a later renderer resolves to bytes and draws through the graphics protocol the
terminal probe reports (kitty, iTerm2, or sixel). Nothing else changes when
that is added: the stored transcript already holds the description and the
digest, and the transcript output keeps the row because it is recorded with
the line.

The card draws the row so it stands out of the words: bold, and in the `ref`
colour of a palette theme. `fyai_media_rows_styled()` wraps a whole row in
`**<fy-role name="ref">...</fy-role>**` just before the card renders it as UI
Markdown, after the words are escaped so they cannot place tags of their own.
What is stored and exported keeps the plain row.

The model never sees this string. It receives the native image part, and the
text of the message as the user typed it.

## The estimate

An attachment counts in the token estimate as its reference, like any other
part of a message. It is not counted as `width * height / 750`, the rough cost
of an image at high detail, so `/context` and compaction keep the meaning they
have today. A model that spends many tokens on an image therefore shows a
smaller estimate than the provider reports, and the provider's reported usage
remains the authoritative number.

## What this does not do

- It does not draw an attachment, in any backend. The row is Markdown with an
  alt text; the image itself is not fetched.
- It does not give a model a tool that attaches an image. The routes are the
  ones the user takes.
- It does not write a clipboard.
- It does not downscale, convert, or re-encode attachments, except oversized
  pasted images when `media/paste_fit` is enabled.
