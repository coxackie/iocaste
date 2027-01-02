#include "report.h"
#include "mesh.h"
#include "output.h"
#include "pdf.h"
#include "report-markdown.h"
#include "report-static.h"
#include "tex.h"
#include "text-attrs.h"
#include <errno.h>
#include <string.h>

#define MAX_HTML (64 * 1024 * 1024)

typedef struct {
    GString *html, *css;
    IocPdf *pdf;
    IocReportMedia media;
    gsize png_left;
} Report;

/* Only this stylesheet plus integer metrics from the renderer are authorized
 * by the CSP. No notebook text enters a URL, CSS declaration or tag name. */
static const char style[] =
    ":root{color-scheme:light dark;--paper:#fff;--ink:#222226;--dim:#5e6268;--line:#dedfe3;"
    "--panel:#f5f6f8;--accent:#175da8;--red:#b1252c;--green:#167244;--gold:#905500;--purple:#833da1;--teal:#006970}"
    "body{max-width:52rem;margin:auto;padding:2rem clamp(1rem,5vw,4rem);background:var(--paper);color:var(--ink);"
    "font:1.05rem/1.65 system-ui,sans-serif;overflow-wrap:anywhere}"
    "header,footer,.label,.notice{color:var(--dim);font-size:.86rem}header{border-bottom:1px solid var(--line);padding-bottom:1rem}"
    "header strong{display:block;font-size:1.3rem;color:var(--ink)}footer{border-top:1px solid var(--line);padding-top:1rem}"
    "section{margin:1.8rem 0}section>.notice{display:block}h1,h2,h3,h4,h5,h6{line-height:1.25;margin:1.4em 0 .5em;break-after:avoid}"
    "h1{font-size:2rem}h2{font-size:1.55rem}h3{font-size:1.25rem}p{margin:.85em 0}"
    "hr{border:0;border-top:1px solid var(--line)}blockquote{margin:1rem 0;border-left:3px solid var(--accent);padding-left:1rem}"
    "pre,code,samp,.label{font-family:ui-monospace,monospace}code{background:var(--panel);padding:.1em .25em;border-radius:.25em}"
    "pre{font-size:.91rem;line-height:1.5;white-space:pre-wrap;tab-size:4;border-radius:.6rem;padding:.85rem 1rem;"
    "margin:.45rem 0;background:var(--panel)}pre code{padding:0}.label{color:var(--accent);break-after:avoid}"
    ".output{border-left:3px solid var(--line);border-radius:0;background:none;padding-block:.35rem}"
    ".table{overflow:auto}table{border-collapse:collapse;font-variant-numeric:tabular-nums;text-align:left}"
    "th,td{border-bottom:1px solid var(--line);padding:.35em .8em}th,tr:nth-child(even){background:var(--panel)}"
    ".resource caption{text-align:left;caption-side:bottom}.resource th,.resource td{white-space:break-spaces}"
    ".right{text-align:right}.center{text-align:center}img{max-width:100%;height:auto;vertical-align:middle;break-inside:avoid}"
    /* Lower the bottom edge by the descent. If max-width shrinks the image,
     * give back the unused descent as margin: percentages here track the
     * containing width, whereas vertical-align percentages track line height. */
    "img.math:not(.display){--unit:1px;vertical-align:calc(-1 * var(--d) * var(--unit));"
    "margin-bottom:max(0px,(var(--unit) - 100% / var(--w)) * var(--d))}"
    ".plot{background:white}.display,.plot{display:block;margin:1em auto;text-align:center}.display{white-space:pre-wrap}"
    ".c31{color:var(--red)}.c32{color:var(--green)}.c33{color:var(--gold)}.c34{color:var(--accent)}.c35{color:var(--purple)}.c36{color:var(--teal)}"
    "@media screen and (prefers-color-scheme:dark){:root{--paper:#202124;--ink:#f2f2f3;--dim:#b9bdc3;--line:#45474d;"
    "--panel:#2c2e33;--accent:#87bcfa;--red:#ff9595;--green:#75dc9d;--gold:#f6be70;--purple:#df9fff;--teal:#75d6de}"
    "img.math{filter:invert(1)}}@media print{:root{color-scheme:light}body{padding:0;font-size:11pt}pre{font-size:9pt}"
    ".table{overflow:visible}table{max-width:100%}tr{break-inside:avoid}img{max-height:85vh;object-fit:contain}"
    "img.math:not(.display){--unit:min(1px,85vh / var(--h))}}";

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

static char *report_head(const GString *css)
{
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(checksum, (const guchar *)css->str, css->len);
    guchar digest[32];
    gsize len = sizeof digest;
    g_checksum_get_digest(checksum, digest, &len);
    g_autofree char *hash = g_base64_encode(digest, len);
    return g_strdup_printf("<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
        "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; base-uri 'none'; "
        "form-action 'none'; script-src 'none'; img-src data:; style-src 'sha256-%s'\">\n"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><style>%s</style>", hash, css->str);
}

static void begin_report(GString *html, const IocReportOptions *options, const char *name, guint count)
{
    g_string_append(html, "<title>");
    escape(html, name, strlen(name));
    g_string_append(html, " · Iocaste</title></head>\n<body><header><strong>");
    escape(html, name, strlen(name));
    g_string_append(html, "</strong>");
    if (options->author && *options->author) {
        escape(html, options->author, strlen(options->author));
        g_string_append(html, "<br>");
    }
    const char *mode = options->content == IOC_REPORT_RESULTS ? "Results only" :
                       options->content == IOC_REPORT_ALL ? "Code inputs included" : "Code inputs omitted";
    g_string_append_printf(html, "Iocaste · %u %s · %s</header>\n<main>\n", count, count == 1 ? "cell" : "cells", mode);
}

static gboolean embed(Report *r, GdkTexture *texture, guint width, const char *classes,
                      const char *alt, gsize len)
{
    g_autoptr(GBytes) png = gdk_texture_save_to_png_bytes(texture);
    if (!png || !g_bytes_get_size(png) || g_bytes_get_size(png) > r->png_left ||
        r->html->len + r->css->len + 4 * ((g_bytes_get_size(png) + 2) / 3) + 6 * len + 128 > MAX_HTML)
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

static gboolean active(Report *r)
{
    return r->pdf ? ioc_pdf_ok(r->pdf) :
           r->html->len + r->css->len <= MAX_HTML && !g_cancellable_is_cancelled(r->media.cancel);
}

static void notice(Report *r, const char *text)
{
    if (!text)
        return;
    if (r->pdf) {
        ioc_pdf_text(r->pdf, text, IOC_PDF_NOTE, 0, 0, NULL);
    } else {
        g_string_append(r->html, "<span class=\"notice\">");
        escape(r->html, text, strlen(text));
        g_string_append(r->html, "</span>");
    }
}

static gboolean raster(Report *r, yyjson_val *data, const char *alt, const char *label)
{
    IocFigure figure;
    if (!r->pdf && !r->png_left)
        return FALSE;
    double width = r->pdf ? r->pdf->width : 0;
    gboolean saved = ioc_report_image(&r->media, data, width, &figure);
    if (!saved && (!r->media.slides || !ioc_report_plot(&r->media, data, width, &figure)))
        return FALSE;
    g_autoptr(GdkTexture) texture = figure.texture;
    const char *note = saved ? ioc_report_static_note(data, TRUE, figure.animation) : "Plotly: initial view only.";
    if (r->pdf) {
        ioc_pdf_figure(r->pdf, &figure, label, note);
        return TRUE;
    }
    if (!*alt || strlen(alt) > 4096)
        alt = "Notebook image";
    if (!embed(r, texture, figure.width, "plot", alt, strlen(alt)))
        return FALSE;
    notice(r, note);
    return TRUE;
}

static gboolean formula(Report *r, const GString *tex, gboolean display)
{
    IocFigure figure;
    if ((!r->pdf && !r->png_left) || !ioc_report_math(&r->media, tex, display, r->pdf ? r->pdf->width : 0, &figure))
        return FALSE;
    g_autoptr(GdkTexture) texture = figure.texture;
    if (r->pdf) {
        ioc_pdf_figure(r->pdf, &figure, NULL, NULL);
        return TRUE;
    }
    if (display)
        return embed(r, texture, figure.width, "math display", tex->str, tex->len);

    /* One rule per successful inline image, bounded by the formula attempt limit. */
    guint id = r->media.formulas;
    char classes[24];
    g_snprintf(classes, sizeof classes, "math m%u", id);
    if (!embed(r, texture, figure.width, classes, tex->str, tex->len))
        return FALSE;
    g_string_append_printf(r->css, ".m%u{--d:%u;--w:%u;--h:%u}", id,
                           (guint)(figure.height - figure.baseline), (guint)figure.width, (guint)figure.height);
    return TRUE;
}

typedef struct {
    Report *report;
    yyjson_val *attachments, *candidate;
    GString *content;
    IocReportRow row;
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
    if (++md->depth > MAX_DEPTH || ++md->events > MAX_EVENTS || !active(md->report))
        return 1;
    ioc_report_row_enter(&md->row, kind);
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
    if (kind == MD_BLOCK_TR && !ioc_report_row_complete(&md->row))
        return 1;
    if (kind == MD_BLOCK_H)
        g_string_append_printf(md->report->html, "</h%u>", ((MD_BLOCK_H_DETAIL *)detail)->level);
    else
        g_string_append(md->report->html, blocks[kind].close);
    return 0;
}

static yyjson_val *attachment(Markdown *md, MD_ATTRIBUTE src)
{
    return ++md->references <= 128 ? ioc_report_attachment(md->attachments, src.text, src.size) : NULL;
}

static const Tag spans[] = {
    [MD_SPAN_EM] = { "<em>", "</em>" }, [MD_SPAN_STRONG] = { "<strong>", "</strong>" },
    [MD_SPAN_CODE] = { "<code>", "</code>" }, [MD_SPAN_DEL] = { "<del>", "</del>" },
    [MD_SPAN_A] = { "", "" }, /* Keep link labels, never destinations. */
};

static int enter_span(MD_SPANTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (++md->depth > MAX_DEPTH || ++md->events > MAX_EVENTS || !active(md->report))
        return 1;
    if (kind == MD_SPAN_IMG || kind == MD_SPAN_A) {
        MD_ATTRIBUTE dest = kind == MD_SPAN_IMG ? ((MD_SPAN_IMG_DETAIL *)detail)->src : ((MD_SPAN_A_DETAIL *)detail)->href;
        ioc_report_row_mark(&md->row, dest.text, dest.size, TRUE);
    }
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
            if (!raster(md->report, md->candidate, text->str, NULL)) {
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
    if (++md->events > MAX_EVENTS || !active(md->report))
        return 1;
    ioc_report_row_mark(&md->row, text, len, FALSE);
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
    if (r->pdf) {
        ioc_pdf_markdown(r->pdf, source, attachments);
        return;
    }
    static const MD_PARSER parser = {
        .flags = REPORT_MARKDOWN_FLAGS,
        .enter_block = enter_block, .leave_block = leave_block,
        .enter_span = enter_span, .leave_span = leave_span, .text = text_event,
    };
    g_autoptr(GString) content = g_string_new(NULL);
    Markdown md = { .report = r, .attachments = attachments, .content = content, .row.source = source };
    gsize start = r->html->len, css_start = r->css->len;
    if (source->len > MAX_MARKDOWN || md_parse(source->str, source->len, &parser, &md)) {
        if (g_cancellable_is_cancelled(r->media.cancel))
            return;
        g_string_truncate(r->html, start);
        g_string_truncate(r->css, css_start);
        g_string_append(r->html, "<p class=\"notice\">Markdown shown as text</p><pre><code>");
        escape(r->html, source->str, source->len);
        g_string_append(r->html, "</code></pre>");
    }
}

/* HTML normalizes literal CR and CRLF to LF before parsing character references. */
static void escape_cell(GString *html, const char *text)
{
    while (*text && html->len <= MAX_HTML) {
        gsize len = strcspn(text, "\r");
        escape(html, text, len);
        if (!text[len])
            break;
        g_string_append(html, "&#13;");
        text += len + 1;
    }
}

static gboolean resource_table(Report *r, const IocBlock *block)
{
    yyjson_val *data = ioc_table_data(block->record);
    /* Never substitute a partial or rounded table for a missing text or JSON value. */
    if (yyjson_obj_get(data, "application/json") ||
        (block->truncated && (yyjson_obj_get(data, "text/plain") || yyjson_obj_get(data, "text/csv") ||
                              yyjson_obj_get(data, "text/markdown") || yyjson_obj_get(data, "text/latex"))))
        return FALSE;
    g_autoptr(IocTable) table = ioc_table_parse(data, IOC_TABLE_RESOURCE);
    if (!table)
        return FALSE;
    if (r->pdf) {
        ioc_pdf_table(r->pdf, table);
        return TRUE;
    }
    GString *html = r->html;
    g_string_append_printf(html, "<div class=\"table resource\" role=\"region\" aria-label=\"Data Resource\" tabindex=\"0\">"
        "<table><caption class=\"notice\">%u %s supplied · Data may be partial or rounded</caption><thead><tr>",
        table->rows, table->rows == 1 ? "row" : "rows");
    for (guint col = 0; col < table->columns; col++) {
        g_string_append(html, "<th scope=\"col\">");
        escape(html, table->titles[col], strlen(table->titles[col]));
        g_string_append(html, "</th>");
    }
    g_string_append(html, "</tr></thead><tbody>");
    for (guint row = 0; row < table->rows && active(r); row++) {
        g_string_append(html, "<tr>");
        for (guint col = 0; col < table->columns; col++) {
            const IocTableCell *cell = ioc_table_cell(table, row, col);
            if (cell->type == IOC_TABLE_NULL) {
                g_string_append(html, "<td aria-label=\"Null value\"><em>Null</em></td>");
            } else {
                g_string_append(html, "<td>");
                escape_cell(html, cell->text);
                g_string_append(html, "</td>");
            }
        }
        g_string_append(html, "</tr>");
    }
    g_string_append(html, "</tbody></table></div>");
    return TRUE;
}


static void pdf_literal(IocPdf *pdf, const IocBlock *block)
{
    static const guint colors[] = { 0xb1252c, 0x167244, 0x905500, 0x175da8, 0x833da1, 0x006970 };
    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    for (guint i = 0; block->spans && i < block->spans->len; i++) {
        const IocSpan *span = &g_array_index(block->spans, IocSpan, i);
        if (span->bold)
            ioc_add_attr(attrs, span->start, span->end, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        if (span->foreground >= 31 && span->foreground <= 36) {
            guint rgb = colors[span->foreground - 31];
            ioc_add_attr(attrs, span->start, span->end,
                         pango_attr_foreground_new((rgb >> 16) * 257, (rgb >> 8 & 255) * 257, (rgb & 255) * 257));
        }
    }
    ioc_pdf_text(pdf, block->text, IOC_PDF_OUTPUT, 0, 0, attrs);
}

static void literal(Report *r, const IocBlock *block)
{
    if (!*block->text) {
        g_autofree char *message = ioc_output_notice(block->data, "No static representation");
        notice(r, message);
        return;
    }
    if (r->pdf) {
        pdf_literal(r->pdf, block);
        return;
    }
    GString *html = r->html;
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

static void output(Report *r, const IocBlock *block, const char *label)
{
    yyjson_val *data = block->data;
    if (raster(r, data, block->text, label))
        return;
    if (label)
        ioc_pdf_text(r->pdf, label, IOC_PDF_LABEL, 0, 0, NULL);
    if (r->media.slides && yyjson_is_obj(yyjson_obj_get(data, IOC_MESH_MIME)))
        notice(r, "Plotly: figure unavailable for this slide.");
    else
        notice(r, ioc_report_static_note(data, FALSE, FALSE));
    g_autoptr(GString) tex = ioc_report_payload(yyjson_obj_get(data, "text/latex"), IOC_TEX_LIMIT);
    if (tex && formula(r, tex, TRUE))
        return;
    if (r->media.slides) {
        g_autoptr(IocTable) table = ioc_table_slide(block->record);
        if (table)
            ioc_pdf_table(r->pdf, table);
        else
            literal(r, block);
        return;
    }
    /* Never reinterpret a selected plain/JSON alternative or a truncated
     * prefix as Markdown just because the bundle also advertises Markdown. */
    if (!tex && !block->truncated && !yyjson_obj_get(data, "text/html") && !yyjson_obj_get(data, "application/json")) {
        gsize len = strlen(block->text);
        g_autoptr(GString) md = ioc_report_payload(yyjson_obj_get(data, "text/markdown"), len);
        if (md && md->len == len && !memcmp(md->str, block->text, len)) {
            markdown(r, md, NULL);
            return;
        }
    }
    if (tex && !memchr(tex->str, 0, tex->len) && !g_str_equal(tex->str, block->text)) {
        if (r->pdf) {
            ioc_pdf_text(r->pdf, tex->str, IOC_PDF_CODE, 0, 0, NULL);
        } else {
            g_string_append(r->html, "<code class=\"display\">");
            escape(r->html, tex->str, tex->len);
            g_string_append(r->html, "</code>");
        }
        if (!*block->text)
            return;
    } else if (!*block->text && resource_table(r, block)) {
        return;
    }
    literal(r, block);
}

static void code(Report *r, const GString *source)
{
    if (r->pdf) {
        ioc_pdf_source(r->pdf, source);
    } else {
        g_string_append(r->html, "<pre><code>");
        escape(r->html, source->str, source->len);
        g_string_append(r->html, "</code></pre>");
    }
}

static gboolean cell_report(Report *r, const IocCell *cell, guint number, IocReportContent content)
{
    const char *kind = ioc_cell_kind(cell);
    gboolean input = g_str_equal(kind, "code");
    if (input ? content != IOC_REPORT_ALL && !ioc_cell_output_count(cell) : content == IOC_REPORT_RESULTS)
        return FALSE;
    GString *html = r->html;
    const GString *source = ioc_cell_source(cell);
    if (html)
        g_string_append(html, "<section>");
    if (input) {
        g_autoptr(GString) label = g_string_new(NULL);
        g_string_printf(label, "Cell %u", number);
        guint64 count;
        if (ioc_cell_execution_count(cell, &count))
            g_string_append_printf(label, " · Execution %" G_GUINT64_FORMAT, count);
        g_autoptr(GPtrArray) results = ioc_output_report_blocks(ioc_cell_outputs(cell));
        gboolean with_source = content == IOC_REPORT_ALL && source->len;
        const char *pending = NULL;
        if (html)
            g_string_append_printf(html, "<div class=\"label\">%s</div>", label->str);
        else if (with_source || !results->len)
            ioc_pdf_text(r->pdf, label->str, IOC_PDF_LABEL, 0, 0, NULL);
        else
            pending = label->str;
        if (with_source)
            code(r, source);
        for (guint i = 0; i < results->len && active(r); i++)
            output(r, g_ptr_array_index(results, i), i ? NULL : pending);
    } else if (g_str_equal(kind, "markdown")) {
        markdown(r, source, ioc_cell_attachments(cell));
    } else if (g_str_equal(kind, "raw")) {
        code(r, source);
    } else {
        g_autofree char *message = g_strdup_printf("[Unsupported cell %u]", number);
        notice(r, message);
    }
    if (html)
        g_string_append(html, "</section>\n");
    return TRUE;
}

static void slide_item(Report *r, const IocNotebook *book, const IocDeckItem *item)
{
    const IocCell *cell = ioc_notebook_cell(book, item->cell);
    r->pdf->cell = item->cell + 1;
    if (item->source) {
        const GString *source = ioc_cell_source(cell);
        if (g_str_equal(ioc_cell_kind(cell), "markdown"))
            markdown(r, source, ioc_cell_attachments(cell));
        else
            code(r, source);
    }
    if (item->outputs && active(r)) {
        g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(ioc_cell_outputs(cell));
        if (!blocks->len)
            notice(r, "[No static preview]");
        for (guint i = 0; i < blocks->len && active(r); i++)
            output(r, blocks->pdata[i], NULL);
    }
}

static GBytes *slide_pdf(Report *r, const IocNotebook *book, const IocSlidePdf *slides, GError **error)
{
    g_autoptr(IocDeck) deck = ioc_deck_new(book, slides->levels, slides->depth, slides->headings, slides->code, error);
    if (!deck)
        return NULL;
    if ((slides->handout ? deck->n_slides : deck->n_steps) > IOC_PDF_MAX_PAGES) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The PDF exceeds the 2,000 page limit.");
        return NULL;
    }
    r->media.slides = TRUE;
    for (guint i = 0; i < deck->n_slides && active(r); i++) {
        const IocDeckSlide *slide = &deck->slides[i];
        guint next = slide->begin;
        /* A handout records the entire slide in a single step. Even a step
         * without any items needs its own page in a presentation. */
        guint first = slides->handout ? slide->end_step - 1 : slide->begin_step;
        for (guint k = first; k < slide->end_step && active(r); k++) {
            ioc_pdf_begin_step(r->pdf);
            while (next < deck->steps[k].end && active(r))
                slide_item(r, book, &deck->items[next++]);
            ioc_pdf_end_step(r->pdf, k + 1 == slide->end_step);
        }
    }
    return ioc_pdf_finish(r->pdf, error);
}

static gboolean valid_options(const IocReportOptions *o, guint n)
{
    if (!o || (guint)o->format > IOC_REPORT_HTML || (guint)o->content > IOC_REPORT_RESULTS ||
        (guint)o->paper > IOC_PAPER_LETTER || (o->margin_mm && (o->margin_mm < 10 || o->margin_mm > 35)) ||
        (o->title && !g_utf8_validate(o->title, -1, NULL)) || (o->author && !g_utf8_validate(o->author, -1, NULL)) ||
        (o->indices != NULL) != (o->count != 0) || o->count > n)
        return FALSE;
    const IocSlidePdf *s = o->slides;
    if (s) {
        if (o->format != IOC_REPORT_PDF || o->indices || o->content != IOC_REPORT_ALL ||
            s->count != n || (n && !s->levels) || s->depth < 1 || s->depth > 6 ||
            (guint)s->code > IOC_DECK_CODE_AND_RESULTS)
            return FALSE;
        for (guint i = 0; i < n; i++)
            if (s->levels[i] > 6)
                return FALSE;
    }
    for (guint i = 0; i < o->count; i++)
        if (o->indices[i] >= n || (i && o->indices[i] <= o->indices[i - 1]))
            return FALSE;
    return TRUE;
}

GBytes *ioc_report_render(const IocNotebook *snapshot, const IocReportOptions *options,
                          GCancellable *cancel, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return NULL;
    guint n = ioc_notebook_count(snapshot);
    if (!valid_options(options, n)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid report options or cell selection.");
        return NULL;
    }
    guint count = options->indices ? options->count : n;
    const char *path = ioc_notebook_path(snapshot);
    g_autofree char *base = path ? g_filename_display_basename(path) : NULL;
    const char *title = options->title && *options->title ? options->title : base ? base : "Untitled Notebook";
    Report r = { .png_left = 32 * 1024 * 1024 };
    ioc_report_media_init(&r.media, cancel);
    g_autoptr(GString) html = NULL;
    g_autoptr(GString) css = NULL;
    g_autoptr(IocPdf) pdf = NULL;
    if (options->format == IOC_REPORT_PDF) {
        r.pdf = pdf = ioc_pdf_new(options, title, &r.media);
        if (options->slides)
            return slide_pdf(&r, snapshot, options->slides, error);
    } else {
        r.html = html = g_string_new(NULL);
        r.css = css = g_string_new(style);
        begin_report(html, options, title, count);
    }
    gboolean visible = FALSE;
    for (guint i = 0; i < count && active(&r); i++) {
        guint index = options->indices ? options->indices[i] : i;
        visible |= cell_report(&r, ioc_notebook_cell(snapshot, index), index + 1, options->content);
    }
    if (!visible && active(&r))
        notice(&r, "No visible cells in this report.");
    if (pdf)
        return ioc_pdf_finish(pdf, error);
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return NULL;
    g_string_append(html, "</main>\n<footer>Static report · Committed outputs only. Long outputs may be shortened."
                          "</footer></body></html>\n");
    g_autofree char *head = report_head(css);
    if (html->len + strlen(head) > MAX_HTML) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The HTML report exceeds the 64 MiB limit.");
        return NULL;
    }
    g_string_prepend(html, head);
    return g_string_free_to_bytes(g_steal_pointer(&html));
}

static const char *report_path(GFile *destination, const char *ext, GError **error)
{
    const char *path = g_file_is_native(destination) ? g_file_peek_path(destination) : NULL;
    const char *suffix = path ? strrchr(path, '.') : NULL;
    if (!suffix || g_ascii_strcasecmp(suffix, ext)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a local file ending in %s.", ext);
        return NULL;
    }
    return path;
}

static gboolean check_source(const IocNotebook *snapshot, const struct stat *target, GError **error)
{
    const char *source = ioc_notebook_path(snapshot);
    if (!source)
        return TRUE;
    /* Open follows symlinks. Losing the alias does not mean its target is safe to replace. */
    struct stat book;
    if (stat(source, &book) < 0) {
        int code = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code),
                    "Cannot verify the notebook file: %s. Choose a new name for the report.", g_strerror(code));
        return FALSE;
    }
    if (!S_ISREG(book.st_mode)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE,
                            "The notebook path no longer names a regular file. Choose a new name for the report.");
        return FALSE;
    }
    if (ioc_notebook_is_source(snapshot, target) ||
        (book.st_dev == target->st_dev && book.st_ino == target->st_ino)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a file other than the notebook.");
        return FALSE;
    }
    return TRUE;
}

gboolean ioc_report_pdf_candidate(const IocNotebook *snapshot, GFile *destination,
                                  struct stat *candidate, GError **error)
{
    const char *path = report_path(destination, ".pdf", error);
    if (!path)
        return FALSE;
    if (lstat(path, candidate) < 0) {
        int code = errno;
        if (code != ENOENT)
            g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code), "Checking %s: %s", path, g_strerror(code));
        return FALSE;
    }
    if (!S_ISREG(candidate->st_mode) || candidate->st_nlink != 1 || !(candidate->st_mode & 0222)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                    "Refusing to replace a link, non-regular or read-only file: %s", path);
        return FALSE;
    }
    return check_source(snapshot, candidate, error);
}

IocWriteResult ioc_report_publish(const IocNotebook *snapshot, GFile *destination,
                                  const IocReportOptions *options, GCancellable *cancel, GError **error)
{
    gboolean pdf = options && options->format == IOC_REPORT_PDF;
    const char *path = report_path(destination, pdf ? ".pdf" : ".html", error);
    const struct stat *selected = pdf ? options->confirmed_pdf : NULL;
    if (!path || g_cancellable_set_error_if_cancelled(cancel, error) ||
        (selected && !check_source(snapshot, selected, error)))
        return IOC_WRITE_FAILED;
    g_autoptr(GBytes) bytes = ioc_report_render(snapshot, options, cancel, error);
    /* The source path can also disappear or be redirected during rendering. */
    if (!bytes || (selected && !check_source(snapshot, selected, error)) ||
        g_cancellable_set_error_if_cancelled(cancel, error))
        return IOC_WRITE_FAILED;
    return ioc_write_bytes(path, bytes, selected, error);
}

char *ioc_report_html(const IocNotebook *snapshot, gboolean include_code, GError **error)
{
    IocReportOptions options = { .format = IOC_REPORT_HTML, .content = include_code ? IOC_REPORT_ALL : IOC_REPORT_NO_CODE };
    g_autoptr(GBytes) bytes = ioc_report_render(snapshot, &options, NULL, error);
    return bytes ? g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes)) : NULL;
}

IocWriteResult ioc_report_write(const IocNotebook *snapshot, GFile *destination,
                                gboolean include_code, GError **error)
{
    IocReportOptions options = { .format = IOC_REPORT_HTML, .content = include_code ? IOC_REPORT_ALL : IOC_REPORT_NO_CODE };
    return ioc_report_publish(snapshot, destination, &options, NULL, error);
}
