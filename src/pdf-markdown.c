#include "pdf.h"
#include "html.h"
#include "report-markdown.h"
#include "report-static.h"
#include "tex-format.h"

#include <string.h>

/* A page cannot be rolled back. Stage only text and borrowed attachment
 * references; neither drawing nor media decoding starts inside md_parse(). */
typedef struct {
    enum { TEXT, MATH, DISPLAY, IMAGE } kind;
    guint style;
    GString *text;
    yyjson_val *image;
} Run;

typedef struct {
    MD_BLOCKTYPE kind;
    guint first, count;
    IocPdfStyle style;
    guint level, rows, columns;
    double indent;
    PangoAlignment align;
} Block;

typedef struct {
    IocPdf *pdf;
    IocReportRow row;
    yyjson_val *attachments;
    GArray *blocks, *runs;
    Block *current;
    guint depth, events, capture, references, quotes, lists, cells;
    guint style[MAX_DEPTH + 1];
    struct { gboolean ordered; guint next; } list[MAX_DEPTH];
    gboolean marker;
} Markdown;

static void free_run(gpointer data)
{
    Run *run = data;
    g_string_free(run->text, TRUE);
}

static Run *append_run(Markdown *md)
{
    Run run = { .style = md->style[md->depth], .text = g_string_new(NULL) };
    g_array_append_val(md->runs, run);
    md->current->count++;
    return &g_array_index(md->runs, Run, md->runs->len - 1);
}

static int enter_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (++md->depth > MAX_DEPTH || ++md->events > MAX_EVENTS || !ioc_pdf_ok(md->pdf))
        return 1;
    md->style[md->depth] = 0;
    ioc_report_row_enter(&md->row, kind);
    /* Loose items start with a paragraph; tight items get text directly. */
    if (md->marker && kind == MD_BLOCK_P) {
        md->marker = FALSE;
        return 0;
    }
    md->marker = FALSE;
    Block block = { .kind = kind, .first = md->runs->len, .style = md->quotes ? IOC_PDF_QUOTE : IOC_PDF_BODY,
                    .indent = MIN((md->lists + md->quotes) * 14.0, md->pdf->width / 3) };
    switch (kind) {
    case MD_BLOCK_QUOTE: md->quotes++; return 0;
    case MD_BLOCK_UL: case MD_BLOCK_OL:
        md->list[md->lists].ordered = kind == MD_BLOCK_OL;
        md->list[md->lists++].next = kind == MD_BLOCK_OL ? ((MD_BLOCK_OL_DETAIL *)detail)->start : 0;
        return 0;
    case MD_BLOCK_H:
        block.style = IOC_PDF_HEADING;
        block.level = ((MD_BLOCK_H_DETAIL *)detail)->level;
        break;
    case MD_BLOCK_CODE: block.style = IOC_PDF_CODE; break;
    case MD_BLOCK_TABLE: {
        MD_BLOCK_TABLE_DETAIL *t = detail;
        if (!t->col_count || t->col_count > IOC_TABLE_MAX_COLUMNS || t->head_row_count != 1 ||
            t->body_row_count > IOC_TABLE_MAX_ROWS || t->body_row_count > IOC_TABLE_MAX_CELLS / t->col_count)
            return 1;
        block.columns = t->col_count;
        block.rows = t->body_row_count;

        md->cells = (block.rows + 1) * block.columns;
        break;
    }

    case MD_BLOCK_TH: case MD_BLOCK_TD: {
        if (!md->cells)
            return 1;
        md->cells--;
        MD_ALIGN align = ((MD_BLOCK_TD_DETAIL *)detail)->align;
        block.align = align == MD_ALIGN_RIGHT ? PANGO_ALIGN_RIGHT :
                      align == MD_ALIGN_CENTER ? PANGO_ALIGN_CENTER : PANGO_ALIGN_LEFT;
        break;
    }
    case MD_BLOCK_P: case MD_BLOCK_LI: case MD_BLOCK_HR: break;
    case MD_BLOCK_DOC: case MD_BLOCK_THEAD: case MD_BLOCK_TBODY: case MD_BLOCK_TR: return 0;
    default: return 1;
    }
    g_array_append_val(md->blocks, block);
    md->current = &g_array_index(md->blocks, Block, md->blocks->len - 1);
    if (kind == MD_BLOCK_LI) {
        MD_BLOCK_LI_DETAIL *item = detail;
        GString *text = append_run(md)->text;
        guint list = md->lists - 1;
        guint number = md->list[list].next++;
        if (item->is_task)
            g_string_append(text, item->task_mark == ' ' ? "☐ " : "☑ ");
        else if (md->list[list].ordered)
            g_string_append_printf(text, "%u. ", number);
        else
            g_string_append(text, "• ");
        md->marker = TRUE;
    }
    return 0;
}


static int leave_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    (void)detail;
    Markdown *md = data;
    md->depth--;
    md->marker = FALSE;
    if (kind == MD_BLOCK_UL || kind == MD_BLOCK_OL)
        md->lists--;
    if (kind == MD_BLOCK_QUOTE)
        md->quotes--;
    if (kind == MD_BLOCK_TR)
        return !ioc_report_row_complete(&md->row);
    return kind == MD_BLOCK_TABLE && md->cells;
}

static int enter_span(MD_SPANTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (++md->depth > MAX_DEPTH || ++md->events > MAX_EVENTS || !md->current)
        return 1;
    if (md->capture)
        return 0;
    guint *style = &md->style[md->depth];
    *style = md->style[md->depth - 1];
    switch (kind) {
    case MD_SPAN_STRONG: *style |= IOC_BOLD; break;
    case MD_SPAN_EM: *style |= IOC_ITALIC; break;
    case MD_SPAN_DEL: *style |= IOC_STRIKE; break;
    case MD_SPAN_CODE: *style |= IOC_MONO; break;
    case MD_SPAN_A: {
        MD_ATTRIBUTE href = ((MD_SPAN_A_DETAIL *)detail)->href;
        ioc_report_row_mark(&md->row, href.text, href.size, TRUE);
        break;  /* Label only. */
    }
    case MD_SPAN_IMG: {
        MD_ATTRIBUTE src = ((MD_SPAN_IMG_DETAIL *)detail)->src;
        ioc_report_row_mark(&md->row, src.text, src.size, TRUE);
        Run *run = append_run(md);
        run->kind = IMAGE;
        md->capture = md->depth;
        static const char prefix[] = "attachment:";
        if (md->attachments && src.size <= 4096 && src.size >= sizeof prefix &&
            !memcmp(src.text, prefix, sizeof prefix - 1) && ++md->references <= 128)
            run->image = ioc_report_attachment(md->attachments, src.text, src.size);
        break;
    }
    case MD_SPAN_LATEXMATH: case MD_SPAN_LATEXMATH_DISPLAY: {
        Run *run = append_run(md);
        run->kind = kind == MD_SPAN_LATEXMATH ? MATH : DISPLAY;
        md->capture = md->depth;
        g_string_append(run->text, run->kind == MATH ? "$" : "$$");
        break;
    }
    default: return 1;
    }
    return 0;
}

static int leave_span(MD_SPANTYPE kind, void *detail, void *data)
{
    (void)detail;
    Markdown *md = data;
    if (md->capture == md->depth) {
        Run *run = &g_array_index(md->runs, Run, md->runs->len - 1);
        if (kind != MD_SPAN_IMG)
            g_string_append(run->text, run->kind == MATH ? "$" : "$$");
        md->capture = 0;
    }
    md->depth--;
    return 0;
}

/* Match the notebook preview. Unknown references stay searchable as written. */
static gunichar entity(const char *text, MD_SIZE len)
{
    static const struct { const char *name; gunichar ch; } names[] = {
        { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' },
        { "&apos;", '\'' }, { "&nbsp;", 0xa0 }, { "&copy;", 0xa9 }
    };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++)
        if (len == strlen(names[i].name) && !memcmp(text, names[i].name, len))
            return names[i].ch;
    if (len > 3 && text[1] == '#') {
        gboolean hex = text[2] == 'x' || text[2] == 'X';
        g_autofree char *number = g_strndup(text, len - 1);
        guint64 n = g_ascii_strtoull(number + (hex ? 3 : 2), NULL, hex ? 16 : 10);
        if (n <= 0x10ffff && g_unichar_validate(n) && !g_unichar_iscntrl(n))
            return n;
    }
    return 0;
}

static int text_event(MD_TEXTTYPE kind, const char *text, MD_SIZE len, void *data)
{
    Markdown *md = data;
    if (++md->events > MAX_EVENTS || !md->current)
        return 1;
    Run *run = md->current->count ? &g_array_index(md->runs, Run, md->runs->len - 1) : NULL;
    if (!md->capture && (!run || run->kind != TEXT || run->style != md->style[md->depth]))
        run = append_run(md);
    md->marker = FALSE;
    ioc_report_row_mark(&md->row, text, len, FALSE);
    gunichar ch = kind == MD_TEXT_ENTITY ? entity(text, len) : 0;
    if (ch)
        g_string_append_unichar(run->text, ch);
    else if (kind == MD_TEXT_BR || kind == MD_TEXT_SOFTBR)
        g_string_append_c(run->text, kind == MD_TEXT_BR ? '\n' : ' ');
    else
        g_string_append_len(run->text, text, len);
    return 0;
}

static void apply(PangoAttrList *attrs, PangoAttribute *attr, guint start, guint end)
{
    attr->start_index = start;
    attr->end_index = end;
    pango_attr_list_insert(attrs, attr);
}

static void emit(IocPdf *pdf, const Block *block, GString *text, PangoAttrList *attrs)
{
    if (text->len && ioc_pdf_ok(pdf))
        ioc_pdf_text(pdf, text->str, block->style, block->level, block->indent, attrs);
}

static char *compose(Markdown *md, const Block *block, PangoAttrList **attrs)
{
    IocPdf *pdf = md->pdf;
    gboolean cell = block->kind == MD_BLOCK_TH || block->kind == MD_BLOCK_TD;
    double width = MAX(1.0, pdf->width - block->indent - (block->style == IOC_PDF_QUOTE ? 20 : 0));
    GString *out = g_string_new(NULL);
    *attrs = pango_attr_list_new();
    gboolean after_display = FALSE;
    for (guint i = 0; i < block->count && ioc_pdf_ok(pdf); i++) {
        const Run *run = &g_array_index(md->runs, Run, block->first + i);
        const char *s = run->text->str;
        guint start = out->len, style = run->style;
        if (run->kind == TEXT) {
            if (after_display)
                while (g_ascii_isspace(*s))
                    s++;
            g_string_append(out, s);
        } else {
            IocFigure f = { 0 };
            gboolean image = run->kind == IMAGE;
            gboolean ok = FALSE;
            if (pdf->media && image)
                ok = run->image && ioc_report_image(pdf->media, run->image, width, &f);
            else if (pdf->media && run->text->len <= IOC_TEX_LIMIT)
                ok = ioc_report_math(pdf->media, run->text, run->kind == DISPLAY, width, &f);
            if (ok) {
                g_autoptr(GdkTexture) texture = f.texture;
                const char *note = image ? ioc_report_static_note(run->image, TRUE, f.animation) : NULL;
                if (!cell && !block->level && (run->kind == DISPLAY || image)) {
                    while (out->len && g_ascii_isspace(out->str[out->len - 1]))
                        g_string_truncate(out, out->len - 1);
                    emit(pdf, block, out, *attrs);
                    g_string_truncate(out, 0);
                    pango_attr_list_unref(*attrs);
                    *attrs = pango_attr_list_new();
                    ioc_pdf_figure(pdf, &f, NULL, note);
                    after_display = TRUE;
                    continue;
                }
                double height = pdf->bottom - pdf->top - 24;
                if (image && f.height > height) {
                    f.width *= height / f.height;
                    f.baseline = f.height = height;
                }
                if (f.width <= width && f.height <= height) {
                    g_string_append(out, "\uFFFC");
                    apply(*attrs, ioc_pdf_inline(&f), start, out->len);
                    if (note) {
                        guint offset = out->len;
                        g_string_append_printf(out, " [%s]", note);
                        apply(*attrs, pango_attr_size_new(9 * PANGO_SCALE), offset, out->len);
                    }
                    after_display = FALSE;
                    continue;
                }
            }
            if (image)
                g_string_append_printf(out, "[Image omitted%s%s]", *s ? ": " : "", s);
            else {
                style |= IOC_MONO;
                g_string_append(out, s);
            }
        }
        after_display = FALSE;
        if (out->len == start)
            continue;
        if (style & IOC_BOLD)
            apply(*attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD), start, out->len);
        if (style & IOC_ITALIC)
            apply(*attrs, pango_attr_style_new(PANGO_STYLE_ITALIC), start, out->len);
        if (style & IOC_STRIKE)
            apply(*attrs, pango_attr_strikethrough_new(TRUE), start, out->len);
        if (style & IOC_MONO)
            apply(*attrs, pango_attr_family_new("monospace"), start, out->len);
    }
    if (block->style == IOC_PDF_CODE && out->len && out->str[out->len - 1] == '\n')
        g_string_truncate(out, out->len - 1);
    if (!cell)
        emit(pdf, block, out, *attrs);
    return g_string_free(out, !cell);
}

static guint table_block(Markdown *md, guint index, const Block *block)
{
    g_autoptr(IocTable) table = g_new0(IocTable, 1);
    table->kind = IOC_TABLE_NONE;
    table->columns = block->columns;
    table->rows = block->rows;
    table->cells = g_new0(IocTableCell, table->columns * table->rows);
    guint count = (table->rows + 1) * table->columns;
    PangoAlignment align[IOC_TABLE_MAX_COLUMNS];
    g_autoptr(GPtrArray) attrs = g_ptr_array_new_with_free_func((GDestroyNotify)pango_attr_list_unref);

    for (guint i = 0; i < count; i++) {
        if (!ioc_pdf_ok(md->pdf))
            return count;
        const Block *cell = &g_array_index(md->blocks, Block, index + 1 + i);
        PangoAttrList *list;
        char *text = compose(md, cell, &list);
        g_ptr_array_add(attrs, list);

        if (i < table->columns) {
            table->titles[i] = text;
            align[i] = cell->align;
        } else {
            table->cells[i - table->columns] = (IocTableCell){ text, IOC_TABLE_TEXT };
        }
    }
    ioc_pdf_styled_table(md->pdf, table, attrs, align);
    return count;
}

static void render(Markdown *md)
{
    IocPdf *pdf = md->pdf;
    for (guint i = 0; i < md->blocks->len && ioc_pdf_ok(pdf); i++) {
        const Block *block = &g_array_index(md->blocks, Block, i);
        if (block->kind == MD_BLOCK_TABLE) {
            i += table_block(md, i, block);
        } else if (block->kind == MD_BLOCK_HR) {
            if (!ioc_pdf_fit(pdf, 12))
                return;
            cairo_save(pdf->cr);
            cairo_set_source_rgb(pdf->cr, 0.65, 0.68, 0.72);
            cairo_set_line_width(pdf->cr, 0.6);
            cairo_move_to(pdf->cr, pdf->left + block->indent, pdf->y + 6);
            cairo_line_to(pdf->cr, pdf->left + pdf->width, pdf->y + 6);
            cairo_stroke(pdf->cr);
            cairo_restore(pdf->cr);
            pdf->y += 12;
        } else {
            g_autoptr(PangoAttrList) attrs = NULL;
            compose(md, block, &attrs);
        }
    }
}

static GString *visible(const char *text, gsize len)
{
    GString *out = g_string_sized_new(len);
    const char *end = text + len, *nul;
    while ((nul = memchr(text, 0, end - text))) {
        g_string_append_len(out, text, nul - text);
        g_string_append(out, "␀");
        text = nul + 1;
    }
    return g_string_append_len(out, text, end - text);
}

void ioc_pdf_source(IocPdf *pdf, const GString *source)
{
    if (!ioc_pdf_ok(pdf))
        return;
    if (g_utf8_validate(source->str, source->len, NULL)) {
        ioc_pdf_text(pdf, source->str, IOC_PDF_CODE, 0, 0, NULL);
        return;
    }
    /* Bound the extra copy even if an oversized source consists of NULs. */
    for (gsize pos = 0; pos < source->len && ioc_pdf_ok(pdf);) {
        gsize end = MIN(source->len, pos + MAX_MARKDOWN);
        while (end > pos + MAX_MARKDOWN - 4 && end < source->len && (source->str[end] & 0xc0) == 0x80)
            end--;
        g_autoptr(GString) chunk = visible(source->str + pos, end - pos);
        g_autofree char *valid = g_utf8_make_valid(chunk->str, chunk->len);
        ioc_pdf_text(pdf, valid, IOC_PDF_CODE, 0, 0, NULL);
        pos = end;
    }
}

void ioc_pdf_markdown(IocPdf *pdf, const GString *source, yyjson_val *attachments)
{
    static const MD_PARSER parser = {
        .flags = REPORT_MARKDOWN_FLAGS,
        .enter_block = enter_block, .leave_block = leave_block,
        .enter_span = enter_span, .leave_span = leave_span, .text = text_event,
    };
    if (!ioc_pdf_ok(pdf))
        return;
    if (source->len > MAX_MARKDOWN) {
        ioc_pdf_text(pdf, "Markdown shown as text", IOC_PDF_NOTE, 0, 0, NULL);
        ioc_pdf_source(pdf, source);
        return;
    }
    g_autoptr(GString) clean = NULL;
    if (memchr(source->str, 0, source->len)) {
        clean = visible(source->str, source->len);
        source = clean;
    }
    g_autoptr(GArray) blocks = g_array_new(FALSE, FALSE, sizeof(Block));
    g_autoptr(GArray) runs = g_array_new(FALSE, FALSE, sizeof(Run));
    g_array_set_clear_func(runs, free_run);
    Markdown md = { .pdf = pdf, .row.source = source, .attachments = attachments, .blocks = blocks, .runs = runs };
    if (source->len <= MAX_MARKDOWN && g_utf8_validate(source->str, source->len, NULL) &&
        !md_parse(source->str, source->len, &parser, &md) && !md.depth && !md.capture && !md.cells)
        render(&md);
    else if (ioc_pdf_ok(pdf)) {
        ioc_pdf_text(pdf, "Markdown shown as text", IOC_PDF_NOTE, 0, 0, NULL);
        ioc_pdf_source(pdf, source);
    }
}
