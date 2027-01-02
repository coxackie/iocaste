#include "pdf.h"

#include <cairo-pdf.h>
#include <math.h>
#include <string.h>

#define MAX_PDF (64u * 1024 * 1024)

#define WINDOW 4096u
#define MM (72.0 / 25.4)
#define INK 0x182b38
#define DIM 0x496278
#define TEAL 0x006765

static gboolean fail(IocPdf *pdf, GIOErrorEnum code, const char *message)
{
    if (!pdf->error)
        g_set_error_literal(&pdf->error, G_IO_ERROR, code, message);
    return FALSE;
}

static gboolean active(IocPdf *pdf)
{
    return !pdf->error && pdf->bytes &&
           !(pdf->media && g_cancellable_set_error_if_cancelled(pdf->media->cancel, &pdf->error));
}

static gboolean check(IocPdf *pdf, cairo_status_t status)
{
    if (status == CAIRO_STATUS_SUCCESS)
        return TRUE;
    if (!pdf->error)
        g_set_error(&pdf->error, G_IO_ERROR, G_IO_ERROR_FAILED, "PDF: %s", cairo_status_to_string(status));
    return FALSE;
}

gboolean ioc_pdf_ok(IocPdf *pdf)
{
    return active(pdf) && check(pdf, cairo_status(pdf->cr)) && check(pdf, cairo_surface_status(pdf->surface));
}

static cairo_status_t write_pdf(void *data, const unsigned char *bytes, unsigned length)
{
    IocPdf *pdf = data;
    if (!active(pdf))
        return CAIRO_STATUS_WRITE_ERROR;
    if (length > MAX_PDF - pdf->bytes->len) {
        fail(pdf, G_IO_ERROR_NO_SPACE, "The PDF exceeds the 64 MiB limit.");
        return CAIRO_STATUS_WRITE_ERROR;
    }
    g_byte_array_append(pdf->bytes, bytes, length);
    return CAIRO_STATUS_SUCCESS;
}

static void paint(IocPdf *pdf, GdkTexture *texture, double x, double y, double width, double height)
{
    if (!ioc_pdf_ok(pdf))
        return;
    int w = gdk_texture_get_width(texture), h = gdk_texture_get_height(texture);
    cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (check(pdf, cairo_surface_status(image))) {
        gdk_texture_download(texture, cairo_image_surface_get_data(image), cairo_image_surface_get_stride(image));
        cairo_surface_mark_dirty(image);
        cairo_save(pdf->cr);
        cairo_translate(pdf->cr, x, y);
        cairo_scale(pdf->cr, width / w, height / h);
        cairo_set_source_surface(pdf->cr, image, 0, 0);
        cairo_paint(pdf->cr);
        cairo_restore(pdf->cr);
        ioc_pdf_ok(pdf);
    }
    cairo_surface_destroy(image);
}

static gpointer retain_texture(gconstpointer data)
{
    return g_object_ref((GdkTexture *)data);
}

PangoAttribute *ioc_pdf_inline(const IocFigure *figure)
{
    PangoRectangle rect = { 0, -lround(figure->baseline * PANGO_SCALE),
                            lround(figure->width * PANGO_SCALE), lround(figure->height * PANGO_SCALE) };
    return pango_attr_shape_new_with_data(&rect, &rect, g_object_ref(figure->texture), retain_texture, g_object_unref);
}

static void shape(cairo_t *cr, PangoAttrShape *attr, gboolean path, gpointer data)
{
    double x, y;
    cairo_get_current_point(cr, &x, &y);
    PangoRectangle rect = attr->logical_rect;
    y += (double)rect.y / PANGO_SCALE;
    double w = (double)rect.width / PANGO_SCALE, h = (double)rect.height / PANGO_SCALE;
    if (path)
        cairo_rectangle(cr, x, y, w, h);
    else
        paint(data, attr->data, x, y, w, h);
}

static void color(cairo_t *cr, guint rgb)
{
    cairo_set_source_rgb(cr, (rgb >> 16) / 255., (rgb >> 8 & 255) / 255., (rgb & 255) / 255.);
}

static void band(IocPdf *pdf, double x, double y, double width, double height, guint rgb)
{
    color(pdf->cr, rgb);
    cairo_rectangle(pdf->cr, x, y, width, height);
    cairo_fill(pdf->cr);
}

static PangoLayout *layout_new(IocPdf *pdf, const char *font, double width)
{
    PangoLayout *layout = pango_layout_new(pdf->context);
    g_autoptr(PangoFontDescription) desc = pango_font_description_from_string(font);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_width(layout, floor(width * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    return layout;
}

static gboolean supported(IocPdf *pdf, PangoLayout *layout)
{
    if (!pango_layout_get_unknown_glyphs_count(layout))
        return TRUE;
    g_autoptr(PangoLayoutIter) it = pango_layout_get_iter(layout);
    do {
        PangoLayoutRun *run = pango_layout_iter_get_run_readonly(it);
        for (int i = 0; run && i < run->glyphs->num_glyphs; i++) {
            PangoGlyph glyph = run->glyphs->glyphs[i].glyph;
            if (glyph & PANGO_GLYPH_UNKNOWN_FLAG) {
                g_set_error(&pdf->error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "No PDF font for U+%04X. Install a font covering this character or export HTML.",
                            glyph & ~PANGO_GLYPH_UNKNOWN_FLAG);
                return FALSE;
            }
        }
    } while (pango_layout_iter_next_run(it));
    return fail(pdf, G_IO_ERROR_NOT_SUPPORTED, "A character is missing from the available PDF fonts.");
}

/* Only the running title and navigation labels are abbreviated, never the printed text. */
static char *short_label(const char *text)
{
    const char *end = text;
    while (*end && end - text < 256 && *end != '\r' && *end != '\n')
        end = g_utf8_next_char(end);
    return g_strdup_printf("%.*s%s", (int)(end - text), text, *end ? "…" : "");
}

static void running(IocPdf *pdf, const char *text, double y, double width, gboolean right)
{
    if (!ioc_pdf_ok(pdf))
        return;
    g_autoptr(PangoLayout) layout = layout_new(pdf, right ? "DejaVu Sans Bold 8.5" : "DejaVu Sans 8.5", width);
    pango_layout_set_auto_dir(layout, FALSE);
    pango_layout_set_alignment(layout, right ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_text(layout, text, -1);
    if (!supported(pdf, layout))
        return;
    color(pdf->cr, right ? TEAL : DIM);
    cairo_move_to(pdf->cr, pdf->left, y);
    pango_cairo_show_layout(pdf->cr, layout);
}

/* Draw furniture only when closing a nonempty page. A trailing break must not
 * cause Cairo to emit another page when the stream is finished. */
static void end_page(IocPdf *pdf)
{
    if (!ioc_pdf_ok(pdf) || pdf->y <= pdf->top)
        return;
    if (pdf->page > IOC_PDF_MAX_PAGES) {
        fail(pdf, G_IO_ERROR_NO_SPACE, "The PDF exceeds the 2,000 page limit.");
        return;
    }
    g_autofree char *title = short_label(pdf->title);
    char number[32];
    g_snprintf(number, sizeof number, "Page %u", pdf->page);
    band(pdf, pdf->left, pdf->top - 10, pdf->width, 0.7, 0x86b8b2);
    band(pdf, pdf->left, pdf->bottom + 9, pdf->width, 0.5, 0xaac4c7);
    running(pdf, "NOTEBOOK REPORT", pdf->top - 26, pdf->width, FALSE);
    running(pdf, "IOCASTE", pdf->top - 26, pdf->width, TRUE);
    running(pdf, title, pdf->bottom + 15, pdf->width - 72, FALSE);
    running(pdf, number, pdf->bottom + 15, pdf->width, TRUE);
    if (ioc_pdf_ok(pdf)) {
        cairo_show_page(pdf->cr);
        pdf->page++;
        pdf->y = pdf->top;
        ioc_pdf_ok(pdf);
    }
}

/* Cairo's PDF groups record drawing commands, not page-sized bitmaps. Keep
 * one physical slide so every reveal gets the same final vertical offset. */
void ioc_pdf_begin_step(IocPdf *pdf)
{
    cairo_push_group(pdf->cr);
}

void ioc_pdf_end_step(IocPdf *pdf, gboolean last)
{
    cairo_pattern_t *step = cairo_pop_group(pdf->cr);
    g_ptr_array_add(pdf->steps, step);
    if (!check(pdf, cairo_pattern_status(step)) || !last)
        return;
    for (guint i = 0; i < pdf->steps->len && ioc_pdf_ok(pdf); i++) {
        cairo_save(pdf->cr);
        cairo_translate(pdf->cr, 0, (pdf->bottom - pdf->y) / 2);
        cairo_set_source(pdf->cr, pdf->steps->pdata[i]);
        cairo_paint(pdf->cr);
        cairo_restore(pdf->cr);
        /* Retain the painted prefix, never draw future answers and mask them. */
        if (i + 1 < pdf->steps->len)
            cairo_copy_page(pdf->cr);
        else
            cairo_show_page(pdf->cr);
        pdf->page++;
    }
    g_ptr_array_set_size(pdf->steps, 0);
    pdf->slide++;
    pdf->y = pdf->top;
}

static gboolean overflow(IocPdf *pdf)
{
    g_set_error(&pdf->error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                "Slide %u does not fit at cell %u. Split the slide or shorten its content, then export again.",
                pdf->slide, pdf->cell);
    return FALSE;
}

static void flush_heading(IocPdf *pdf, double following);

gboolean ioc_pdf_fit(IocPdf *pdf, double height)
{
    if (!ioc_pdf_ok(pdf))
        return FALSE;
    if (pdf->slide)
        return (height >= 0 && height <= pdf->bottom - pdf->y) || overflow(pdf);
    if (!isfinite(height) || height < 0 || height > pdf->bottom - pdf->top)
        return fail(pdf, G_IO_ERROR_NO_SPACE, "A PDF item does not fit on a page.");
    flush_heading(pdf, height);
    if (height > pdf->bottom - pdf->y)
        end_page(pdf);
    if (pdf->page > IOC_PDF_MAX_PAGES)
        return fail(pdf, G_IO_ERROR_NO_SPACE, "The PDF exceeds the 2,000 page limit.");
    return ioc_pdf_ok(pdf);
}

void ioc_pdf_figure(IocPdf *pdf, const IocFigure *figure, const char *label, const char *note)
{
    if (!ioc_pdf_ok(pdf))
        return;
    double w = figure->width, h = figure->height;
    if (!figure->texture || !isfinite(w) || !isfinite(h) || w <= 0 || h <= 0) {
        fail(pdf, G_IO_ERROR_INVALID_DATA, "Invalid PDF figure dimensions.");
        return;
    }
    /* Keep the short cell label and static-image notice on the same page.
     * A modest reduction can avoid stranding the preceding heading as well. */
    double overhead = 12 + (label ? 24 : 0) + (note ? 24 : 0);
    double available = pdf->bottom - pdf->top - overhead;
    if (pdf->slide && !figure->formula)
        available = MIN(available, (pdf->bottom - pdf->top) * 2 / 3);
    double scale = MIN(1., MIN(pdf->width / w, available / h));
    if (pdf->slide && figure->formula && scale < 1.) {
        overflow(pdf);
        return;
    }
    double minimum = (label || note ? 0.75 : 1.) * h * scale;
    flush_heading(pdf, minimum + overhead);
    double remaining = pdf->bottom - pdf->y - overhead;
    if (remaining >= minimum)
        scale = MIN(scale, remaining / h);
    if (!ioc_pdf_fit(pdf, MIN(available, h * scale) + overhead))
        return;
    if (label)
        ioc_pdf_text(pdf, label, IOC_PDF_LABEL, 0, 0, NULL);
    scale = MIN(scale, (pdf->bottom - pdf->y - 12) / h);
    w *= scale;
    h *= scale;
    paint(pdf, figure->texture, pdf->left + (pdf->width - w) / 2, pdf->y + 3, w, h);
    pdf->y += h + 12;
    if (note)
        ioc_pdf_text(pdf, note, IOC_PDF_NOTE, 0, 0, NULL);
}

static void bookmark(IocPdf *pdf, const char *text, guint level)
{
    int parent = CAIRO_PDF_OUTLINE_ROOT;
    for (guint i = 0; i + 1 < level; i++)
        if (pdf->outlines[i])
            parent = pdf->outlines[i];
    for (guint i = level; i < G_N_ELEMENTS(pdf->outlines); i++)
        pdf->outlines[i] = 0;
    /* Only generated numbers enter Cairo's destination language. */
    char dest[64];
    g_snprintf(dest, sizeof dest, "page=%u pos=[%d %d]", pdf->page, (int)pdf->left, (int)pdf->y);
    g_autofree char *label = short_label(text);
    int id = cairo_pdf_surface_add_outline(pdf->surface, parent, label, dest, 0);
    if (id <= 0 && ioc_pdf_ok(pdf))
        fail(pdf, G_IO_ERROR_FAILED, "Could not create a PDF bookmark.");
    pdf->outlines[level - 1] = id;
}

typedef struct {
    const char *font;
    guint ink, background, rail;
    double leading, before, after, keep;
} Style;

static const Style styles[] = {
    [IOC_PDF_BODY]    = { "DejaVu Serif 11", INK, 0, 0, 3.5, 0, 8, 0 },
    [IOC_PDF_CODE]    = { "DejaVu Sans Mono 9.5", INK, 0xf0f5f7, 0, 3, 1, 6, 0 },
    [IOC_PDF_OUTPUT]  = { "DejaVu Sans Mono 9.5", INK, 0, 0xaac4c7, 2.5, 0, 7, 0 },
    [IOC_PDF_HEADING] = { NULL, TEAL, 0, 0, 4, 8, 5, 40 },
    [IOC_PDF_LABEL]   = { "DejaVu Sans Bold 9", TEAL, 0, 0, 2, 5, 3, 32 },
    [IOC_PDF_NOTE]    = { "DejaVu Sans 9.5", 0x785025, 0, 0, 3, 0, 7, 0 },
    [IOC_PDF_QUOTE]   = { "DejaVu Serif Italic 10.5", DIM, 0, 0x469991, 3.5, 0, 8, 0 },
};

/* Spans use byte offsets in the original block. Retire them as we advance,
 * retaining overlapping spans (including owned shape data) across windows. */
static void attributes(PangoLayout *layout, GSList **spans, guint start, guint end)
{
    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_insert_hyphens_new(FALSE));
    while (*spans) {
        PangoAttribute *a = (*spans)->data;
        if (a->start_index >= end)
            break;
        if (a->end_index <= start) {
            pango_attribute_destroy(a);
            *spans = g_slist_delete_link(*spans, *spans);
            continue;
        }
        PangoAttribute *copy = pango_attribute_copy(a);
        copy->start_index = MAX(a->start_index, start) - start;
        copy->end_index = MIN(a->end_index, end) - start;
        pango_attr_list_insert(attrs, copy);
        spans = &(*spans)->next;
    }
    pango_layout_set_attributes(layout, attrs);
}

static gboolean draw_line(IocPdf *pdf, PangoLayoutIter *it, const Style *style, double indent,
                          const char *first, guint level)
{
    PangoLayout *layout = pango_layout_iter_get_layout(it);
    PangoRectangle ink, logical;
    pango_layout_iter_get_line_extents(it, &ink, &logical);
    int top = MIN(ink.y, logical.y), bottom = MAX(ink.y + ink.height, logical.y + logical.height);
    double page = pdf->bottom - pdf->top;
    double width = (double)pango_layout_get_width(layout) / PANGO_SCALE;
    /* Only ink must fit horizontally. A run of trailing tabs can give a
     * perfectly short printed line a logical width of thousands of points. */
    double scale = MIN(1., MIN(width * PANGO_SCALE / MAX(1, ink.width),
                               (page - style->leading) * PANGO_SCALE / MAX(1, bottom - top)));
    if (pdf->slide && scale < 1.)
        return overflow(pdf);
    if (scale < 0.8)
        return fail(pdf, G_IO_ERROR_NO_SPACE, "An unbreakable PDF line cannot fit legibly on a page.");
    double height = scale * (bottom - top) / PANGO_SCALE + style->leading;
    double before = first ? style->before : 0;
    double reserve = height;
    if (style->keep)
        reserve += style->after + (level ? styles[IOC_PDF_HEADING].keep : style->keep);
    if (first && style->keep) {
        int total;
        pango_layout_get_size(layout, NULL, &total);
        double group = (double)total / PANGO_SCALE + pango_layout_get_line_count(layout) * style->leading;
        /* Only reserve the following item once, and only when the group fits. */
        double together = MAX(group, height) + style->after + style->keep;
        if (together <= page)
            reserve = MAX(reserve, together);
    }
    if (!ioc_pdf_fit(pdf, MIN(page, before + reserve)))
        return FALSE;
    if (pdf->y > pdf->top)
        pdf->y += before;
    if (first && level && !pdf->slide)
        bookmark(pdf, first, level);
    double left = pdf->left + indent;
    if (style->background)
        band(pdf, left, pdf->y, pdf->width - indent, height, style->background);
    if (style->rail)
        band(pdf, left, pdf->y, 1.6, height, style->rail);
    double pad = (pdf->width - indent - width) / 2;
    double x = CLAMP(ink.x, 0, MAX(0., width * PANGO_SCALE / scale - ink.width));
    double baseline = pango_layout_iter_get_baseline(it) - top;
    cairo_save(pdf->cr);
    color(pdf->cr, style->ink);
    cairo_translate(pdf->cr, left + pad, pdf->y + style->leading / 2);
    cairo_scale(pdf->cr, scale, scale);
    cairo_move_to(pdf->cr, (x + logical.x - ink.x) / PANGO_SCALE, baseline / PANGO_SCALE);
    pango_cairo_show_layout_line(pdf->cr, pango_layout_iter_get_line_readonly(it));
    cairo_restore(pdf->cr);
    pdf->y += height;
    return ioc_pdf_ok(pdf);
}

static void block(IocPdf *pdf, const char *text, Style style, guint level, double indent, PangoAttrList *attrs)
{
    if (!ioc_pdf_ok(pdf) || !text || !*text)
        return;
    if (pdf->slide)
        style.keep = 0;
    gsize length = strlen(text);
    if (length > G_MAXINT || !g_utf8_validate(text, length, NULL) || !isfinite(indent)) {
        fail(pdf, G_IO_ERROR_INVALID_DATA, "Invalid PDF text or indentation.");
        return;
    }
    while (length && g_ascii_isspace(text[length - 1]))
        length--;
    double pad = style.background || style.rail ? 10 : 0;
    indent = CLAMP(indent, 0, pdf->width - 2 * pad - 72);
    double width = pdf->width - indent - 2 * pad;
    g_autoptr(PangoLayout) layout = layout_new(pdf, style.font, width);
    if (strchr(text, '\t')) {
        int space;
        pango_layout_set_text(layout, " ", 1);
        pango_layout_get_size(layout, &space, NULL);
        g_autoptr(PangoTabArray) tabs = pango_tab_array_new_with_positions(2, FALSE, PANGO_TAB_LEFT, 4 * space,
                                                                          PANGO_TAB_LEFT, 8 * space);
        pango_layout_set_tabs(layout, tabs);
    }
    g_autoslist(PangoAttribute) spans = attrs ? pango_attr_list_get_attributes(attrs) : NULL;
    for (guint start = 0; start < length && ioc_pdf_ok(pdf);) {
        /* A single huge identifier can make wrapping quadratic. Reflow the
         * last, incomplete line with the next window; never split UTF-8/CRLF. */
        guint end = MIN(length, start + WINDOW);
        if (end < length) {
            while ((text[end] & 0xc0) == 0x80)
                end--;
            if (text[end - 1] == '\r' && text[end] == '\n')
                end--;
        }
        pango_layout_set_text(layout, text + start, end - start);
        attributes(layout, &spans, start, end);
        if (!supported(pdf, layout))
            return;
        int lines = pango_layout_get_line_count(layout);
        int used = end < length ? pango_layout_get_line_readonly(layout, lines - 1)->start_index : (int)(end - start);
        if (!used) {
            if (pdf->slide)
                overflow(pdf);
            else
                fail(pdf, G_IO_ERROR_NO_SPACE, "A PDF text run cannot be wrapped within 4 KiB.");
            return;
        }
        g_autoptr(PangoLayoutIter) it = pango_layout_get_iter(layout);
        do {
            PangoLayoutLine *line = pango_layout_iter_get_line_readonly(it);
            if (line->start_index >= used)
                break;
            const char *first = !start && !line->start_index ? text : NULL;
            if (!draw_line(pdf, it, &style, indent, first, level))
                return;
        } while (pango_layout_iter_next_line(it));
        start += used;
    }
    if (length)
        pdf->y = MIN(pdf->bottom, pdf->y + style.after);
}

/* A section may end a Markdown cell immediately before a large result.
 * Wait for its first item, detaching the heading before block() fits it. */
static void flush_heading(IocPdf *pdf, double following)
{
    if (!pdf->heading)
        return;
    static const char *const headings[] = {
        "DejaVu Serif Bold 17", "DejaVu Sans Bold 14", "DejaVu Sans Bold 12",
        "DejaVu Sans Bold 11", "DejaVu Serif Bold 10.5", "DejaVu Sans Bold 10"
    };
    g_autofree char *text = g_steal_pointer(&pdf->heading);
    g_autoptr(PangoAttrList) attrs = g_steal_pointer(&pdf->heading_attrs);
    guint level = CLAMP(pdf->heading_level, 1, G_N_ELEMENTS(headings));
    Style face = styles[IOC_PDF_HEADING];
    face.font = headings[level - 1];
    face.keep = MAX(face.keep, following);
    if (level == 1)
        face.ink = INK;
    block(pdf, text, face, level, pdf->heading_indent, attrs);
}

void ioc_pdf_text(IocPdf *pdf, const char *text, IocPdfStyle style, guint level, double indent, PangoAttrList *attrs)
{
    if (style != IOC_PDF_HEADING) {
        block(pdf, text, styles[style], 0, indent, attrs);
        return;
    }
    flush_heading(pdf, 0);
    if (ioc_pdf_ok(pdf) && text && *text) {
        pdf->heading = g_strdup(text);
        pdf->heading_attrs = attrs ? pango_attr_list_ref(attrs) : NULL;
        pdf->heading_level = level;
        pdf->heading_indent = indent;
        if (pdf->slide)
            flush_heading(pdf, 0);
    }
}

IocPdf *ioc_pdf_new(const IocReportOptions *options, const char *title, IocReportMedia *media)
{
    IocPdf *pdf = g_new0(IocPdf, 1);
    double w = options->paper == IOC_PAPER_LETTER ? 612 : 210 * MM;
    double h = options->paper == IOC_PAPER_LETTER ? 792 : 297 * MM;
    double width = options->landscape ? h : w, height = options->landscape ? w : h;
    guint margin = options->margin_mm ? options->margin_mm : 20;
    pdf->media = media;
    pdf->title = title && *title ? title : "Untitled Notebook";
    if (options->slides) {
        width = 576;
        height = 324;
        pdf->slide = 1;
        pdf->steps = g_ptr_array_new_with_free_func((GDestroyNotify)cairo_pattern_destroy);
    }
    pdf->left = pdf->slide ? 28 : margin * MM;
    pdf->width = width - 2 * pdf->left;
    pdf->y = pdf->top = pdf->slide ? 18 : pdf->left + 26;
    pdf->bottom = height - pdf->top;
    pdf->page = 1;
    pdf->bytes = g_byte_array_new();
    pdf->surface = cairo_pdf_surface_create_for_stream(write_pdf, pdf, width, height);
    pdf->cr = cairo_create(pdf->surface);
    g_autoptr(PangoFontMap) fonts = pango_cairo_font_map_new();
    pdf->context = pango_font_map_create_context(fonts);
    pango_cairo_update_context(pdf->cr, pdf->context);
    pango_cairo_context_set_resolution(pdf->context, 72);
    pango_context_set_round_glyph_positions(pdf->context, FALSE);
    pango_cairo_context_set_shape_renderer(pdf->context, shape, pdf, NULL);
    if (!ioc_pdf_ok(pdf))
        return pdf;

    cairo_pdf_surface_set_metadata(pdf->surface, CAIRO_PDF_METADATA_CREATOR, "Iocaste");
    cairo_pdf_surface_set_metadata(pdf->surface, CAIRO_PDF_METADATA_TITLE, pdf->title);
    if (pdf->slide)
        return pdf;
    block(pdf, pdf->title, (Style){ "DejaVu Serif Bold 22", INK, 0, 0, 4, 0, 7, 42 }, 0, 0, NULL);
    if (options->author && *options->author && ioc_pdf_ok(pdf)) {
        cairo_pdf_surface_set_metadata(pdf->surface, CAIRO_PDF_METADATA_AUTHOR, options->author);
        block(pdf, options->author, (Style){ "DejaVu Sans 11", DIM, 0, 0, 3, 0, 10, 24 }, 0, 0, NULL);
    }
    return pdf;
}

GBytes *ioc_pdf_finish(IocPdf *pdf, GError **error)
{
    if (!pdf->slide) {
        flush_heading(pdf, 0);
        end_page(pdf);
    }
    cairo_surface_finish(pdf->surface);
    if (!ioc_pdf_ok(pdf)) {
        fail(pdf, G_IO_ERROR_CLOSED, "This PDF has already been finished.");
        g_propagate_error(error, g_steal_pointer(&pdf->error));
        g_clear_pointer(&pdf->bytes, g_byte_array_unref);
        return NULL;
    }
    return g_byte_array_free_to_bytes(g_steal_pointer(&pdf->bytes));
}

void ioc_pdf_free(IocPdf *pdf)
{
    if (!pdf)
        return;
    g_clear_pointer(&pdf->bytes, g_byte_array_unref);
    g_clear_pointer(&pdf->steps, g_ptr_array_unref);
    g_free(pdf->heading);
    g_clear_pointer(&pdf->heading_attrs, pango_attr_list_unref);
    g_object_unref(pdf->context);
    cairo_destroy(pdf->cr);
    cairo_surface_destroy(pdf->surface);
    g_clear_error(&pdf->error);
    g_free(pdf);
}
