#pragma once

#include <glib.h>
#include <md4c.h>
#include <string.h>

#define MAX_MARKDOWN (1024 * 1024)
#define MAX_EVENTS 65536
#define MAX_DEPTH 64
#define REPORT_MARKDOWN_FLAGS (MD_FLAG_NOHTML | MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH | MD_FLAG_LATEXMATHSPANS)

/* md4c drops excess columns. Check for unconsumed values at row boundaries
 * before accepting either presentation, e.g. "| a|b | 27 |" in two columns. */
typedef struct {
    const GString *source;
    const char *tail;
    MD_BLOCKTYPE block;
} IocReportRow;

static inline void ioc_report_row_enter(IocReportRow *row, MD_BLOCKTYPE kind)
{
    row->block = kind;
    if (kind == MD_BLOCK_TABLE)
        row->tail = NULL;
}

static inline void ioc_report_row_mark(IocReportRow *row, const char *text, MD_SIZE len, gboolean destination)
{
    if (row->block != MD_BLOCK_TH && row->block != MD_BLOCK_TD)
        return;
    /* Generated fragments need not point into the input. Reference links
     * can point elsewhere; only a direct destination can anchor a row. */
    guintptr offset = (guintptr)text - (guintptr)row->source->str;
    if (offset > row->source->len || len > row->source->len - offset)
        return;
    const char *start = row->source->str + offset;
    if (!destination || (offset && start[-1] == '('))
        row->tail = start + len;
}

static inline gboolean ioc_report_row_complete(IocReportRow *row)
{
    if (!row->tail)
        return FALSE;
    /* Closing markup can follow the last text. Remember the next line in
     * case an empty row produces no callbacks; skip the header separator. */
    const char *tail = row->tail + strcspn(row->tail, "|\r\n");
    tail += strspn(tail, " \t|");
    if (*tail && *tail != '\r' && *tail != '\n')
        return FALSE;
    for (guint i = 0; i < (row->block == MD_BLOCK_TH ? 2u : 1u); i++) {
        tail += strcspn(tail, "\r\n");
        if (*tail == '\r')
            tail++;
        if (*tail == '\n')
            tail++;
    }
    row->tail = tail;
    return TRUE;
}
