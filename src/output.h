#pragma once

#include <gio/gio.h>
#include "table.h"

typedef struct IocOutput IocOutput;
typedef struct IocPayload IocPayload;

IocOutput *ioc_output_new(void);
void ioc_output_free(IocOutput *out);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocOutput, ioc_output_free)

gboolean ioc_output_push(IocOutput *out, const char *type, const char *content_json, GError **error);
gboolean ioc_output_count(const IocOutput *out, guint64 *count);
/* Validate a complete OutputModel.outputs snapshot without touching previous.
 * Preserve revisions only for unchanged bundles in the same position. */
IocOutput *ioc_output_replacement(const IocOutput *previous, yyjson_val *records, gsize budget, gsize *used);

/* Owned nbformat snapshot, including any shell-only error. */
char *ioc_output_json(IocOutput *out);
/* Owned transient ID at an nbformat output ordinal, not a preview block index. */
GBytes *ioc_output_display_id(const IocOutput *out, guint index);
/* Only a top-level execution watches prior outputs. Register once per slot,
 * before pushing events. Observed replacements are borrowed until mutation. */
#define IOC_DISPLAY_ID_LIMIT 1024u
GBytes *ioc_output_display_key(const IocOutput *out, guint index);
void ioc_output_watch(IocOutput *out, GBytes *key);
gboolean ioc_output_has_updates(const IocOutput *out);
yyjson_val *ioc_output_update(const IocOutput *out, GBytes *key);
/* Count shared update_display_data payloads once per destination before copying. */
char *ioc_output_feedback(IocOutput *out, gsize budget);

/* Non-overlapping UTF-8 byte ranges in the filtered preview. */
typedef struct {
    guint start, end;
    guint foreground;  /* Basic SGR 30–37, or 0 for the theme default. */
    gboolean bold;
} IocSpan;

/* A text run, one error or a MIME bundle with its literal fallback. The array
 * owns the blocks, strings and spans. JSON is borrowed until the next mutation.
 * Nonzero revisions identify unchanged bundles within one live request. */
typedef struct {
    char *text;
    yyjson_val *data;
    yyjson_val *metadata;
    guint revision;
    GArray *spans;  /* IocSpan, or NULL */
    guint ordinal;  /* Zero-based nbformat output index, G_MAXUINT for mixed or unknown records. */
    gboolean truncated;  /* Budget-limited, not just missing an alternative. */
    yyjson_val *record;  /* Original bundle envelope, borrowed just like data. */
    IocPayload *payload; /* Borrowed, only for live bundles. */
    gboolean error;  /* A protocol error, never inferred from stream text. */
    guint trace_len;  /* Traceback bytes before a supplemental summary, or zero. */
} IocBlock;

/* Widget views share the live record, not one decoded table per button. */
IocTableKind ioc_block_table_kind(const IocBlock *block);
IocPayload *ioc_payload_ref(IocPayload *payload);
void ioc_payload_unref(IocPayload *payload);
IocTable *ioc_payload_table(IocPayload *payload); /* New snapshot, independent of the record. */

#define IOC_OUTPUT_PREVIEW_LIMIT (32 * 1024)
GPtrArray *ioc_output_blocks(IocOutput *out, gboolean complete);
GPtrArray *ioc_output_saved_blocks(yyjson_val *outputs);
/* Same ownership and terminal semantics, with independent per-cell publication
 * limits (including omission notices). A skipped JSON value never falls back. */
#define IOC_OUTPUT_REPORT_LIMIT (1024u * 1024)
GPtrArray *ioc_output_report_blocks(yyjson_val *outputs);
/* Bounded literal preview of one text/plain MIME value, without terminal escapes. */
char *ioc_output_plain_text(yyjson_val *value);
/* Exact, bounded text/plain sibling for clipboard use, or NULL. */
char *ioc_output_copy_plain(yyjson_val *data);
/* Plain text, not markup: the caller escapes it for the destination. */
char *ioc_output_notice(yyjson_val *data, const char *reason);

/* Owned, terminal-filtered text or indented JSON for one original output.
 * Pass NULL for streams/errors. Never returns a truncated representation. */
#define IOC_OUTPUT_READER_LIMIT (1024u * 1024)
char *ioc_output_read_text(yyjson_val *output, const char *mime);
