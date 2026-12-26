#include "report.h"
#include "output.h"
#include "tex.h"

#include <glycin.h>
#include <md4c.h>
#include <string.h>

#define MAX_HTML (64 * 1024 * 1024)
#define MAX_MARKDOWN (1024 * 1024)
#define MAX_ENCODED (16 * 1024 * 1024)
#define MAX_PIXELS (8 * 1024 * 1024)
#define MAX_SIDE 8192u

typedef struct {
    GString *html;
    guint images, formulas;
    gsize pixels_left, png_left;
    gint64 deadline;
} Report;

/* Only this stylesheet is authorized by the CSP. No notebook value enters
 * a URL, a CSS declaration or a tag name. */
static const char style[] =
    ":root{color-scheme:light dark;--paper:#fff;--ink:#222226;--dim:#5e6268;--line:#dedfe3;"
    "--panel:#f5f6f8;--accent:#175da8;--red:#b1252c;--green:#167244;--gold:#905500;--purple:#833da1;--teal:#006970}"
    "body{max-width:52rem;margin:auto;padding:2rem clamp(1rem,5vw,4rem);background:var(--paper);color:var(--ink);"
    "font:1.05rem/1.65 system-ui,sans-serif;overflow-wrap:anywhere}"
    "header,footer,.label,.notice{color:var(--dim);font-size:.86rem}header{border-bottom:1px solid var(--line);padding-bottom:1rem}"
    "header strong{display:block;font-size:1.3rem;color:var(--ink)}footer{border-top:1px solid var(--line);padding-top:1rem}"
    "section{margin:1.8rem 0}h1,h2,h3,h4,h5,h6{line-height:1.25;margin:1.4em 0 .5em;break-after:avoid}"
    "h1{font-size:2rem}h2{font-size:1.55rem}h3{font-size:1.25rem}p{margin:.85em 0}"
    "hr{border:0;border-top:1px solid var(--line)}blockquote{margin:1rem 0;border-left:3px solid var(--accent);padding-left:1rem}"
    "pre,code,samp,.label{font-family:ui-monospace,monospace}code{background:var(--panel);padding:.1em .25em;border-radius:.25em}"
    "pre{font-size:.91rem;line-height:1.5;white-space:pre-wrap;tab-size:4;border-radius:.6rem;padding:.85rem 1rem;"
    "margin:.45rem 0;background:var(--panel)}pre code{padding:0}.label{color:var(--accent);break-after:avoid}"
    ".output{border-left:3px solid var(--line);border-radius:0;background:none;padding-block:.35rem}"
    ".table{overflow:auto}table{border-collapse:collapse;font-variant-numeric:tabular-nums;text-align:left}"
    "th,td{border-bottom:1px solid var(--line);padding:.35em .8em}th,tr:nth-child(even){background:var(--panel)}"
    ".right{text-align:right}.center{text-align:center}img{max-width:100%;height:auto;vertical-align:middle;break-inside:avoid}"
    ".plot{background:white}.display,.plot{display:block;margin:1em auto;text-align:center}.display{white-space:pre-wrap}"
    ".c31{color:var(--red)}.c32{color:var(--green)}.c33{color:var(--gold)}.c34{color:var(--accent)}.c35{color:var(--purple)}.c36{color:var(--teal)}"
    "@media screen and (prefers-color-scheme:dark){:root{--paper:#202124;--ink:#f2f2f3;--dim:#b9bdc3;--line:#45474d;"
    "--panel:#2c2e33;--accent:#87bcfa;--red:#ff9595;--green:#75dc9d;--gold:#f6be70;--purple:#df9fff;--teal:#75d6de}"
    "img.math{filter:invert(1)}}@media print{:root{color-scheme:light}body{padding:0;font-size:11pt}pre{font-size:9pt}"
    ".table{overflow:visible}table{max-width:100%}tr{break-inside:avoid}img{max-height:85vh;object-fit:contain}}";

/* Lengths matter even for valid notebook strings. A NUL must neither end the
 * document early in storage nor hide the rest of a source line. */
static void escape(GString *html, const char *text, gsize len)
{
    for (gsize i = 0; i < len && html->len <= MAX_HTML; i++) {
        switch (text[i]) {
        case '&': g_string_append(html, "&amp;"); break;
        case '<': g_string_append(html, "&lt;"); break;
        case '>': g_string_append(html, "&gt;"); break;
        case '"': g_string_append(html, "&quot;"); break;
        case '\'': g_string_append(html, "&#39;"); break;
        case 0: g_string_append(html, "␀"); break;
        default: g_string_append_c(html, text[i]); break;
        }
    }
}

static void begin_report(GString *html, const IocNotebook *book, gboolean include_code)
{
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(checksum, (const guchar *)style, sizeof style - 1);
    guchar digest[32];
    gsize len = sizeof digest;
    g_checksum_get_digest(checksum, digest, &len);
    g_autofree char *hash = g_base64_encode(digest, len);
    g_string_append_printf(html, "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
        "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; base-uri 'none'; "
        "form-action 'none'; script-src 'none'; img-src data:; style-src 'sha256-%s'\">\n"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>", hash);
    const char *path = ioc_notebook_path(book);
    g_autofree char *name = path ? g_filename_display_basename(path) : g_strdup("Untitled Notebook");
    escape(html, name, strlen(name));
    g_string_append_printf(html, " · Iocaste</title><style>%s</style></head>\n<body><header><strong>", style);
    escape(html, name, strlen(name));
    guint count = ioc_notebook_count(book);
    g_string_append_printf(html, "</strong>Iocaste · %u %s · Code inputs %s</header>\n<main>\n", count,
                           count == 1 ? "cell" : "cells", include_code ? "included" : "omitted");
}

/* Accept nbformat's two multiline spellings, but never a partial value. */
static GString *payload(yyjson_val *value, gsize limit)
{
    if (yyjson_is_str(value)) {
        gsize len = yyjson_get_len(value);
        return len && len <= limit ? g_string_new_len(yyjson_get_str(value), len) : NULL;
    }
    if (!yyjson_is_arr(value) || yyjson_arr_size(value) > 65536)
        return NULL;
    g_autoptr(GString) text = g_string_new(NULL);
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(value, i, n, part) {
        if (!yyjson_is_str(part) || yyjson_get_len(part) > limit - text->len)
            return NULL;
        g_string_append_len(text, yyjson_get_str(part), yyjson_get_len(part));
    }
    return text->len ? g_steal_pointer(&text) : NULL;
}

static gboolean embed(Report *r, GdkTexture *texture, guint width, const char *classes,
                      const char *alt, gsize len)
{
    g_autoptr(GBytes) png = gdk_texture_save_to_png_bytes(texture);
    if (!png || !g_bytes_get_size(png) || g_bytes_get_size(png) > r->png_left ||
        r->html->len + 4 * ((g_bytes_get_size(png) + 2) / 3) + 6 * len + 128 > MAX_HTML)
        return FALSE;
    r->png_left -= g_bytes_get_size(png);
    g_autofree char *base64 = g_base64_encode(g_bytes_get_data(png, NULL), g_bytes_get_size(png));
    g_string_append_printf(r->html, "<img class=\"%s\" width=\"%u\" alt=\"", classes, width);
    escape(r->html, alt, len);
    g_string_append(r->html, "\" src=\"data:image/png;base64,");
    g_string_append(r->html, base64);
    g_string_append(r->html, "\">");
    return TRUE;
}

static gboolean formula(Report *r, const GString *tex, gboolean display)
{
    if (tex->len > IOC_TEX_LIMIT || !r->png_left || !r->pixels_left || r->formulas >= 128 ||
        g_get_monotonic_time() >= r->deadline)
        return FALSE;
    r->formulas++;
    IocTexSize size;
    g_autoptr(GBytes) pixels = ioc_tex_render(tex, display, display ? 20 : 17, &size, NULL);
    if (!pixels || g_bytes_get_size(pixels) / 4 > r->pixels_left)
        return FALSE;
    r->pixels_left -= g_bytes_get_size(pixels) / 4;
    guint w = size.width * IOC_TEX_SCALE, h = size.height * IOC_TEX_SCALE;
    g_autoptr(GdkTexture) texture = gdk_memory_texture_new(w, h, GDK_MEMORY_DEFAULT, pixels, w * 4);
    return embed(r, texture, size.width, display ? "math display" : "math", tex->str, tex->len);
}

static gboolean timed_out(gpointer data)
{
    g_cancellable_cancel(data);
    return G_SOURCE_REMOVE;
}

static void ready(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    GAsyncResult **slot = data;
    *slot = g_object_ref(result);
}

/* Glycin's synchronous calls have no cancellable. Drive only this worker's
 * two requests, never the GTK context. A timeout still drains the callback. */
static GdkTexture *decode(Report *r, GBytes *bytes, const char *mime)
{
    g_autoptr(GMainContext) context = g_main_context_new();
    g_autoptr(GMainContextPusher) push = g_main_context_pusher_new(context);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_autoptr(GSource) timeout = g_timeout_source_new(5000);
    g_source_set_callback(timeout, timed_out, g_object_ref(cancel), g_object_unref);
    g_source_attach(timeout, context);
    g_autoptr(GlyLoader) loader = gly_loader_new_for_bytes(bytes);
    gly_loader_set_sandbox_selector(loader, GLY_SANDBOX_SELECTOR_BWRAP);
    gly_loader_set_accepted_memory_formats(loader, GLY_MEMORY_SELECTION_R8G8B8A8);
    g_autoptr(GAsyncResult) loaded = NULL;
    gly_loader_load_async(loader, cancel, ready, &loaded);
    while (!loaded)
        g_main_context_iteration(context, TRUE);
    g_autoptr(GlyImage) image = gly_loader_load_finish(loader, loaded, NULL);
    if (!image || g_cancellable_is_cancelled(cancel))
        return NULL;
    const char *detected = gly_image_get_mime_type(image);
    if (g_strcmp0(mime, detected) && !(g_str_equal(mime, "image/png") && !g_strcmp0(detected, "image/apng")))
        return NULL;
    guint w = gly_image_get_width(image), h = gly_image_get_height(image);
    if (!w || !h || w > MAX_SIDE || h > MAX_SIDE || w * h > MAX_PIXELS || w * h > r->pixels_left)
        return NULL;
    r->pixels_left -= w * h;
    g_autoptr(GAsyncResult) decoded = NULL;
    gly_image_next_frame_async(image, cancel, ready, &decoded);
    while (!decoded)
        g_main_context_iteration(context, TRUE);
    g_autoptr(GlyFrame) frame = gly_image_next_frame_finish(image, decoded, NULL);
    if (!frame || g_cancellable_is_cancelled(cancel) || gly_frame_get_width(frame) != w ||
        gly_frame_get_height(frame) != h || gly_frame_get_memory_format(frame) != GLY_MEMORY_R8G8B8A8)
        return NULL;
    guint stride = gly_frame_get_stride(frame);
    GBytes *pixels = gly_frame_get_buf_bytes(frame);
    if (!pixels || stride < w * 4 || (guint64)stride * h > MAX_PIXELS * 4 ||
        g_bytes_get_size(pixels) < (guint64)stride * h)
        return NULL;
    /* Drop profiles, ancillary chunks and animation. Only fresh PNGs from
     * bounded, sandbox-decoded pixels ever reach a browser. */
    return gdk_memory_texture_new(w, h, GDK_MEMORY_R8G8B8A8, pixels, stride);
}

static GBytes *image_bytes(yyjson_val *value, const char *mime)
{
    g_autoptr(GString) text = payload(value, MAX_ENCODED);
    if (!text || memchr(text->str, 0, text->len))
        return NULL;
    /* Unlike raster alternatives, nbformat stores SVG as XML text. */
    if (g_str_equal(mime, "image/svg+xml")) {
        const char *s = text->str;
        if (g_str_has_prefix(s, "\xef\xbb\xbf"))
            s += 3;
        if (s[strspn(s, " \t\r\n")] != '<')
            return NULL;
        return g_string_free_to_bytes(g_steal_pointer(&text));
    }
    gsize n = 0;
    for (gsize j = 0; j < text->len; j++)
        if (!g_ascii_isspace(text->str[j]))
            text->str[n++] = text->str[j];
    if (!n || n % 4)
        return NULL;
    text->str[n] = 0;
    gsize len;
    g_autofree guchar *raw = g_base64_decode(text->str, &len);
    if (len < 8)
        return NULL;
    /* GLib ignores non-alphabet characters. Require canonical padding
     * and a matching raster signature before even invoking the loader. */
    gboolean png = g_str_equal(mime, "image/png") && !memcmp(raw, "\x89PNG\r\n\x1a\n", 8);
    gboolean gif = g_str_equal(mime, "image/gif") && (!memcmp(raw, "GIF87a", 6) || !memcmp(raw, "GIF89a", 6));
    gboolean jpeg = g_str_equal(mime, "image/jpeg") && !memcmp(raw, "\xff\xd8\xff", 3);
    if (!png && !gif && !jpeg)
        return NULL;
    g_autofree char *canonical = g_base64_encode(raw, len);
    if (!g_str_equal(canonical, text->str))
        return NULL;
    return g_bytes_new_take(g_steal_pointer(&raw), len);
}

static gboolean raster(Report *r, yyjson_val *data, const char *alt)
{
    static const char *const types[] = { "image/png", "image/apng", "image/gif", "image/jpeg", "image/svg+xml" };
    for (guint i = 0; i < G_N_ELEMENTS(types); i++) {
        if (!data || !r->png_left || !r->pixels_left || r->images >= 128 || g_get_monotonic_time() >= r->deadline)
            return FALSE;
        yyjson_val *value = yyjson_obj_get(data, types[i]);
        if (!value)
            continue;
        r->images++;
        const char *mime = g_str_equal(types[i], "image/apng") ? "image/png" : types[i];
        g_autoptr(GBytes) bytes = image_bytes(value, mime);
        if (!bytes)
            continue;
        g_autoptr(GdkTexture) texture = decode(r, bytes, mime);
        if (!alt || !*alt || strlen(alt) > 4096)
            alt = "Notebook image";
        if (texture && embed(r, texture, gdk_texture_get_width(texture), "plot", alt, strlen(alt)))
            return TRUE;
    }
    return FALSE;
}

typedef struct {
    Report *report;
    yyjson_val *attachments, *candidate;
    GString *content;
    guint depth, capture, events, references;
} Markdown;

typedef struct { const char *open, *close; } Tag;
static const Tag blocks[] = {
    [MD_BLOCK_DOC] = { "", "" }, [MD_BLOCK_QUOTE] = { "<blockquote>", "</blockquote>" },
    [MD_BLOCK_UL] = { "<ul>", "</ul>" }, [MD_BLOCK_OL] = { "<ol>", "</ol>" },
    [MD_BLOCK_LI] = { "<li>", "</li>" }, [MD_BLOCK_HR] = { "<hr>", "" },
    [MD_BLOCK_CODE] = { "<pre><code>", "</code></pre>" }, [MD_BLOCK_P] = { "<p>", "</p>" },
    [MD_BLOCK_TABLE] = { "<div class=\"table\"><table>", "</table></div>" },
    [MD_BLOCK_THEAD] = { "<thead>", "</thead>" }, [MD_BLOCK_TBODY] = { "<tbody>", "</tbody>" },
    [MD_BLOCK_TR] = { "<tr>", "</tr>" }, [MD_BLOCK_TH] = { "<th>", "</th>" },
    [MD_BLOCK_TD] = { "<td>", "</td>" },
};

static int enter_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    GString *html = md->report->html;
    if (++md->depth > 64 || ++md->events > 65536 || html->len > MAX_HTML)
        return 1;
    if (kind == MD_BLOCK_H) {
        g_string_append_printf(html, "<h%u>", ((MD_BLOCK_H_DETAIL *)detail)->level);
    } else if (kind == MD_BLOCK_OL) {
        g_string_append_printf(html, "<ol start=\"%u\">", ((MD_BLOCK_OL_DETAIL *)detail)->start);
    } else if (kind == MD_BLOCK_TH || kind == MD_BLOCK_TD) {
        MD_ALIGN align = ((MD_BLOCK_TD_DETAIL *)detail)->align;
        const char *cls = align == MD_ALIGN_RIGHT ? " class=\"right\"" :
                          align == MD_ALIGN_CENTER ? " class=\"center\"" : "";
        g_string_append_printf(html, "<%s%s>", kind == MD_BLOCK_TH ? "th" : "td", cls);
    } else {
        if ((guint)kind >= G_N_ELEMENTS(blocks) || !blocks[kind].open)
            return 1;
        g_string_append(html, blocks[kind].open);
        if (kind == MD_BLOCK_LI && ((MD_BLOCK_LI_DETAIL *)detail)->is_task)
            g_string_append(html, ((MD_BLOCK_LI_DETAIL *)detail)->task_mark == ' ' ? "☐ " : "☑ ");
    }
    return 0;
}

static int leave_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    md->depth--;
    if (kind == MD_BLOCK_H)
        g_string_append_printf(md->report->html, "</h%u>", ((MD_BLOCK_H_DETAIL *)detail)->level);
    else
        g_string_append(md->report->html, blocks[kind].close);
    return 0;
}

static yyjson_val *attachment(Markdown *md, MD_ATTRIBUTE src)
{
    static const char prefix[] = "attachment:";
    if (!md->attachments || src.size < sizeof prefix || src.size > 4096 ||
        memcmp(src.text, prefix, sizeof prefix - 1) || memchr(src.text, 0, src.size) || ++md->references > 128)
        return NULL;
    g_autofree char *name = g_strndup(src.text + sizeof prefix - 1, src.size - (sizeof prefix - 1));
    yyjson_val *bundle = yyjson_obj_get(md->attachments, name);
    if (bundle)
        return bundle;
    g_autofree char *decoded = g_uri_unescape_string(name, NULL);
    return decoded ? yyjson_obj_get(md->attachments, decoded) : NULL;
}

static const Tag spans[] = {
    [MD_SPAN_EM] = { "<em>", "</em>" }, [MD_SPAN_STRONG] = { "<strong>", "</strong>" },
    [MD_SPAN_CODE] = { "<code>", "</code>" }, [MD_SPAN_DEL] = { "<del>", "</del>" },
    [MD_SPAN_A] = { "", "" }, /* Keep link labels, never destinations. */
};

static int enter_span(MD_SPANTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (++md->depth > 64 || ++md->events > 65536 || md->report->html->len > MAX_HTML)
        return 1;
    if (md->capture)
        return 0;
    if (kind == MD_SPAN_IMG || kind == MD_SPAN_LATEXMATH || kind == MD_SPAN_LATEXMATH_DISPLAY) {
        md->capture = md->depth;
        g_string_truncate(md->content, 0);
        if (kind == MD_SPAN_IMG)
            md->candidate = attachment(md, ((MD_SPAN_IMG_DETAIL *)detail)->src);
        else
            g_string_append(md->content, kind == MD_SPAN_LATEXMATH ? "$" : "$$");
    } else {
        if ((guint)kind >= G_N_ELEMENTS(spans) || !spans[kind].open)
            return 1;
        g_string_append(md->report->html, spans[kind].open);
    }
    return 0;
}

static int leave_span(MD_SPANTYPE kind, void *detail, void *data)
{
    (void)detail;
    Markdown *md = data;
    GString *html = md->report->html;
    if (!md->capture) {
        g_string_append(html, spans[kind].close);
    } else if (md->depth == md->capture) {
        md->capture = 0;
        GString *text = md->content;
        if (kind == MD_SPAN_IMG) {
            if (!raster(md->report, md->candidate, text->str)) {
                g_string_append(html, "<span class=\"notice\">[Image omitted");
                if (text->len) {
                    g_string_append(html, ": ");
                    escape(html, text->str, text->len);
                }
                g_string_append(html, "]</span>");
            }
        } else {
            gboolean display = kind == MD_SPAN_LATEXMATH_DISPLAY;
            g_string_append(text, display ? "$$" : "$");
            if (!formula(md->report, text, display)) {
                g_string_append(html, display ? "<code class=\"display\">" : "<code>");
                escape(html, text->str, text->len);
                g_string_append(html, "</code>");
            }
        }
    }
    md->depth--;
    return 0;
}

static int text_event(MD_TEXTTYPE kind, const char *text, MD_SIZE len, void *data)
{
    Markdown *md = data;
    GString *html = md->report->html;
    if (++md->events > 65536 || html->len > MAX_HTML)
        return 1;
    if (kind == MD_TEXT_NULLCHAR) {
        text = "␀";
        len = strlen(text);
    }
    if (md->capture) {
        g_string_append_len(md->content, text, len);
    } else if (kind == MD_TEXT_BR) {
        g_string_append(html, "<br>");
    } else if (kind == MD_TEXT_ENTITY && len && *text == '&') {
        /* Character references are text, not tags. Keep the leading & only
         * in this text-node context, never in an attribute. */
        g_string_append_c(html, '&');
        escape(html, text + 1, len - 1);
    } else {
        escape(html, text, len);
    }
    return 0;
}

static void markdown(Report *r, const GString *source, yyjson_val *attachments)
{
    static const MD_PARSER parser = {
        .flags = MD_FLAG_NOHTML | MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH | MD_FLAG_LATEXMATHSPANS,
        .enter_block = enter_block, .leave_block = leave_block,
        .enter_span = enter_span, .leave_span = leave_span, .text = text_event,
    };
    g_autoptr(GString) content = g_string_new(NULL);
    Markdown md = { .report = r, .attachments = attachments, .content = content };
    gsize start = r->html->len;
    if (source->len > MAX_MARKDOWN || md_parse(source->str, source->len, &parser, &md)) {
        g_string_truncate(r->html, start);
        g_string_append(r->html, "<p class=\"notice\">Markdown shown as text</p><pre><code>");
        escape(r->html, source->str, source->len);
        g_string_append(r->html, "</code></pre>");
    }
}

static void literal(GString *html, const IocBlock *block)
{
    if (!*block->text) {
        g_string_append(html, "<p class=\"notice\">[No static representation");
        size_t i, n;
        yyjson_val *key, *value;
        yyjson_obj_foreach(block->data, i, n, key, value) {
            if (i == 5) {
                g_string_append(html, ", …");
                break;
            }
            g_string_append(html, i ? ", " : ": ");
            if (yyjson_get_len(key) <= 128)
                escape(html, yyjson_get_str(key), yyjson_get_len(key));
            else
                g_string_append_c(html, '?');
        }
        g_string_append(html, "]</p>");
        return;
    }
    g_string_append(html, "<pre class=\"output\"><samp>");
    guint pos = 0;
    for (guint i = 0; block->spans && i < block->spans->len; i++) {
        const IocSpan *span = &g_array_index(block->spans, IocSpan, i);
        escape(html, block->text + pos, span->start - pos);
        g_string_append_printf(html, "<span class=\"c%u\">", span->foreground);
        if (span->bold)
            g_string_append(html, "<b>");
        escape(html, block->text + span->start, span->end - span->start);
        if (span->bold)
            g_string_append(html, "</b>");
        g_string_append(html, "</span>");
        pos = span->end;
    }
    escape(html, block->text + pos, strlen(block->text + pos));
    g_string_append(html, "</samp></pre>");
}

static void output(Report *r, const IocBlock *block)
{
    yyjson_val *data = block->data;
    if (raster(r, data, block->text))
        return;
    g_autoptr(GString) tex = payload(yyjson_obj_get(data, "text/latex"), IOC_TEX_LIMIT);
    if (tex && formula(r, tex, TRUE))
        return;
    /* Never interpret a selected plain/JSON fallback or a truncated prefix
     * as Markdown just because the bundle also advertises Markdown. */
    if (!tex && !yyjson_obj_get(data, "text/html") && !yyjson_obj_get(data, "application/json")) {
        g_autoptr(GString) md = payload(yyjson_obj_get(data, "text/markdown"), strlen(block->text));
        if (md && md->len == strlen(block->text) && !memcmp(md->str, block->text, md->len)) {
            markdown(r, md, NULL);
            return;
        }
    }
    if (tex && !memchr(tex->str, 0, tex->len) && !g_str_equal(tex->str, block->text)) {
        g_string_append(r->html, "<code class=\"display\">");
        escape(r->html, tex->str, tex->len);
        g_string_append(r->html, "</code>");
    }
    literal(r->html, block);
}

static void cell_report(Report *r, const IocCell *cell, guint number, gboolean include_code)
{
    const char *kind = ioc_cell_kind(cell);
    gboolean code = g_str_equal(kind, "code");
    if (code && !include_code && !ioc_cell_output_count(cell))
        return;
    GString *html = r->html;
    const GString *source = ioc_cell_source(cell);
    g_string_append(html, "<section>");
    if (code) {
        g_string_append_printf(html, "<div class=\"label\">Cell %u", number);
        guint64 count;
        if (ioc_cell_execution_count(cell, &count))
            g_string_append_printf(html, " · Execution %" G_GUINT64_FORMAT, count);
        g_string_append(html, "</div>");
        if (include_code) {
            g_string_append(html, "<pre><code>");
            escape(html, source->str, source->len);
            g_string_append(html, "</code></pre>");
        }
        g_autoptr(GPtrArray) results = ioc_output_saved_blocks(ioc_cell_outputs(cell));
        for (guint i = 0; i < results->len && html->len <= MAX_HTML; i++)
            output(r, g_ptr_array_index(results, i));
    } else if (g_str_equal(kind, "markdown")) {
        markdown(r, source, ioc_cell_attachments(cell));
    } else if (g_str_equal(kind, "raw")) {
        g_string_append(html, "<pre><code>");
        escape(html, source->str, source->len);
        g_string_append(html, "</code></pre>");
    } else {
        g_string_append_printf(html, "<p class=\"notice\">[Unsupported cell %u]</p>", number);
    }
    g_string_append(html, "</section>\n");
}

char *ioc_report_html(const IocNotebook *snapshot, gboolean include_code, GError **error)
{
    g_autoptr(GString) html = g_string_new(NULL);
    Report r = { .html = html, .pixels_left = 64 * 1024 * 1024, .png_left = 32 * 1024 * 1024,
                 .deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND };
    begin_report(html, snapshot, include_code);
    gsize start = html->len;
    for (guint i = 0; i < ioc_notebook_count(snapshot) && html->len <= MAX_HTML; i++)
        cell_report(&r, ioc_notebook_cell(snapshot, i), i + 1, include_code);
    if (html->len == start)
        g_string_append(html, "<p class=\"notice\">No visible cells in this report.</p>");
    g_string_append(html, "</main>\n<footer>Static report · Committed outputs only. Long outputs may be shortened."
                          "</footer></body></html>\n");
    if (html->len > MAX_HTML) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The HTML report exceeds the 64 MiB limit.");
        return NULL;
    }
    return g_string_free(g_steal_pointer(&html), FALSE);
}

IocWriteResult ioc_report_write(const IocNotebook *snapshot, GFile *destination,
                                gboolean include_code, GError **error)
{
    g_autofree char *path = g_file_is_native(destination) ? g_file_get_path(destination) : NULL;
    const char *suffix = path ? strrchr(path, '.') : NULL;
    if (!suffix || g_ascii_strcasecmp(suffix, ".html")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a new local file ending in .html.");
        return IOC_WRITE_FAILED;
    }
    g_autofree char *html = ioc_report_html(snapshot, include_code, error);
    if (!html)
        return IOC_WRITE_FAILED;
    return ioc_write_atomic(path, html, NULL, error);
}
