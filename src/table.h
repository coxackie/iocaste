#pragma once

#include <glib.h>
#include <yyjson.h>

#define IOC_TABLE_MIME "application/vnd.dataresource+json"
#define IOC_TABLE_MAX_ROWS 2048u
#define IOC_TABLE_MAX_COLUMNS 32u
#define IOC_TABLE_MAX_CELLS 16384u
#define IOC_TABLE_MAX_BYTES (1024u * 1024)

typedef enum { IOC_TABLE_RESOURCE, IOC_TABLE_CSV, IOC_TABLE_HTML, IOC_TABLE_NONE } IocTableKind;
typedef enum { IOC_TABLE_NULL, IOC_TABLE_TEXT, IOC_TABLE_NUMBER, IOC_TABLE_BOOL } IocTableType;

typedef struct {
    char *text;  /* Exact UTF-8 or numeric token. NULL only for a JSON null. */
    IocTableType type;
} IocTableCell;

/* Immutable owned snapshot. Source ordinals, never producer keys, identify rows. */
typedef struct {
    IocTableKind kind;
    guint rows, columns;
    char *titles[IOC_TABLE_MAX_COLUMNS];
    IocTableCell *cells;  /* Row major, excluding headers. */
    GArray **styles;  /* Optional per-cell HTML text runs. */
    char *caption, *footer;
    gboolean row_headers;
} IocTable;

static inline const IocTableCell *ioc_table_cell(const IocTable *table, guint row, guint column)
{
    return &table->cells[row * table->columns + column];
}

/* Require unambiguous routing keys on a display/result record or live content. */
yyjson_val *ioc_table_data(yyjson_val *record);
yyjson_val *ioc_table_value(yyjson_val *data, IocTableKind kind);

/* Parse a borrowed MIME bundle (YYJSON_READ_NUMBER_AS_RAW); never retain its storage. */
IocTable *ioc_table_parse(yyjson_val *data, IocTableKind kind);
/* Complete small grid for an audience slide, or NULL to use the alternative. */
IocTable *ioc_table_slide(yyjson_val *record);
void ioc_table_free(IocTable *table);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocTable, ioc_table_free)

/* Private decoder for one original text/html MIME value, including string parts. */
IocTable *ioc_table_html(yyjson_val *value);
