#include "displays.h"
#include "nbjson.h"

#include <nettle/sha2.h>
#include <nettle/version.h>
#include <string.h>

#define MAX_TARGETS 4096u
#define MAX_OUTPUTS 65536u
#define REWRITE_LIMIT (32u << 20)

typedef struct {
    guint ordinal;
    GBytes *key;
} Slot;

typedef struct {
    GWeakRef card;
    GArray *slots;
    guint8 digest[SHA256_DIGEST_SIZE];
    gsize bytes;
    guint64 count;
    gboolean counted, present, valid;
} Registration;

struct IocDisplays {
    GHashTable *cards;
    IocOutput *active;  /* Identity check only; never owns an execution. */
    guint targets;
    gboolean saturated;
};

static void registration_free(gpointer data)
{
    Registration *reg = data;
    g_weak_ref_clear(&reg->card);
    for (guint i = 0; i < reg->slots->len; i++)
        g_bytes_unref(g_array_index(reg->slots, Slot, i).key);
    g_array_unref(reg->slots);
    g_free(reg);
}

IocDisplays *ioc_displays_new(void)
{
    IocDisplays *d = g_new0(IocDisplays, 1);
    d->cards = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, registration_free);
    return d;
}

void ioc_displays_free(IocDisplays *d)
{
    if (d) {
        g_hash_table_unref(d->cards);
        g_free(d);
    }
}

void ioc_displays_forget(IocDisplays *d, GObject *card)
{
    Registration *reg = d ? g_hash_table_lookup(d->cards, card) : NULL;
    if (reg) {
        d->targets -= reg->slots->len;
        g_hash_table_remove(d->cards, card);
    }
}

static Registration *lookup(IocDisplays *d, GObject *card)
{
    Registration *reg = g_hash_table_lookup(d->cards, card);
    if (!reg)
        return NULL;
    g_autoptr(GObject) owner = g_weak_ref_get(&reg->card);
    return owner == card ? reg : NULL;
}

IocOutput *ioc_displays_begin(IocDisplays *d, GPtrArray *rows, GObject *card)
{
    IocOutput *out = d->active = ioc_output_new();
    /* Retire on dispatch, not enqueue: an earlier queued request can still
     * change the previous incarnation until this cell starts running. */
    ioc_displays_forget(d, card);
    if (!d->targets)
        return out;
    for (guint i = 0; i < rows->len; i++) {
        Registration *reg = lookup(d, g_ptr_array_index(rows, i));
        if (reg)
            reg->present = TRUE;
    }
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, d->cards);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        Registration *reg = value;
        if (!reg->present) {
            /* A deleted card can outlive its row, e.g. in a dialog. */
            d->targets -= reg->slots->len;
            g_hash_table_iter_remove(&iter);
            continue;
        }
        reg->present = FALSE;
        for (guint i = 0; i < reg->slots->len; i++)
            ioc_output_watch(out, g_array_index(reg->slots, Slot, i).key);
    }
    return out;
}

/* Saving replaces yyjson pointers, while an equal execution may retain the
 * previous key order. Fingerprint the accepted model, not the submitted bytes. */
static gboolean fingerprint(const IocCell *cell, guint8 *digest, gsize *bytes)
{
    g_autofree char *json = ioc_cell_outputs_json(cell);
    if (!json)
        return FALSE;
    *bytes = strlen(json);
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, *bytes, (const guint8 *)json);
#if NETTLE_VERSION_MAJOR >= 4
    sha256_digest(&ctx, digest);
#else
    sha256_digest(&ctx, SHA256_DIGEST_SIZE, digest);
#endif
    return TRUE;
}

static void witness(Registration *reg, const IocCell *cell, const char *submitted)
{
    reg->bytes = strlen(submitted);
    reg->valid = reg->bytes <= REWRITE_LIMIT && fingerprint(cell, reg->digest, &reg->bytes);
}

static void remember(IocDisplays *d, GObject *card, IocCell *cell, IocOutput *out, const char *json)
{
    guint n = ioc_cell_output_count(cell);
    Registration *reg = NULL;
    for (guint i = 0; i < MIN(n, MAX_OUTPUTS); i++) {
        GBytes *key = ioc_output_display_key(out, i);
        if (!key)
            continue;
        if (!reg) {
            reg = g_new0(Registration, 1);
            g_weak_ref_init(&reg->card, card);
            reg->slots = g_array_new(FALSE, FALSE, sizeof(Slot));
            reg->counted = ioc_cell_execution_count(cell, &reg->count);
            g_hash_table_insert(d->cards, card, reg);
        }
        Slot slot = { i, key };
        g_array_append_val(reg->slots, slot);
        if (++d->targets > MAX_TARGETS)
            break;
    }
    /* Never silently retain a subset of a display's destinations. */
    if (n > MAX_OUTPUTS || d->targets > MAX_TARGETS) {
        g_hash_table_remove_all(d->cards);
        d->targets = 0;
        d->saturated = TRUE;
    } else if (reg) {
        witness(reg, cell, json);
    }
}

/* The model replaces an entire output array. Bound even the untouched siblings
 * before serializing or cloning any destination, independently of new data. */
static gboolean fits(yyjson_val *v, guint depth, gsize *room)
{
    gsize bytes = yyjson_is_str(v) || yyjson_is_raw(v) ? yyjson_get_len(v) : 0;
    if (depth > 128 || bytes + 64 > *room)
        return FALSE;
    *room -= bytes + 64;
    size_t i, n;
    yyjson_val *key, *child;
    yyjson_obj_foreach(v, i, n, key, child) {
        if (!fits(key, depth + 1, room) || !fits(child, depth + 1, room))
            return FALSE;
    }
    yyjson_arr_foreach(v, i, n, child) {
        if (!fits(child, depth + 1, room))
            return FALSE;
    }
    return TRUE;
}

static gboolean affected(Registration *reg, IocOutput *out)
{
    for (guint i = 0; i < reg->slots->len; i++) {
        if (ioc_output_update(out, g_array_index(reg->slots, Slot, i).key))
            return TRUE;
    }
    return FALSE;
}

static char *replace(Registration *reg, IocOutput *out, yyjson_val *outputs, GArray *changed)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *array = yyjson_val_mut_copy(doc, outputs);
    if (!array)
        return NULL;
    yyjson_mut_doc_set_root(doc, array);
    yyjson_mut_arr_iter iter = yyjson_mut_arr_iter_with(array);
    size_t i, n;
    yyjson_val *old;
    guint next = 0;
    yyjson_arr_foreach(outputs, i, n, old) {
        if (next == reg->slots->len)
            break;
        yyjson_mut_val *item = yyjson_mut_arr_iter_next(&iter);
        Slot slot = g_array_index(reg->slots, Slot, next);
        if (slot.ordinal != i)
            continue;
        next++;
        yyjson_val *update = ioc_output_update(out, slot.key);
        if (!update)
            continue;
        yyjson_val *data = yyjson_obj_get(update, "data"), *meta = yyjson_obj_get(update, "metadata");
        yyjson_val *prior = yyjson_obj_get(old, "metadata");
        if (yyjson_equals(yyjson_obj_get(old, "data"), data) &&
            (meta ? yyjson_equals(prior, meta) : !yyjson_obj_size(prior)))
            continue;
        if (!yyjson_mut_obj_replace(item, yyjson_mut_str(doc, "data"), yyjson_val_mut_copy(doc, data)) ||
            !yyjson_mut_obj_replace(item, yyjson_mut_str(doc, "metadata"),
                                    meta ? yyjson_val_mut_copy(doc, meta) : yyjson_mut_obj(doc)))
            return NULL;
        g_array_append_val(changed, slot.ordinal);
    }
    return changed->len ? yyjson_mut_write(doc, 0, NULL) : NULL;
}

static void apply(IocDisplays *d, IocNotebook *book, GPtrArray *rows, IocOutput *out, IocDisplayChanged changed)
{
    gsize remaining = REWRITE_LIMIT, serialized = REWRITE_LIMIT;
    g_autoptr(GArray) indices = g_array_new(FALSE, FALSE, sizeof(guint));
    for (guint i = 0; i < rows->len; i++) {
        GObject *card = g_ptr_array_index(rows, i);
        Registration *reg = lookup(d, card);
        if (!reg || !affected(reg, out))
            continue;
        IocCell *cell = ioc_notebook_cell(book, i);
        guint64 count;
        if (ioc_cell_execution_count(cell, &count) != reg->counted || (reg->counted && count != reg->count)) {
            ioc_displays_forget(d, card);
            continue;
        }
        if (reg->bytes > serialized || !fits(ioc_cell_outputs(cell), 0, &remaining))
            return;
        serialized -= reg->bytes;
        g_array_append_val(indices, i);
    }
    /* Indices are local to this synchronous owner-thread commit, never saved
     * in the session registry. Each cell gets at most one model edit. */
    for (guint j = 0; j < indices->len; j++) {
        guint i = g_array_index(indices, guint, j);
        GObject *card = g_ptr_array_index(rows, i);
        Registration *reg = lookup(d, card);
        IocCell *cell = ioc_notebook_cell(book, i);
        guint8 digest[SHA256_DIGEST_SIZE];
        gsize bytes;
        if (!reg || !reg->valid || !fingerprint(cell, digest, &bytes) ||
            bytes != reg->bytes || memcmp(reg->digest, digest, sizeof digest)) {
            ioc_displays_forget(d, card);
            continue;
        }
        g_autoptr(GArray) ordinals = g_array_new(FALSE, FALSE, sizeof(guint));
        g_autofree char *json = replace(reg, out, ioc_cell_outputs(cell), ordinals);
        if (!json || !ioc_cell_set_execution(cell, reg->counted ? &reg->count : NULL, json, NULL))
            continue;
        witness(reg, cell, json);
        if (changed)
            changed(card, cell, ordinals);
    }
}

void ioc_displays_commit(IocDisplays *d, IocNotebook *book, GPtrArray *rows,
                         GObject *card, IocOutput *out, const char *json, IocDisplayChanged changed)
{
    if (d->active != out)
        return;
    d->active = NULL;
    guint index;
    if (d->saturated || !g_ptr_array_find(rows, card, &index))
        return;
    if (d->targets && ioc_output_has_updates(out))
        apply(d, book, rows, out, changed);
    /* An update can precede another display of the same ID in this request.
     * Only the accumulator, not the final cross-cell patch, knows that order. */
    remember(d, card, ioc_notebook_cell(book, index), out, json);
}
