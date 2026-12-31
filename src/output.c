#include "output.h"
#include "nbjson.h"

#include <string.h>

typedef enum { UNKNOWN, STREAM, RESULT, DISPLAY, ERROR_OUTPUT, INPUT, REPLY, CLEAR, UPDATE } Kind;

static const char *const types[] = {
    [STREAM] = "stream", [RESULT] = "execute_result", [DISPLAY] = "display_data",
    [ERROR_OUTPUT] = "error", [INPUT] = "execute_input", [REPLY] = "execute_reply",
    [CLEAR] = "clear_output", [UPDATE] = "update_display_data",
};

/* A single update can replace several outputs. Share the new document, not
 * the original result type/count, and release superseded images immediately. */
typedef struct IocPayload {
    yyjson_doc *doc;
    guint revision;
    yyjson_val *id;
    gsize update_cost;
    gboolean checked;
    IocTableKind table;
} Payload;

typedef struct {
    guint targets;
    Payload *latest;
} Watch;

#define MAX_FANOUT 256u
#define UPDATE_BYTES (32u << 20)
#define UPDATE_WORK (4u << 20)

typedef struct {
    Kind kind;
    Payload *payload;
    gboolean has_count;
    guint64 count;
    GString *name, *text;  /* Streams keep decoded bytes instead of per-chunk documents. */
} Item;

struct IocOutput {
    GArray *items;
    GHashTable *watches;
    gsize local_cost, watched_cost;
    guint update_work;
    guint revision;
    yyjson_doc *reply_error;
    gboolean saw_error;
    gboolean wait;
    gboolean has_count;
    guint64 count;
};

static void payload_clear(gpointer data)
{
    Payload *payload = data;
    yyjson_doc_free(payload->doc);
}

IocPayload *ioc_payload_ref(IocPayload *payload)
{
    return g_rc_box_acquire(payload);
}

void ioc_payload_unref(IocPayload *payload)
{
    g_rc_box_release_full(payload, payload_clear);
}

IocTableKind ioc_block_table_kind(const IocBlock *block)
{
    Payload *payload = block->payload;
    if (payload && payload->checked)
        return payload->table;
    yyjson_val *data = ioc_table_data(block->record);
    IocTableKind kind = IOC_TABLE_NONE;
    for (guint i = 0; data && i < IOC_TABLE_NONE; i++) {
        g_autoptr(IocTable) table = ioc_table_parse(data, i);
        if (table) {
            kind = i;
            break;
        }
    }
    if (payload) {
        payload->checked = TRUE;
        payload->table = kind;
    }
    return kind;
}

IocTable *ioc_payload_table(IocPayload *payload)
{
    return ioc_table_parse(ioc_table_data(yyjson_doc_get_root(payload->doc)), payload->table);
}

static yyjson_val *display_id(yyjson_doc *doc)
{
    yyjson_val *transient = yyjson_obj_get(yyjson_doc_get_root(doc), "transient");
    return yyjson_obj_get(transient, "display_id");
}

static Payload *payload_new(IocOutput *out, yyjson_doc *doc)
{
    Payload *payload = g_rc_box_new(Payload);
    *payload = (Payload){ .doc = doc, .revision = ++out->revision, .id = display_id(doc) };
    return payload;
}

static void watch_free(gpointer data)
{
    Watch *watch = data;
    if (watch->latest)
        ioc_payload_unref(watch->latest);
    g_free(watch);
}

static void item_clear(gpointer data)
{
    Item *item = data;
    if (item->payload)
        ioc_payload_unref(item->payload);
    if (item->text) {
        g_string_free(item->name, TRUE);
        g_string_free(item->text, TRUE);
    }
}

IocOutput *ioc_output_new(void)
{
    IocOutput *out = g_new0(IocOutput, 1);
    out->items = g_array_new(FALSE, FALSE, sizeof(Item));
    g_array_set_clear_func(out->items, item_clear);
    return out;
}

void ioc_output_free(IocOutput *out)
{
    if (!out)
        return;
    g_array_unref(out->items);
    g_clear_pointer(&out->watches, g_hash_table_unref);
    yyjson_doc_free(out->reply_error);
    g_free(out);
}

gboolean ioc_output_count(const IocOutput *out, guint64 *count)
{
    if (!out->has_count)
        return FALSE;
    *count = out->count;
    return TRUE;
}

static Kind kind_of(const char *name, gsize len)
{
    for (guint i = 1; i < G_N_ELEMENTS(types); i++) {
        if (strlen(types[i]) == len && memcmp(types[i], name, len) == 0)
            return i;
    }
    return UNKNOWN;
}

/* Validate the whole nbformat string array before using any part of it. */
static gboolean fits_text(yyjson_val *value, gsize limit)
{
    if (yyjson_is_str(value))
        return yyjson_get_len(value) <= limit;
    if (!yyjson_is_arr(value))
        return FALSE;
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(value, i, n, part) {
        if (!yyjson_is_str(part) || yyjson_get_len(part) > limit)
            return FALSE;
        limit -= yyjson_get_len(part);
    }
    return TRUE;
}

/* Called only for a validated nbformat string or string array. */
static void append_text(GString *dest, yyjson_val *text)
{
    if (yyjson_is_str(text)) {
        g_string_append_len(dest, yyjson_get_str(text), yyjson_get_len(text));
        return;
    }
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(text, i, n, part)
        g_string_append_len(dest, yyjson_get_str(part), yyjson_get_len(part));
}

static void append_stream(GArray *items, yyjson_val *name, yyjson_val *text)
{
    const char *str = name ? yyjson_get_str(name) : "stdout";
    gsize len = name ? yyjson_get_len(name) : strlen(str);
    Item *last = items->len ? &g_array_index(items, Item, items->len - 1) : NULL;
    if (!last || last->kind != STREAM || last->name->len != len || memcmp(last->name->str, str, len)) {
        Item item = { .kind = STREAM, .name = g_string_new_len(str, len), .text = g_string_new(NULL) };
        g_array_append_val(items, item);
        last = &g_array_index(items, Item, items->len - 1);
    }
    append_text(last->text, text);
}

static GBytes *item_key(const IocOutput *out, guint index, gsize limit)
{
    if (index >= out->items->len)
        return NULL;
    const Item *item = &g_array_index(out->items, Item, index);
    if (item->kind != DISPLAY && item->kind != RESULT)
        return NULL;
    yyjson_val *id = item->payload->id;
    if (!yyjson_is_str(id) || !yyjson_get_len(id) || yyjson_get_len(id) > limit)
        return NULL;
    return g_bytes_new(yyjson_get_str(id), yyjson_get_len(id));
}

GBytes *ioc_output_display_id(const IocOutput *out, guint index)
{
    return item_key(out, index, G_MAXSIZE);
}

GBytes *ioc_output_display_key(const IocOutput *out, guint index)
{
    return item_key(out, index, IOC_DISPLAY_ID_LIMIT);
}

void ioc_output_watch(IocOutput *out, GBytes *key)
{
    if (!out->watches)
        out->watches = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify)g_bytes_unref, watch_free);
    Watch *watch = g_hash_table_lookup(out->watches, key);
    if (!watch) {
        watch = g_new0(Watch, 1);
        g_hash_table_insert(out->watches, g_bytes_ref(key), watch);
    }
    watch->targets++;
}

gboolean ioc_output_has_updates(const IocOutput *out)
{
    return out->watched_cost != 0;
}

yyjson_val *ioc_output_update(const IocOutput *out, GBytes *key)
{
    Watch *watch = out->watches ? g_hash_table_lookup(out->watches, key) : NULL;
    return watch && watch->latest ? yyjson_doc_get_root(watch->latest->doc) : NULL;
}

static void update_displays(IocOutput *out, yyjson_doc *doc)
{
    g_autoptr(yyjson_doc) owned = doc;
    yyjson_val *id = display_id(doc);
    gsize len = yyjson_get_len(id);
    if (!yyjson_is_str(id) || !len || len > IOC_DISPLAY_ID_LIMIT ||
        out->items->len >= UPDATE_WORK - out->update_work)
        return;
    out->update_work += out->items->len + 1;
    g_autoptr(GBytes) key = g_bytes_new_static(yyjson_get_str(id), len);
    Watch *watch = out->watches ? g_hash_table_lookup(out->watches, key) : NULL;
    guint remote = watch ? watch->targets : 0, local = 0;
    if (remote > MAX_FANOUT)
        return;
    guint indices[MAX_FANOUT];
    gsize retained = out->local_cost;
    for (guint i = 0; i < out->items->len; i++) {
        Item *item = &g_array_index(out->items, Item, i);
        if ((item->kind == DISPLAY || item->kind == RESULT) &&
            yyjson_equals_strn(item->payload->id, yyjson_get_str(id), len)) {
            if (remote + local == MAX_FANOUT)
                return;
            indices[local++] = i;
            retained -= item->payload->update_cost;
        }
    }
    if (!remote && !local)
        return;

    /* Charge the expanded destinations, including the cost of many tiny JSON
     * values, before replacing ANY slot. Superseded frames release their share. */
    gsize prior = watch && watch->latest ? remote * watch->latest->update_cost : 0;
    gsize room = (UPDATE_BYTES - retained - (out->watched_cost - prior)) / (remote + local);
    gsize bytes = yyjson_doc_get_read_size(doc), nodes = yyjson_doc_get_val_count(doc);
    if (bytes > room || nodes > (room - bytes) / 64)
        return;
    Payload *replacement = payload_new(out, g_steal_pointer(&owned));
    replacement->update_cost = bytes + 64 * nodes;
    out->local_cost = retained + local * replacement->update_cost;
    out->watched_cost = out->watched_cost - prior + remote * replacement->update_cost;
    for (guint i = 0; i < local; i++) {
        Item *item = &g_array_index(out->items, Item, indices[i]);
        ioc_payload_unref(item->payload);
        item->payload = ioc_payload_ref(replacement);
    }
    if (watch) {
        if (watch->latest)
            ioc_payload_unref(watch->latest);
        watch->latest = ioc_payload_ref(replacement);
    }
    ioc_payload_unref(replacement);
}

gboolean ioc_output_push(IocOutput *out, const char *type, const char *content_json, GError **error)
{
    Kind kind = kind_of(type, strlen(type));
    if (kind == UNKNOWN)
        return TRUE;
    gsize length = content_json ? strlen(content_json) : 0;
    if (kind == UPDATE && length > UPDATE_BYTES)
        return TRUE;
    g_autoptr(yyjson_doc) doc = content_json ? yyjson_read(content_json, length, YYJSON_READ_NUMBER_AS_RAW) : NULL;
    yyjson_val *obj = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(obj))
        goto invalid;
    if (kind == CLEAR) {
        yyjson_val *wait = yyjson_obj_get(obj, "wait");
        if (wait && !yyjson_is_bool(wait))
            goto invalid;
        out->wait = yyjson_is_true(wait);
        if (!out->wait) {
            g_array_set_size(out->items, 0);
            out->local_cost = 0;
        }
        return TRUE;
    }

    Item item = { .kind = kind };
    yyjson_val *name = NULL, *text = NULL;
    if (kind == STREAM) {
        name = yyjson_obj_get(obj, "name");
        text = yyjson_obj_get(obj, "text");
        if ((name && !yyjson_is_str(name)) || !fits_text(text, G_MAXSIZE))
            goto invalid;
    } else if (kind == DISPLAY || kind == RESULT || kind == UPDATE) {
        yyjson_val *metadata = yyjson_obj_get(obj, "metadata");
        if (!yyjson_is_obj(yyjson_obj_get(obj, "data")) || (metadata && !yyjson_is_obj(metadata)))
            goto invalid;
        if (kind == UPDATE) {
            /* An update is not a new output and does not consume a deferred clear. */
            update_displays(out, g_steal_pointer(&doc));
            return TRUE;
        }
    } else if (kind == ERROR_OUTPUT || kind == REPLY) {
        yyjson_val *trace = yyjson_obj_get(obj, "traceback");
        if (trace && !fits_text(trace, G_MAXSIZE))
            goto invalid;
    }
    if (kind == INPUT || kind == RESULT || kind == REPLY) {
        yyjson_val *value = yyjson_obj_get(obj, "execution_count");
        if (value && !yyjson_is_null(value)) {
            if (!unsigned_field(value, &item.count))
                goto invalid;
            item.has_count = TRUE;
            if (kind == REPLY || !out->has_count) {
                out->count = item.count;
                out->has_count = TRUE;
            }
        }
    }
    if (kind == INPUT)
        return TRUE;
    if (kind == REPLY) {
        yyjson_val *status = yyjson_obj_get(obj, "status");
        if (!out->saw_error && yyjson_is_str(status) && !yyjson_equals_str(status, "ok")) {
            yyjson_doc_free(out->reply_error);
            out->reply_error = g_steal_pointer(&doc);
        }
        return TRUE;
    }

    if (out->wait) {
        g_array_set_size(out->items, 0);
        out->local_cost = 0;
        out->wait = FALSE;
    }
    if (kind == STREAM) {
        append_stream(out->items, name, text);
    } else {
        if (kind == ERROR_OUTPUT) {
            /* Clearing an IOPub error must not resurrect it via the shell. */
            out->saw_error = TRUE;
            g_clear_pointer(&out->reply_error, yyjson_doc_free);
        }
        item.payload = payload_new(out, g_steal_pointer(&doc));
        g_array_append_val(out->items, item);
    }
    return TRUE;

invalid:
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid %s content", type);
    return FALSE;
}

IocOutput *ioc_output_replacement(const IocOutput *previous, yyjson_val *records, gsize budget, gsize *used)
{
    *used = 0;
    if (!yyjson_is_arr(records) || yyjson_arr_size(records) > 256)
        return NULL;
    g_autoptr(IocOutput) out = ioc_output_new();
    out->revision = previous ? previous->revision : 0;
    gsize total = 0;
    size_t i, n;
    yyjson_val *record;
    yyjson_arr_foreach(records, i, n, record) {
        yyjson_val *type = yyjson_obj_get(record, "output_type");
        if (!yyjson_is_str(type))
            return NULL;
        Kind kind = kind_of(yyjson_get_str(type), yyjson_get_len(type));
        if (kind == ERROR_OUTPUT) {
            yyjson_val *name = yyjson_obj_get(record, "ename"), *value = yyjson_obj_get(record, "evalue");
            if ((name && !yyjson_is_str(name)) || (value && !yyjson_is_str(value)))
                return NULL;
        } else if (kind != STREAM && kind != DISPLAY && kind != RESULT) {
            return NULL;
        }
        gsize size;
        g_autofree char *json = yyjson_val_write(record, 0, &size);
        if (!json || size > budget - total || !ioc_output_push(out, types[kind], json, NULL))
            return NULL;
        total += size;

        /* Adjacent streams can coalesce. Compare the whole bundle (including
         * metadata and unknown keys) at its resulting accumulator position. */
        guint index = out->items->len - 1;
        if ((kind == DISPLAY || kind == RESULT) && previous && index < previous->items->len) {
            const Item *old = &g_array_index(previous->items, Item, index);
            if (old->kind == kind && yyjson_doc_get_read_size(old->payload->doc) == size) {
                g_autofree char *prior = yyjson_write(old->payload->doc, 0, NULL);
                if (prior && g_str_equal(json, prior)) {
                    Item *item = &g_array_index(out->items, Item, index);
                    /* Share unchanged widget records across views and updates.
                     * A charged display update belongs to its original accumulator. */
                    if (!old->payload->update_cost) {
                        ioc_payload_unref(item->payload);
                        item->payload = ioc_payload_ref(old->payload);
                    } else {
                        item->payload->revision = old->payload->revision;
                    }
                }
            }
        }
    }
    *used = total;
    return g_steal_pointer(&out);
}

static const char *error_fallback(yyjson_val *content)
{
    yyjson_val *status = yyjson_obj_get(content, "status");
    gboolean aborted = yyjson_equals_str(status, "abort") || yyjson_equals_str(status, "aborted");
    return aborted ? "Execution aborted" : "Execution failed";
}

static gboolean write_error(yyjson_mut_doc *doc, yyjson_mut_val *obj, yyjson_val *content)
{
    yyjson_val *name = yyjson_obj_get(content, "ename");
    yyjson_val *value = yyjson_obj_get(content, "evalue");
    yyjson_val *trace = yyjson_obj_get(content, "traceback");
    const char *fallback = error_fallback(content);
    yyjson_mut_val *lines = yyjson_is_arr(trace) ? yyjson_val_mut_copy(doc, trace) : yyjson_mut_arr(doc);
    if (yyjson_is_str(trace) && !yyjson_mut_arr_append(lines, yyjson_val_mut_copy(doc, trace)))
        return FALSE;
    return yyjson_mut_obj_add_val(doc, obj, "ename", yyjson_is_str(name) ?
                                  yyjson_val_mut_copy(doc, name) : yyjson_mut_str(doc, fallback)) &&
           yyjson_mut_obj_add_val(doc, obj, "evalue", yyjson_is_str(value) ?
                                  yyjson_val_mut_copy(doc, value) : yyjson_mut_str(doc, "")) &&
           yyjson_mut_obj_add_val(doc, obj, "traceback", lines);
}

/* Select nbformat fields, not the whole protocol content (transient IDs,
 * reply status, user expressions, etc.). MIME values remain opaque. */
static gboolean write_item(yyjson_mut_doc *doc, yyjson_mut_val *array, const Item *item)
{
    yyjson_mut_val *obj = yyjson_mut_arr_add_obj(doc, array);
    if (!yyjson_mut_obj_add_str(doc, obj, "output_type", types[item->kind]))
        return FALSE;
    if (item->kind == STREAM)
        return yyjson_mut_obj_add_strn(doc, obj, "name", item->name->str, item->name->len) &&
               yyjson_mut_obj_add_strn(doc, obj, "text", item->text->str, item->text->len);
    yyjson_val *content = yyjson_doc_get_root(item->payload->doc);
    if (item->kind == ERROR_OUTPUT)
        return write_error(doc, obj, content);
    if (item->kind == RESULT) {
        yyjson_mut_val *number = item->has_count ? yyjson_mut_uint(doc, item->count) : yyjson_mut_null(doc);
        if (!yyjson_mut_obj_add_val(doc, obj, "execution_count", number))
            return FALSE;
    }
    yyjson_val *data = yyjson_obj_get(content, "data");
    yyjson_val *metadata = yyjson_obj_get(content, "metadata");
    yyjson_mut_val *meta = metadata ? yyjson_val_mut_copy(doc, metadata) : yyjson_mut_obj(doc);
    return yyjson_mut_obj_add_val(doc, obj, "data", yyjson_val_mut_copy(doc, data)) &&
           yyjson_mut_obj_add_val(doc, obj, "metadata", meta);
}

char *ioc_output_json(IocOutput *out)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *array = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, array);
    for (guint i = 0; i < out->items->len; i++) {
        if (!write_item(doc, array, &g_array_index(out->items, Item, i)))
            return NULL;
    }
    if (out->reply_error) {
        Payload payload = { .doc = out->reply_error };
        Item fallback = { .kind = ERROR_OUTPUT, .payload = &payload };
        if (!write_item(doc, array, &fallback))
            return NULL;
    }
    return yyjson_mut_write(doc, 0, NULL);
}

char *ioc_output_feedback(IocOutput *out, gsize budget)
{
    gsize remaining = budget;
    for (guint i = 0; i < out->items->len; i++) {
        Item *item = &g_array_index(out->items, Item, i);
        gsize len = item->payload ? yyjson_doc_get_read_size(item->payload->doc) :
                                    item->name->len + item->text->len;
        if (len > remaining)
            return NULL;
        remaining -= len;
    }
    g_autofree char *json = ioc_output_json(out);
    return json && strlen(json) <= budget ? g_steal_pointer(&json) : NULL;
}

#define PREVIEW_LIMIT IOC_OUTPUT_PREVIEW_LIMIT
#define WORK_LIMIT (4 * PREVIEW_LIMIT)
#define BLOCK_LIMIT 256
#define SPAN_LIMIT 512
#define COPY_LIMIT (64 * 1024)
#define REPORT_BLOCK_LIMIT 2048u
#define REPORT_WORK_LIMIT (4 * IOC_OUTPUT_REPORT_LIMIT)
#define REPORT_SPAN_LIMIT 16384u
#define TRUNCATED "\n[… output truncated …]"
#define JSON_OMITTED "[… output truncated: application/json omitted …]"

typedef struct {
    char *text;
    gboolean truncated;
} Summary;

typedef struct {
    GPtrArray *blocks;
    GString *text;
    guint used, work, inspected, ordinal, stream_ordinal;
    guint limit;  /* Excludes space reserved for upcoming error summaries. */
    Summary *errors;
    guint remaining_errors;
    gboolean truncated, marked;
    gboolean report, omitted, json_omitted;
    guint notices, unstyled;
    char *json_buffer;
    gboolean start, cr, stderr_stream;
    const char *stream;
    gsize name_len, line;
    enum { PLAIN, ESCAPE, INTERMEDIATE, CSI, CONTROL, CONTROL_ESCAPE } ansi;
    char params[64];
    guint nparams;
    gboolean styled, bold;
    guint foreground, span_count;
    GArray *spans;
} Preview;

static guint work_limit(const Preview *p)
{
    return p->report ? REPORT_WORK_LIMIT : WORK_LIMIT;
}

/* Bound invisible work too: empty elements and discarded terminal sequences. */
static gboolean more(Preview *p)
{
    if (++p->work > (p->blocks ? work_limit(p) : 4 * p->limit))
        p->truncated = TRUE;
    return !p->truncated;
}

/* Saved streams require field lookups that merged live streams don't. Keep
 * structural work separate so the same bytes reach the same frame limit. */
static yyjson_val *preview_get(Preview *p, yyjson_val *obj, const char *field)
{
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(obj, i, n, key, value) {
        if (p->truncated || p->inspected >= work_limit(p)) {
            p->truncated = TRUE;
            break;
        }
        p->inspected++;
        if (yyjson_equals_str(key, field))
            return value;
    }
    return NULL;
}

static void reset_run(Preview *p, gboolean styled)
{
    p->start = TRUE;
    p->stream = NULL;
    p->stderr_stream = p->cr = FALSE;
    p->ansi = PLAIN;
    p->styled = styled;
    p->bold = FALSE;
    p->foreground = 0;
}

/* Commit only a complete, bounded SGR. In particular never interpret the
 * components of an extended colour as separate style instructions. */
static void sgr(Preview *p)
{
    gboolean bold = p->bold;
    guint foreground = p->foreground, code = 0;
    for (guint i = 0; i <= p->nparams; i++) {
        char ch = i == p->nparams ? ';' : p->params[i];
        if (g_ascii_isdigit(ch) && code < 1000) {
            code = code * 10 + (ch - '0');
            continue;
        }
        if (ch != ';' || code == 38 || code == 48 || code == 58)
            return;
        if (!code) {
            bold = FALSE;
            foreground = 0;
        } else if (code == 1 || code == 22) {
            bold = code == 1;
        } else if (code == 39) {
            foreground = 0;
        } else if (code >= 30 && code <= 37) {
            foreground = code;
        } else if (code >= 90 && code <= 97) {
            foreground = code - 60;
        }
        code = 0;
    }
    p->bold = bold;
    p->foreground = foreground;
}

static gboolean visible(Preview *p, gunichar ch)
{
    if (p->ansi == CONTROL || p->ansi == CONTROL_ESCAPE) {
        if (ch == '\a' || ch == 0x9c || (p->ansi == CONTROL_ESCAPE && ch == '\\'))
            p->ansi = PLAIN;
        else
            p->ansi = ch == 0x1b ? CONTROL_ESCAPE : CONTROL;
    } else if (ch == 0x1b) {
        p->ansi = ESCAPE;
    } else if (ch == 0x9b || (p->ansi == ESCAPE && ch == '[')) {
        p->ansi = CSI;
        p->nparams = 0;
    } else if (ch == 0x90 || ch == 0x98 || ch == 0x9d || ch == 0x9e || ch == 0x9f ||
               (p->ansi == ESCAPE && ch && ch < 128 && strchr("PX]^_", ch))) {
        p->ansi = CONTROL;
    } else if (p->ansi == CSI) {
        if (ch >= '@' && ch <= '~') {
            if (ch == 'm' && p->styled && p->nparams < sizeof p->params)
                sgr(p);
            p->ansi = PLAIN;
        } else if (ch >= ' ' && ch <= '?' && p->nparams < sizeof p->params) {
            p->params[p->nparams++] = ch;
        } else {
            p->nparams = sizeof p->params;
        }
    } else if (p->ansi == ESCAPE || p->ansi == INTERMEDIATE) {
        p->ansi = ch >= ' ' && ch <= '/' ? INTERMEDIATE : PLAIN;
    } else if (ch == '\r' && p->stream) {
        p->cr = TRUE;
    } else {
        return ch == 0 || ch == '\n' || ch == '\t' || !g_unichar_iscntrl(ch);
    }
    return FALSE;
}

static void style_char(Preview *p, guint start)
{
    if (!p->bold && !p->foreground)
        return;
    if (!p->spans)
        p->spans = g_array_new(FALSE, FALSE, sizeof(IocSpan));
    if (p->spans->len) {
        IocSpan *last = &g_array_index(p->spans, IocSpan, p->spans->len - 1);
        if (last->end == start && last->bold == p->bold && last->foreground == p->foreground) {
            last->end = p->text->len;
            return;
        }
    }
    if (p->span_count < (p->report ? REPORT_SPAN_LIMIT : SPAN_LIMIT)) {
        IocSpan span = { start, p->text->len, p->foreground, p->bold };
        g_array_append_val(p->spans, span);
        p->span_count++;
    } else if (p->report && !p->unstyled) {
        p->unstyled = p->text->len;
    }
}

static void discard_line(Preview *p)
{
    g_string_truncate(p->text, p->line);
    if (p->unstyled > p->line)
        p->unstyled = 0;
    while (p->spans && p->spans->len) {
        IocSpan *last = &g_array_index(p->spans, IocSpan, p->spans->len - 1);
        if (last->start < p->line) {
            last->end = MIN(last->end, p->line);
            break;
        }
        g_array_set_size(p->spans, p->spans->len - 1);
        p->span_count--;
    }
}

static void preview_text(Preview *p, const char *str, gsize length)
{
    const char *end = str + length;
    for (; str < end && more(p); str = g_utf8_next_char(str)) {
        gunichar ch = g_utf8_get_char(str);
        if (!visible(p, ch))
            continue;
        /* Wait for printable content: CRLF commits, a trailing CR retains
         * the last frame, and a rewrite cannot reach the channel prefix. */
        if (p->cr && ch != '\n' && !p->start)
            discard_line(p);
        p->cr = FALSE;
        gsize before = p->text->len;
        if (p->start) {
            if (before && p->text->str[before - 1] != '\n')
                g_string_append_c(p->text, '\n');
            if (p->stderr_stream)
                g_string_append(p->text, "[stderr] ");
            p->line = p->text->len;
            p->start = FALSE;
        }
        guint start = p->text->len;
        g_string_append_unichar(p->text, ch ? ch : 0x2400);
        if (p->used + p->text->len > p->limit) {
            g_string_truncate(p->text, before);
            p->truncated = TRUE;
            break;
        }
        if (ch == '\n')
            p->line = p->text->len;
        else
            style_char(p, start);
    }
}

static void preview_field(Preview *p, yyjson_val *value, gboolean lines)
{
    if (yyjson_is_str(value)) {
        preview_text(p, yyjson_get_str(value), yyjson_get_len(value));
        return;
    }
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(value, i, n, part) {
        if (!more(p))
            break;
        if (!yyjson_is_str(part))
            continue;
        if (lines && i)
            preview_text(p, "\n", 1);
        preview_text(p, yyjson_get_str(part), yyjson_get_len(part));
    }
}

char *ioc_output_plain_text(yyjson_val *value)
{
    Preview p = { .text = g_string_new(NULL), .limit = PREVIEW_LIMIT };
    preview_field(&p, value, FALSE);
    if (p.truncated)
        g_string_append(p.text, "\n…");
    return g_string_free(p.text, FALSE);
}

static void preview_stream(Preview *p, const char *name, gsize len)
{
    /* Control sequences and carriage returns can span records in one preview. */
    p->stream_ordinal = p->stream || p->text->len ? G_MAXUINT : p->ordinal;
    if (!name) {
        name = "stdout";
        len = strlen(name);
    }
    if (p->stream && p->name_len == len) {
        if (p->report) {
            if (len > REPORT_WORK_LIMIT - p->inspected) {
                p->truncated = TRUE;
                return;
            }
            p->inspected += len;
        }
        if (!memcmp(p->stream, name, len))
            return;
    }
    reset_run(p, TRUE);
    p->stream = name;
    p->name_len = len;
    p->stderr_stream = len == strlen("stderr") && !memcmp(name, "stderr", len);
}

static void block_free(gpointer data)
{
    IocBlock *block = data;
    g_free(block->text);
    g_clear_pointer(&block->spans, g_array_unref);
    g_free(block);
}

static IocBlock *flush(Preview *p, yyjson_val *data, yyjson_val *metadata, guint revision)
{
    guint bytes = p->text->len;
    if (p->report && (p->truncated || p->unstyled)) {
        const char *notice = p->json_omitted ? JSON_OMITTED :
                             p->truncated ? TRUNCATED : "\n[… output styling truncated …]";
        p->notices += strlen(notice);
        g_string_append(p->text, notice);
    } else if (p->truncated && !p->marked) {
        g_string_append(p->text, TRUNCATED);
        p->marked = TRUE;
    }
    if (!p->text->len && !data)
        return NULL;
    IocBlock *block = g_new0(IocBlock, 1);
    *block = (IocBlock){ .text = g_strdup(p->text->str), .data = data, .metadata = metadata,
                         .revision = revision, .spans = g_steal_pointer(&p->spans),
                         .ordinal = p->stream_ordinal, .truncated = p->truncated || p->unstyled };
    g_ptr_array_add(p->blocks, block);
    p->used += p->report ? bytes : p->text->len;
    if (p->report) {
        /* A refused alternative is local to its bundle. Subsequent records
         * still share the running budgets, not the previous omission flag. */
        p->truncated = p->json_omitted = FALSE;
        p->unstyled = 0;
    }
    g_string_truncate(p->text, 0);
    p->stream_ordinal = G_MAXUINT;
    return block;
}

char *ioc_output_notice(yyjson_val *data, const char *reason)
{
    GString *message = g_string_new("[");
    g_string_append(message, reason);
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(data, i, n, key, value) {
        if (i == 5) {
            g_string_append(message, ", …");
            break;
        }
        g_string_append(message, i ? ", " : ": ");
        const char *name = yyjson_get_str(key);
        gsize len = yyjson_get_len(key);
        g_string_append(message, len && len <= 128 && !memchr(name, 0, len) ? name : "?");
    }
    g_string_append_c(message, ']');
    return g_string_free(message, FALSE);
}

char *ioc_output_copy_plain(yyjson_val *data)
{
    g_autoptr(GString) text = join_payload(yyjson_obj_get(data, "text/plain"), COPY_LIMIT, COPY_LIMIT);
    if (!text || !text->len || !g_utf8_validate(text->str, text->len, NULL))
        return NULL;
    return g_string_free(g_steal_pointer(&text), FALSE);
}

/* Bound nodes, indentation and scalar bytes BEFORE asking yyjson to write.
 * Escaping may expand strings, so check the actual formatted size too. */
static gboolean fits_json(yyjson_val *value, guint depth, gsize *room)
{
    gsize bytes = yyjson_is_str(value) || yyjson_is_raw(value) ? yyjson_get_len(value) : 0;
    if (depth > 64 || bytes + 1 + 2 * depth > *room)
        return FALSE;
    *room -= bytes + 1 + 2 * depth;
    size_t i, n;
    yyjson_val *key, *child;
    yyjson_obj_foreach(value, i, n, key, child) {
        if (yyjson_get_len(key) > *room)
            return FALSE;
        *room -= yyjson_get_len(key);
        if (!fits_json(child, depth + 1, room))
            return FALSE;
    }
    yyjson_arr_foreach(value, i, n, child) {
        if (!fits_json(child, depth + 1, room))
            return FALSE;
    }
    return TRUE;
}

static gboolean preview_json(Preview *p, yyjson_val *value)
{
    if (!value)
        return FALSE;
    /* fits_json charges even a raw number one extra byte for its node. */
    gsize budget = MIN(p->limit - p->used + p->report, work_limit(p) - p->inspected);
    gsize room = budget;
    gboolean fits = fits_json(value, 0, &room);
    p->inspected += budget - room;
    if (!fits)
        return FALSE;
    size_t len;
    g_autofree char *owned = NULL;
    const char *json;
    if (p->report) {
        /* yyjson reserves worst-case escaping (six bytes per input byte)
         * even for a single unescaped string. Limit the actual result below. */
        gsize size = 6 * IOC_OUTPUT_REPORT_LIMIT + 4096;
        if (!p->json_buffer)
            p->json_buffer = g_malloc(size);
        json = p->json_buffer;
        len = yyjson_val_write_buf(p->json_buffer, size, value, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    } else {
        json = owned = yyjson_val_write(value, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
    }
    if (!json || !len || len > p->limit - p->used)
        return FALSE;
    /* This is already literal JSON, including quoted strings and raw numbers,
     * not a terminal stream or a multiline text field. */
    g_string_append_len(p->text, json, len);
    return TRUE;
}

static gboolean preview_mime(Preview *p, yyjson_val *value, gboolean plain, gsize limit)
{
    gsize parts = yyjson_arr_size(value);
    if (parts > MIN(p->report ? IOC_OUTPUT_REPORT_LIMIT : PREVIEW_LIMIT, work_limit(p) - p->inspected)) {
        if (p->report)
            p->truncated = TRUE;
        return p->report;
    }
    p->inspected += parts;
    if (!fits_text(value, p->report ? G_MAXSIZE : limit))
        return FALSE;
    reset_run(p, plain);
    preview_field(p, value, FALSE);
    return p->text->len || p->truncated;
}

static void preview_bundle(Preview *p, yyjson_val *data)
{
    if (p->truncated)
        return;
    yyjson_val *json = preview_get(p, data, "application/json");
    if (preview_json(p, json))
        return;
    if (p->report && json) {
        p->truncated = p->json_omitted = TRUE;
        return;
    }
    yyjson_val *md = preview_get(p, data, "text/markdown");
    yyjson_val *plain = preview_get(p, data, "text/plain");
    yyjson_val *tex = preview_get(p, data, "text/latex");
    /* A competing HTML/TeX representation often accompanies tabular data.
     * Keep a usable plain representation rather than interpreting pipes. */
    gboolean prefer_plain = md && (tex || preview_get(p, data, "text/html"));
    if (prefer_plain && preview_mime(p, plain, TRUE, G_MAXSIZE))
        return;
    if (preview_mime(p, md, FALSE, PREVIEW_LIMIT))
        return;
    if (!prefer_plain && preview_mime(p, plain, TRUE, G_MAXSIZE))
        return;
    if (preview_mime(p, preview_get(p, data, "text/csv"), FALSE, PREVIEW_LIMIT))
        return;
    preview_mime(p, tex, FALSE, G_MAXSIZE);
}

/* Filter the two fields independently: neither a huge name nor an unfinished
 * terminal escape in it should swallow the message. The reader is all-or-none. */
static Summary error_summary(Preview *p, yyjson_val *obj, guint limit)
{
    gboolean reader = !p->blocks;
    g_autoptr(GString) text = g_string_new(NULL);
    Preview field = { .text = text, .limit = reader ? limit : limit / 4, .inspected = p->inspected,
                      .report = p->report };
    yyjson_val *name = preview_get(&field, obj, "ename");
    yyjson_val *value = preview_get(&field, obj, "evalue");
    p->inspected = field.inspected;
    if (yyjson_is_str(name))
        preview_field(&field, name, FALSE);
    p->work += field.work;
    gboolean truncated = field.truncated;
    if (field.truncated) {
        if (reader)
            return (Summary){0};
        g_string_append(text, "…");
    }
    if (yyjson_is_str(value) && yyjson_get_len(value)) {
        if (!text->len)
            g_string_append(text, error_fallback(obj));
        gsize before = text->len;
        g_string_append(text, ": ");
        gsize start = text->len;
        field = (Preview){ .text = text, .limit = reader ? limit : limit - strlen("…") };
        preview_field(&field, value, FALSE);
        p->work += field.work;
        if (field.truncated) {
            if (reader)
                return (Summary){0};
            truncated = TRUE;
            g_string_append(text, "…");
        } else if (text->len == start) {
            g_string_truncate(text, before);
        }
    }
    return (Summary){ g_string_free(g_steal_pointer(&text), FALSE), truncated };
}

/* Only protocol errors get a reservation, shared across the cell. Leave at
 * least half the text budget for normal output, including the tracebacks. */
static void reserve_errors(Preview *p, yyjson_val **errors, guint count)
{
    if (!count)
        return;
    guint share = p->limit / 2 / count;
    guint limit = (p->report ? share : MIN(1024u, share)) - 1;
    p->errors = g_new(Summary, count);
    p->remaining_errors = count;
    for (guint i = 0; i < count; i++) {
        Summary summary = error_summary(p, errors[i], limit);
        p->limit -= 1 + strlen(*summary.text ? summary.text : error_fallback(errors[i]));
        p->errors[count - 1 - i] = summary;
    }
}

static guint preview_error(Preview *p, yyjson_val *obj)
{
    Summary entry = {0};
    if (!p->blocks)
        entry = error_summary(p, obj, p->limit);
    else if (p->remaining_errors)
        entry = p->errors[--p->remaining_errors];
    g_autofree char *summary = entry.text;
    if (!summary) {
        p->truncated = TRUE;
        return 0;
    }
    preview_field(p, preview_get(p, obj, "traceback"), TRUE);
    if (p->report && entry.truncated)
        p->truncated = TRUE;
    const char *line = *summary ? summary : error_fallback(obj);
    gsize length = strlen(line);
    if (p->blocks)
        p->limit += length + 1;
    if (p->text->len && (!*summary || strstr(p->text->str, summary)))
        return 0;
    guint trace = p->text->len;
    gboolean newline = trace && p->text->str[trace - 1] != '\n';
    if (!p->blocks && trace + newline + length > p->limit) {
        p->truncated = TRUE;
        return 0;
    }
    if (newline)
        g_string_append_c(p->text, '\n');
    g_string_append_len(p->text, line, length);
    return trace;
}

/* Reserve block slots as well as bytes: a long run of separate displays
 * must not displace an already identified exception. */
static gboolean report_room(Preview *p, Kind kind)
{
    if (kind == ERROR_OUTPUT || p->blocks->len + p->remaining_errors < REPORT_BLOCK_LIMIT)
        return TRUE;
    p->omitted = TRUE;
    return FALSE;
}

static void preview_output(Preview *p, Kind kind, yyjson_val *obj, Payload *payload)
{
    if (p->report && !report_room(p, kind))
        return;
    if (kind == STREAM) {
        yyjson_val *name = preview_get(p, obj, "name");
        preview_stream(p, yyjson_get_str(name), yyjson_get_len(name));
        preview_field(p, preview_get(p, obj, "text"), FALSE);
        return;
    }
    reset_run(p, TRUE);
    if (kind == RESULT || kind == DISPLAY || kind == ERROR_OUTPUT) {
        /* Keep the original ordinal even when neighbouring streams coalesce. */
        flush(p, NULL, NULL, 0);
        if (p->report) {
            if (!report_room(p, kind))
                return;
        } else if (p->blocks->len >= BLOCK_LIMIT) {
            p->truncated = TRUE;
            return;
        }
        if (kind == ERROR_OUTPUT) {
            guint trace = preview_error(p, obj);
            IocBlock *block = flush(p, NULL, NULL, 0);
            if (block) {
                block->ordinal = p->ordinal;
                block->error = TRUE;
                block->trace_len = trace;
            }
            return;
        }
        yyjson_val *data = yyjson_obj_get(obj, "data");
        if (!yyjson_is_obj(data)) {
            preview_text(p, "[Unsupported output]", strlen("[Unsupported output]"));
            return;
        }
        preview_bundle(p, data);
        IocBlock *block = flush(p, data, yyjson_obj_get(obj, "metadata"), payload ? payload->revision : 0);
        block->ordinal = p->ordinal;
        block->record = obj;
        block->payload = payload;
    } else {
        p->stream_ordinal = G_MAXUINT;
        preview_text(p, "[Unsupported output]", strlen("[Unsupported output]"));
    }
}

char *ioc_output_read_text(yyjson_val *output, const char *mime)
{
    yyjson_val *type = yyjson_obj_get(output, "output_type");
    yyjson_val *value = NULL;
    gboolean stream = yyjson_equals_str(type, "stream");
    if (mime) {
        if (!yyjson_equals_str(type, "display_data") && !yyjson_equals_str(type, "execute_result"))
            return NULL;
        value = yyjson_obj_get(yyjson_obj_get(output, "data"), mime);
        if (!value)
            return NULL;
        if (g_str_equal(mime, "application/json") || g_str_equal(mime, IOC_TABLE_MIME)) {
            gsize room = IOC_OUTPUT_READER_LIMIT;
            if (!fits_json(value, 0, &room))
                return NULL;
            /* A scalar can expand substantially when escaped. Bound the
             * writer itself, not only the input and the final string. */
            gsize size = IOC_OUTPUT_READER_LIMIT + 4096;
            g_autofree char *json = g_malloc(size);
            gsize len = yyjson_val_write_buf(json, size, value, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
            if (!len || len > IOC_OUTPUT_READER_LIMIT)
                return NULL;
            return g_realloc(g_steal_pointer(&json), len + 1);
        }
        if (!g_str_equal(mime, "text/plain") && !g_str_equal(mime, "text/markdown") &&
            !g_str_equal(mime, "text/csv") && !g_str_equal(mime, "text/latex"))
            return NULL;
    } else if (stream) {
        value = yyjson_obj_get(output, "text");
    } else if (!yyjson_equals_str(type, "error")) {
        return NULL;
    }
    if ((mime || stream) && (yyjson_arr_size(value) > IOC_OUTPUT_READER_LIMIT ||
                             !fits_text(value, IOC_OUTPUT_READER_LIMIT)))
        return NULL;
    g_autoptr(GString) text = g_string_new(NULL);
    Preview p = { .text = text, .limit = IOC_OUTPUT_READER_LIMIT };
    if (value) {
        /* The reader labels the channel separately, outside the copyable text. */
        if (stream)
            p.stream = "stdout";
        preview_field(&p, value, FALSE);
    } else {
        preview_error(&p, output);
    }
    g_clear_pointer(&p.spans, g_array_unref);
    return p.truncated ? NULL : g_string_free(g_steal_pointer(&text), FALSE);
}

static Preview preview_new(void)
{
    return (Preview){ .blocks = g_ptr_array_new_with_free_func(block_free), .stream_ordinal = G_MAXUINT,
                      .text = g_string_new(NULL), .limit = PREVIEW_LIMIT };
}

/* Terminal processing can run out of work before running out of characters.
 * Bound record traversal separately so reserved errors still get their slots. */
static gboolean room(Preview *p)
{
    if (p->blocks->len >= BLOCK_LIMIT || p->ordinal >= WORK_LIMIT) {
        p->truncated = TRUE;
        return FALSE;
    }
    return TRUE;
}

static GPtrArray *finish_preview(Preview *p)
{
    flush(p, NULL, NULL, 0);
    for (guint i = 0; i < p->remaining_errors; i++)
        g_free(p->errors[i].text);
    g_free(p->errors);
    g_string_free(p->text, TRUE);
    g_free(p->json_buffer);
    return p->blocks;
}

GPtrArray *ioc_output_blocks(IocOutput *out, gboolean complete)
{
    Preview p = preview_new();
    yyjson_val *errors[BLOCK_LIMIT];
    guint count = 0;
    if (out->saw_error) {
        for (guint i = 0; i < MIN(out->items->len, WORK_LIMIT) && count < BLOCK_LIMIT; i++) {
            Item *item = &g_array_index(out->items, Item, i);
            if (item->kind == ERROR_OUTPUT)
                errors[count++] = yyjson_doc_get_root(item->payload->doc);
        }
    } else if (complete && out->reply_error) {
        errors[count++] = yyjson_doc_get_root(out->reply_error);
    }
    reserve_errors(&p, errors, count);
    for (guint i = 0; i < out->items->len; i++) {
        p.ordinal = i;
        if (!room(&p))
            break;
        Item *item = &g_array_index(out->items, Item, i);
        if (item->kind == STREAM) {
            preview_stream(&p, item->name->str, item->name->len);
            preview_text(&p, item->text->str, item->text->len);
        } else {
            preview_output(&p, item->kind, yyjson_doc_get_root(item->payload->doc), item->payload);
        }
    }
    p.ordinal = out->items->len;
    if (complete && out->reply_error && room(&p))
        preview_output(&p, ERROR_OUTPUT, yyjson_doc_get_root(out->reply_error), NULL);
    return finish_preview(&p);
}

static void report_omission(Preview *p)
{
    /* Keep the notice inside the block cap and independent of any media
     * alternative. If every slot is an error, keep all their summaries. */
    guint pos = p->blocks->len;
    if (pos == REPORT_BLOCK_LIMIT) {
        while (pos && ((IocBlock *)p->blocks->pdata[pos - 1])->error)
            pos--;
        if (!pos) {
            IocBlock *last = p->blocks->pdata[REPORT_BLOCK_LIMIT - 1];
            if (!last->truncated) {
                char *text = g_strconcat(last->text, TRUNCATED, NULL);
                g_free(last->text);
                last->text = text;
                last->truncated = TRUE;
                p->notices += strlen(TRUNCATED);
            }
            return;
        }
        g_ptr_array_remove_index(p->blocks, --pos);
    }
    IocBlock *notice = g_new0(IocBlock, 1);
    notice->ordinal = G_MAXUINT;
    notice->truncated = TRUE;
    notice->text = g_strdup(TRUNCATED);
    g_ptr_array_insert(p->blocks, pos, notice);
    p->notices += strlen(TRUNCATED);
}

static GPtrArray *saved_blocks(yyjson_val *outputs, gboolean report, guint limit)
{
    Preview p = preview_new();
    p.report = report;
    p.limit = limit;
    size_t i, n;
    yyjson_val *obj;
    guint cap = report ? REPORT_BLOCK_LIMIT : BLOCK_LIMIT;
    g_autofree yyjson_val **errors = g_new(yyjson_val *, cap);
    guint count = 0, slots = 0;
    gboolean stream = FALSE;
    Preview scan = {0};
    yyjson_arr_foreach(outputs, i, n, obj) {
        if (count >= cap)
            break;
        yyjson_val *type;
        if (report) {
            /* Charge whole envelopes before any direct lookup in either
             * pass, including metadata, status and the output type itself. */
            gsize fields = yyjson_obj_size(obj);
            if (fields >= REPORT_WORK_LIMIT - scan.inspected)
                break;
            scan.inspected += 1 + fields;
            type = yyjson_obj_get(obj, "output_type");
            gboolean next_stream = yyjson_equals_str(type, "stream");
            if (!stream || !next_stream)
                slots++;
            stream = next_stream;
        } else {
            if (i >= WORK_LIMIT || scan.truncated)
                break;
            type = preview_get(&scan, obj, "output_type");
        }
        if (yyjson_equals_str(type, "error"))
            errors[count++] = obj;
    }
    size_t scanned = i;
    reserve_errors(&p, errors, count);
    yyjson_arr_foreach(outputs, i, n, obj) {
        p.ordinal = i;
        if (report) {
            if (i >= scanned) {
                p.omitted = TRUE;
                break;
            }
        } else if (!room(&p)) {
            break;
        }
        yyjson_val *type = yyjson_obj_get(obj, "output_type");
        Kind kind = yyjson_is_str(type) ? kind_of(yyjson_get_str(type), yyjson_get_len(type)) : UNKNOWN;
        preview_output(&p, kind, obj, NULL);
    }
    GPtrArray *blocks = finish_preview(&p);
    if (p.omitted)
        report_omission(&p);
    /* Don't penalise an exact fit. Only if notices themselves overflow,
     * allow one bounded retry reserving the longest notice per slot. */
    if (report && limit == IOC_OUTPUT_REPORT_LIMIT && p.used + p.notices > limit) {
        slots = MIN(slots + p.omitted, REPORT_BLOCK_LIMIT);
        g_ptr_array_unref(blocks);
        return saved_blocks(outputs, TRUE, limit - slots * strlen(JSON_OMITTED));
    }
    return blocks;
}

GPtrArray *ioc_output_saved_blocks(yyjson_val *outputs)
{
    return saved_blocks(outputs, FALSE, PREVIEW_LIMIT);
}

GPtrArray *ioc_output_report_blocks(yyjson_val *outputs)
{
    return saved_blocks(outputs, TRUE, IOC_OUTPUT_REPORT_LIMIT);
}
