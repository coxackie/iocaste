#include "html.h"

#include <string.h>

/* The flat reader, heading and clipboard cannot carry these distinctions.
 * In particular, don't turn 10³ into the number 103. */
static gboolean fits_style(const IocHtmlBlock *block, guint allowed)
{
    for (guint i = 0; block->runs && i < block->runs->len; i++) {
        IocHtmlRun run = g_array_index(block->runs, IocHtmlRun, i);
        if (run.style & ~allowed)
            return FALSE;
    }
    return TRUE;
}

static gboolean note(const IocHtmlBlock *block)
{
    return (block->kind == IOC_CAPTION || block->kind == IOC_PROSE) &&
           strlen(block->text) <= IOC_HTML_FIELD_LIMIT && fits_style(block, IOC_SMALL);
}

IocTable *ioc_html_table(const GPtrArray *blocks)
{
    if (!blocks || !blocks->len)
        return NULL;
    guint i = 0;
    const IocHtmlBlock *grid = blocks->pdata[i++];
    g_autoptr(IocTable) table = g_new0(IocTable, 1);
    if (note(grid) && i < blocks->len) {
        table->caption = g_strdup(grid->text);
        grid = blocks->pdata[i++];
    }
    if (grid->kind != IOC_GRID || grid->headings > 2 || grid->width * grid->height > blocks->len - i)
        return NULL;
    table->kind = IOC_TABLE_HTML;
    table->columns = grid->width;
    table->rows = grid->height - grid->headings;
    guint count = table->rows * table->columns;
    table->cells = g_new0(IocTableCell, count);
    if (!grid->headings)
        for (guint c = 0; c < table->columns; c++)
            table->titles[c] = g_strdup_printf("Column %u", c + 1);
    for (guint r = 0; r < grid->height; r++) {
        for (guint c = 0; c < grid->width; c++) {
            const IocHtmlBlock *cell = blocks->pdata[i++];
            guint styles = r < grid->headings ? (cell->th ? IOC_BOLD : 0) :
                           IOC_BOLD | IOC_ITALIC | IOC_MONO | IOC_SMALL | IOC_UNDERLINE;
            if (cell->kind != IOC_CELL || cell->width != 1 || cell->height != 1 || !fits_style(cell, styles))
                return NULL;
            if (r < grid->headings) {
                if (!r)
                    table->titles[c] = g_strdup(cell->text);
                else if (*cell->text) {
                    char *first = table->titles[c];
                    table->titles[c] = g_strconcat(first, "\n", cell->text, NULL);
                    g_free(first);
                }
                continue;
            }
            if (!c && r == grid->headings)
                table->row_headers = cell->th;
            if (cell->th != (!c && table->row_headers) || cell->th != cell->row_heading)
                return NULL;
            guint index = (r - grid->headings) * grid->width + c;
            table->cells[index] = (IocTableCell){ g_strdup(cell->text), IOC_TABLE_TEXT };
            if (cell->runs) {
                if (!table->styles)
                    table->styles = g_new0(GArray *, count);
                table->styles[index] = g_array_ref(cell->runs);
            }
        }
    }
    if (i < blocks->len) {
        const IocHtmlBlock *footer = blocks->pdata[i++];
        if (!note(footer) || i != blocks->len)
            return NULL;
        table->footer = g_strdup(footer->text);
    }
    return g_steal_pointer(&table);
}

IocTable *ioc_table_html(yyjson_val *value)
{
    g_autoptr(GPtrArray) blocks = ioc_html_parse(value);
    return ioc_html_table(blocks);
}
