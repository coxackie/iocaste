#include "pdf.h"

#include <string.h>

#define PAD 4.0
#define MIN_COLUMN 36.0
#define MAX_GRID_TEXT 2048
#define NOTE_SPACE 32.0

typedef struct {
    const IocTable *table;
    const GPtrArray *attrs;  /* Optional Markdown runs, including the header row. */
    const PangoAlignment *align;
    double width, widths[IOC_TABLE_MAX_COLUMNS];
} Grid;

typedef struct {
    PangoLayout *cells[IOC_TABLE_MAX_COLUMNS];
    double height;
} Row;

static void clear_row(Row *row)
{
    for (guint c = 0; c < IOC_TABLE_MAX_COLUMNS; c++)
        g_clear_object(&row->cells[c]);
}
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Row, clear_row)

/* Row zero is the header. Never round-trip a value through a number or a
 * delimiter-separated string: whitespace and pipes belong to the field. */
static const char *value(const IocTable *table, guint r, guint c)
{
    if (!r)
        return table->titles[c];
    const IocTableCell *cell = ioc_table_cell(table, r - 1, c);
    return cell->type == IOC_TABLE_NULL ? "[Null]" : cell->text;
}

static PangoAttrList *attributes(const Grid *grid, guint r, guint c)
{
    const IocTable *table = grid->table;
    PangoAttrList *attrs = grid->attrs ? pango_attr_list_copy(grid->attrs->pdata[r * table->columns + c]) :
                                        pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_insert_hyphens_new(FALSE));
    if (!r || (!c && table->row_headers))
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    if (!r)
        return attrs;
    if (ioc_table_cell(table, r - 1, c)->type == IOC_TABLE_NULL)
        pango_attr_list_insert(attrs, pango_attr_style_new(PANGO_STYLE_ITALIC));

    return attrs;
}

static gboolean set_cell(PangoLayout *layout, const Grid *grid, guint r, guint c)
{
    const char *text = value(grid->table, r, c);
    gsize len = strlen(text);
    if (len > MAX_GRID_TEXT || !g_utf8_validate(text, len, NULL))
        return FALSE;
    g_autoptr(PangoAttrList) attrs = attributes(grid, r, c);
    pango_layout_set_attributes(layout, attrs);
    pango_layout_set_text(layout, text, len);
    return TRUE;
}

static gboolean size_columns(IocPdf *pdf, Grid *grid, PangoLayout *sample)
{
    const IocTable *table = grid->table;
    if (MIN_COLUMN * table->columns > pdf->width)
        return FALSE;
    double demand[IOC_TABLE_MAX_COLUMNS];
    g_autoptr(PangoLayout) probe = pango_layout_copy(sample);
    for (guint c = 0; c < table->columns; c++) {
        demand[c] = MIN_COLUMN;
        for (guint r = 0; r <= table->rows && demand[c] < pdf->width; r++) {
            if (!ioc_pdf_ok(pdf))
                return FALSE;
            if (!set_cell(probe, grid, r, c))
                continue;  /* Oversize fields use the record paginator. */
            int width;
            pango_layout_get_size(probe, &width, NULL);
            demand[c] = MAX(demand[c], (double)width / PANGO_SCALE + 2 * PAD);
        }
    }
    /* Satisfy short columns first. Only the remaining, wider columns need
     * to share space and wrap; a compact grid need not fill the page. */
    double available = pdf->width;
    for (guint left = table->columns; left; left--) {
        guint next = 0;
        for (guint c = 1; c < table->columns; c++)
            if (demand[c] < demand[next])
                next = c;
        grid->widths[next] = MIN(demand[next], available / left);
        available -= grid->widths[next];
        demand[next] = G_MAXDOUBLE;
    }
    grid->width = pdf->width - available;
    return TRUE;
}

static gboolean layout_row(IocPdf *pdf, const Grid *grid, guint r, PangoLayout *sample, Row *row)
{
    const IocTable *table = grid->table;
    for (guint c = 0; c < table->columns; c++) {
        if (!ioc_pdf_ok(pdf))
            return FALSE;
        PangoLayout *layout = row->cells[c] = pango_layout_copy(sample);
        if (!set_cell(layout, grid, r, c))
            return FALSE;
        double width = grid->widths[c] - 2 * PAD;
        pango_layout_set_width(layout, width * PANGO_SCALE);
        if (grid->align)
            pango_layout_set_alignment(layout, grid->align[c]);
        else if (r && ioc_table_cell(table, r - 1, c)->type == IOC_TABLE_NUMBER)
            pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
        PangoRectangle ink, logical;
        pango_layout_get_extents(layout, &ink, &logical);
        /* Never paint tofu or clip a cluster/shape. Record layout retries
         * with the body face and reports any still-missing code point. */
        if (pango_layout_get_unknown_glyphs_count(layout) ||
            ink.x < -PAD * PANGO_SCALE || ink.x + ink.width > (width + PAD) * PANGO_SCALE ||
            ink.y < -PAD * PANGO_SCALE || ink.y + ink.height > logical.height + PAD * PANGO_SCALE)
            return FALSE;
        row->height = MAX(row->height, (double)logical.height / PANGO_SCALE + 2 * PAD);
    }
    return TRUE;
}

static void draw_row(IocPdf *pdf, const Grid *grid, const Row *row, gboolean header)
{
    cairo_t *cr = pdf->cr;
    cairo_save(cr);
    double x = pdf->left;
    if (header) {
        cairo_set_source_rgb(cr, 0.91, 0.93, 0.95);
        cairo_rectangle(cr, x, pdf->y, grid->width, row->height);
        cairo_fill(cr);
    }
    cairo_set_source_rgb(cr, 0.094, 0.169, 0.22);
    for (guint c = 0; c < grid->table->columns; c++) {
        cairo_move_to(cr, x + PAD, pdf->y + PAD);
        pango_cairo_show_layout(cr, row->cells[c]);
        x += grid->widths[c];
    }
    pdf->y += row->height;
    cairo_set_source_rgb(cr, 0.74, 0.78, 0.82);
    cairo_set_line_width(cr, header ? 0.8 : 0.4);
    cairo_move_to(cr, pdf->left, pdf->y);
    cairo_line_to(cr, x, pdf->y);
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* Ambiguous or bulky headings need a separate, numbered legend. */
static gboolean needs_keys(const IocTable *table)
{
    for (guint c = 0; c < table->columns; c++) {
        const char *title = table->titles[c];
        gsize len = strlen(title);
        if (!len || len > 256 || g_ascii_isspace(*title) || g_ascii_isspace(title[len - 1]) ||
            strpbrk(title, "\r\n\t") || strstr(title, "\uFFFC"))
            return TRUE;
        for (guint i = 0; i < c; i++)
            if (g_str_equal(title, table->titles[i]))
                return TRUE;
    }
    return FALSE;
}

/* Use the normal line paginator for a record too large for a page. */
static void record(IocPdf *pdf, const Grid *grid, guint r, gboolean keyed)
{
    const IocTable *table = grid->table;
    if (r && ioc_pdf_ok(pdf)) {
        g_autofree char *label = g_strdup_printf("Row %u", r);
        ioc_pdf_text(pdf, label, IOC_PDF_LABEL, 0, 0, NULL);
    }
    for (guint c = 0; c < table->columns && ioc_pdf_ok(pdf); c++) {
        g_autofree char *key = keyed ? g_strdup_printf("Column %u", c + 1) : NULL;
        const char *name = key ? key : table->titles[c];
        const char *text = value(table, r, c);
        /* Text paragraphs trim trailing space. Delimit edge whitespace and
         * empty fields explicitly when there are no grid boundaries. */
        gsize len = strlen(text);
        const char *edge = !len || g_ascii_isspace(*text) || g_ascii_isspace(text[len - 1]) ? "\"" : "";
        g_autofree char *line = g_strconcat(name, ": ", edge, text, edge, NULL);
        g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
        g_autoptr(PangoAttrList) field = attributes(grid, r, c);
        guint prefix = strlen(name);
        if (!keyed && grid->attrs)
            pango_attr_list_splice(attrs, grid->attrs->pdata[c], 0, prefix);
        PangoAttribute *bold = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
        bold->end_index = prefix + 1;
        pango_attr_list_insert(attrs, bold);
        if (len)
            pango_attr_list_splice(attrs, field, prefix + 2 + strlen(edge), len);
        ioc_pdf_text(pdf, line, IOC_PDF_BODY, 0, 0, attrs);
    }
}

static void introduction(IocPdf *pdf, const IocTable *table, double first)
{
    gboolean supplied = table->kind == IOC_TABLE_RESOURCE || table->kind == IOC_TABLE_CSV;
    if (!supplied && !table->caption)
        return;
    /* Keep ordinary one-line notes with the first row. Longer notes still
     * use the full text paginator, never a fixed-height caption box. */
    double space = first + NOTE_SPACE * (supplied + (table->caption != NULL));
    if (!ioc_pdf_fit(pdf, MIN(space, pdf->bottom - pdf->top)))
        return;
    if (supplied) {
        g_autofree char *note = g_strdup_printf("%u %s supplied · Data may be partial or rounded",
                                               table->rows, table->rows == 1 ? "row" : "rows");
        ioc_pdf_text(pdf, note, IOC_PDF_NOTE, 0, 0, NULL);
    }
    if (table->caption && ioc_pdf_ok(pdf))
        ioc_pdf_text(pdf, table->caption, IOC_PDF_LABEL, 0, 0, NULL);
}

void ioc_pdf_styled_table(IocPdf *pdf, const IocTable *table, const GPtrArray *attrs, const PangoAlignment *align)
{
    if (!ioc_pdf_ok(pdf))
        return;
    Grid grid = { .table = table, .attrs = attrs, .align = align };
    g_autoptr(PangoLayout) sample = pango_layout_new(pdf->context);
    g_autoptr(PangoFontDescription) font = pango_font_description_from_string("DejaVu Sans 9");
    pango_layout_set_font_description(sample, font);
    pango_layout_set_wrap(sample, PANGO_WRAP_WORD_CHAR);
    g_auto(Row) header = { 0 };
    double page = pdf->bottom - pdf->top;
    gboolean keyed = needs_keys(table), legend = FALSE, need_header = TRUE;
    gboolean grid_ok = table->columns && size_columns(pdf, &grid, sample) &&
                       layout_row(pdf, &grid, 0, sample, &header) && header.height <= (table->rows ? page / 3 : page);
    /* A header-only table still has one item to paginate, in either format. */
    guint first = table->rows ? 1 : 0;
    for (guint r = first; r <= table->rows && ioc_pdf_ok(pdf); r++) {
        g_auto(Row) row = { 0 };
        gboolean fits = grid_ok && (!r || layout_row(pdf, &grid, r, sample, &row)) &&
                        header.height + row.height <= page;
        double keep = row.height;
        if (r == table->rows && table->footer && header.height + keep + NOTE_SPACE <= page)
            keep += NOTE_SPACE;
        if (r == first)
            introduction(pdf, table, fits ? header.height + keep : NOTE_SPACE);
        if (!fits) {
            if (!r || (keyed && !legend)) {
                record(pdf, &grid, 0, TRUE);
                legend = TRUE;
            }
            if (r)
                record(pdf, &grid, r, keyed);
            need_header = TRUE;
            continue;
        }
        need_header |= keep > pdf->bottom - pdf->y;
        if (!ioc_pdf_fit(pdf, keep + (need_header ? header.height : 0)))
            return;
        if (need_header)
            draw_row(pdf, &grid, &header, TRUE);
        if (r)
            draw_row(pdf, &grid, &row, FALSE);
        need_header = FALSE;
    }
    if (!need_header && ioc_pdf_ok(pdf))
        pdf->y = MIN(pdf->bottom, pdf->y + 7);
    if (table->footer && ioc_pdf_ok(pdf))
        ioc_pdf_text(pdf, table->footer, IOC_PDF_NOTE, 0, 0, NULL);
}

void ioc_pdf_table(IocPdf *pdf, const IocTable *table)
{
    ioc_pdf_styled_table(pdf, table, NULL, NULL);
}
