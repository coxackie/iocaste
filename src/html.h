#pragma once

#include "table.h"

#define IOC_HTML_FIELD_LIMIT 1024u

/* Text offsets are UTF-8 bytes. Only these presentation hints cross the
 * parser boundary; never expose a DOM, stylesheet or attribute to GTK. */
typedef enum {
    IOC_BOLD = 1, IOC_ITALIC = 2, IOC_MONO = 4, IOC_SMALL = 8,
    IOC_SUP = 16, IOC_SUB = 32, IOC_STRIKE = 64, IOC_UNDERLINE = 128
} IocHtmlStyle;

typedef struct {
    guint start, end, style;
} IocHtmlRun;

typedef enum {
    IOC_TEXT, IOC_PROSE, IOC_CAPTION, IOC_HEADING, IOC_PRE, IOC_ITEM, IOC_FORMULA, IOC_GRID, IOC_CELL
} IocHtmlKind;

/* A grid is followed by its cells in source order, each with its actual
 * extent. A spanning cell never generates extra values. */
typedef struct {
    IocHtmlKind kind;
    char *text;
    GArray *runs;
    guint number;  /* Heading level or list ordinal (zero for bullets). */
    guint column, row, width, height;
    guint headings;
    gboolean th, row_heading;
} IocHtmlBlock;

/* Owned array of owned blocks, independent of the original MIME value. */
GPtrArray *ioc_html_parse(yyjson_val *value);
IocTable *ioc_html_table(const GPtrArray *blocks);
