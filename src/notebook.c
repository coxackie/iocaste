#include "notebook.h"
#include "nbjson.h"
#include "storage.h"

#include <string.h>

typedef struct {
    char *id;
    char *display_name;
    char *language;
} KernelEdit;

typedef struct {
    const char *start, *end;
} Span;

/* Immutable after parsing. An output override needs the tree and input size,
 * but not the original spelling of the JSON submitted by the kernel. */
typedef struct {
    yyjson_doc *json;
    char *bytes;
    gsize length;
    Span array;
    guint n_slots;
    Span *slots;  /* Original cell bytes indexed by saved slot, not live position. */
} Backing;

static gboolean index_cells(Backing *backing, yyjson_val *cells);

static void backing_clear(gpointer data)
{
    Backing *backing = data;
    yyjson_doc_free(backing->json);
    g_free(backing->slots);
    g_free(backing->bytes);
}

static void backing_unref(Backing *backing)
{
    if (backing)
        g_atomic_rc_box_release_full(backing, backing_clear);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Backing, backing_unref)

typedef struct {
    yyjson_val *outputs;
    gboolean has_count;
    guint64 count;
} Execution;

struct IocNotebook {
    char *path;
    struct stat source;
    Backing *backing;
    Backing *origin;  /* Snapshots only: identity of the captured live baseline. */
    Backing *spacing; /* Extra array separators restored by undo after a save. */
    guint64 revision;
    guint64 input_revision;
    gboolean published;
    gboolean uncertain;
    guint minor;
    GPtrArray *cells;
    KernelEdit kernel;
};

struct IocCells {
    guint len;
    IocCell **items; /* NULL slots keep the corresponding live cell during conversion. */
    Backing *spacing;
};

/* Keep only the marker, never a reference to the whole old file. Each ASCII
 * character of the longest accepted role can occupy a six-byte JSON escape. */
typedef struct {
    const char *type; /* Normalized, static. */
    gboolean slideshow;
    char json[6 * (sizeof "fragment" - 1) + 3]; /* Empty if slide_type was absent. */
} Slide;

struct IocSlideEdit {
    const IocCell *cell;
    const char *expected;
    Slide swap;
};

struct IocCell {
    IocNotebook *book; /* NULL while detached. */
    Backing *backing;  /* Pins base and its exact bytes independently of the live book. */
    yyjson_val *base;  /* NULL for insertions. */
    guint slot;
    char *kind;
    char *id;
    GString *source;
    GString *edit;
    gsize lines;
    Execution execution;
    Backing *override;  /* Pins execution.outputs when it differs from base. */
    Slide *slide;       /* Only when the exact marker differs from base. */
    guint64 execution_revision;
    guint64 revision;
};

static void clear_kernel(IocNotebook *book)
{
    g_clear_pointer(&book->kernel.id, g_free);
    g_clear_pointer(&book->kernel.display_name, g_free);
    g_clear_pointer(&book->kernel.language, g_free);
}

static void cell_free(gpointer data)
{
    IocCell *cell = data;
    g_free(cell->kind);
    g_free(cell->id);
    g_free(cell->slide);
    if (cell->source)
        g_string_free(cell->source, TRUE);
    if (cell->edit)
        g_string_free(cell->edit, TRUE);
    backing_unref(cell->backing);
    backing_unref(cell->override);
    g_free(cell);
}

void ioc_notebook_free(IocNotebook *book)
{
    if (!book)
        return;
    clear_kernel(book);
    g_ptr_array_unref(book->cells);
    backing_unref(book->backing);
    backing_unref(book->origin);
    backing_unref(book->spacing);
    g_free(book->path);
    g_free(book);
}


static const char *c_string(yyjson_val *value)
{
    const char *str = yyjson_get_str(value);
    return str && strlen(str) == yyjson_get_len(value) ? str : NULL;
}

/* Rewriting one of two identically named fields would be ambiguous. Compare
 * decoded keys, including escaped spellings and embedded NULs. */
static gboolean unique_fields(yyjson_val *object)
{
    if (yyjson_obj_size(object) < 2)
        return TRUE;
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_bytes_hash, g_bytes_equal,
                                                       (GDestroyNotify)g_bytes_unref, NULL);
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(object, i, n, key, value) {
        GBytes *name = g_bytes_new_static(yyjson_get_str(key), yyjson_get_len(key));
        if (!g_hash_table_add(seen, name))
            return FALSE;
    }
    return TRUE;
}

static gboolean valid_id(const char *id, const char *punctuation)
{
    if (!id || !*id)
        return FALSE;
    for (; *id; id++) {
        if (!g_ascii_isalnum(*id) && !strchr(punctuation, *id))
            return FALSE;
    }
    return TRUE;
}

static gboolean known_kind(const char *kind)
{
    return g_str_equal(kind, "code") || g_str_equal(kind, "markdown") || g_str_equal(kind, "raw");
}


static Execution saved_execution(yyjson_val *base)
{
    Execution result = { .outputs = yyjson_obj_get(base, "outputs") };
    result.has_count = unsigned_field(yyjson_obj_get(base, "execution_count"), &result.count);
    return result;
}

static const char *load_cell(IocCell *cell, yyjson_val *base, GHashTable *ids)
{
    if (!yyjson_is_obj(base) || !unique_fields(base))
        return "expected a cell object with unique keys";
    if (!yyjson_is_obj(yyjson_obj_get(base, "metadata")))
        return "expected a metadata object";
    const char *kind = c_string(yyjson_obj_get(base, "cell_type"));
    if (!kind || !*kind)
        return "expected a cell type";
    yyjson_val *id = yyjson_obj_get(base, "id");
    if (id) {
        cell->id = g_strdup(c_string(id));
        if (!valid_id(cell->id, "-_") || strlen(cell->id) > 64 || !g_hash_table_add(ids, cell->id))
            return "invalid or duplicate cell ID";
    }
    cell->base = base;
    cell->kind = g_strdup(kind);
    if (known_kind(kind)) {
        cell->source = join_payload(yyjson_obj_get(base, "source"), G_MAXSIZE, G_MAXSIZE);
        if (!cell->source)
            return "expected a source string or array of strings";
    }
    cell->execution = saved_execution(base);
    if (g_str_equal(kind, "code")) {
        if (!yyjson_is_arr(cell->execution.outputs))
            return "expected an outputs array";
        yyjson_val *count = yyjson_obj_get(base, "execution_count");
        if (count && !yyjson_is_null(count) && !cell->execution.has_count)
            return "expected a nonnegative execution count or null";
    }
    return NULL;
}

static yyjson_doc *parse_json(const char *data, gsize length, GError **error)
{
    yyjson_read_err detail;
    /* Without YYJSON_READ_INSITU the input is never modified. */
    yyjson_doc *doc = yyjson_read_opts((char *)data, length, YYJSON_READ_NUMBER_AS_RAW, NULL, &detail);
    if (!doc)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "JSON at byte %zu: %s",
                    detail.pos, detail.msg);
    return doc;
}

static Backing *backing_new(yyjson_doc *json, char *bytes, gsize length)
{
    Backing *backing = g_atomic_rc_box_new(Backing);
    *backing = (Backing){ .json = json, .bytes = bytes, .length = length };
    return backing;
}

static IocNotebook *load_owned(char *data, gsize length, GError **error)
{
    g_autoptr(IocNotebook) book = g_new0(IocNotebook, 1);
    book->cells = g_ptr_array_new_with_free_func(cell_free);
    book->backing = backing_new(parse_json(data, length, error), data, length);
    if (!book->backing->json)
        return NULL;
    yyjson_val *root = yyjson_doc_get_root(book->backing->json);
    yyjson_val *cells = yyjson_obj_get(root, "cells");
    guint64 major, minor;
    if (!yyjson_is_obj(root) || !unique_fields(root) ||
        !unsigned_field(yyjson_obj_get(root, "nbformat"), &major) || major != 4 ||
        !unsigned_field(yyjson_obj_get(root, "nbformat_minor"), &minor) || minor > G_MAXUINT ||
        !yyjson_is_obj(yyjson_obj_get(root, "metadata")) || !yyjson_is_arr(cells) ||
        yyjson_arr_size(cells) > G_MAXINT || !index_cells(book->backing, cells)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Expected an nbformat 4 notebook with unique keys, metadata and cells");
        return NULL;
    }
    book->minor = minor;
    g_autoptr(GHashTable) ids = g_hash_table_new(g_str_hash, g_str_equal);
    size_t i, n;
    yyjson_val *value;
    yyjson_arr_foreach(cells, i, n, value) {
        IocCell *cell = g_new0(IocCell, 1);
        cell->book = book;
        cell->backing = g_atomic_rc_box_acquire(book->backing);
        cell->slot = i;
        g_ptr_array_add(book->cells, cell);
        const char *problem = load_cell(cell, value, ids);
        if (problem) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Cell %zu: %s", i, problem);
            return NULL;
        }
    }
    return g_steal_pointer(&book);
}

IocNotebook *ioc_notebook_new(void)
{
    g_autofree char *id = g_uuid_string_random();
    char *data = g_strdup_printf(
        "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"code\",\"id\":\"%s\",\"metadata\":{},\"source\":[],"
        "\"execution_count\":null,\"outputs\":[]}]}\n", id);
    return load_owned(data, strlen(data), NULL);
}

IocNotebook *ioc_notebook_parse(const char *json, gsize length, GError **error)
{
    return load_owned(g_strndup(json, length), length, error);
}

static char *absolute_path(const char *path)
{
    if (g_path_is_absolute(path))
        return g_strdup(path);
    g_autofree char *cwd = g_get_current_dir();
    return g_build_filename(cwd, path, NULL);
}

IocNotebook *ioc_notebook_open(const char *path, GError **error)
{
    g_autofree char *absolute = absolute_path(path);
    struct stat source;
    gsize length;
    char *data = ioc_read_notebook(absolute, &length, &source, error);
    if (!data)
        return NULL;
    IocNotebook *book = load_owned(data, length, error);
    if (!book) {
        g_prefix_error(error, "%s: ", path);
        return NULL;
    }
    book->path = g_steal_pointer(&absolute);
    book->source = source;
    return book;
}

const char *ioc_notebook_path(const IocNotebook *book)
{
    return book->path;
}

gboolean ioc_notebook_is_source(const IocNotebook *book, const struct stat *file)
{
    return book->path && book->source.st_dev == file->st_dev && book->source.st_ino == file->st_ino;
}

static yyjson_val *metadata(const IocNotebook *book)
{
    return yyjson_obj_get(yyjson_doc_get_root(book->backing->json), "metadata");
}

const char *ioc_notebook_kernel(const IocNotebook *book)
{
    if (book->kernel.id)
        return book->kernel.id;
    yyjson_val *spec = yyjson_obj_get(metadata(book), "kernelspec");
    return c_string(yyjson_obj_get(spec, "name"));
}

const char *ioc_notebook_language_info(const IocNotebook *book, const char *key)
{
    if (book->kernel.id)
        return NULL;
    return c_string(yyjson_obj_get(yyjson_obj_get(metadata(book), "language_info"), key));
}

const char *ioc_notebook_language(const IocNotebook *book)
{
    if (book->kernel.id)
        return book->kernel.language;
    yyjson_val *spec = yyjson_obj_get(metadata(book), "kernelspec");
    const char *language = c_string(yyjson_obj_get(spec, "language"));
    return language && *language ? language : ioc_notebook_language_info(book, "name");
}

static gboolean writable_kernelspec(yyjson_val *spec)
{
    if (!spec)
        return TRUE;
    if (!yyjson_is_obj(spec) || !unique_fields(spec))
        return FALSE;
    const char *fields[] = { "name", "display_name", "language" };
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++) {
        yyjson_val *value = yyjson_obj_get(spec, fields[i]);
        if (value && !c_string(value))
            return FALSE;
    }
    return TRUE;
}

static gboolean can_edit(const IocNotebook *book, GError **error)
{
    if (book && !book->origin)
        return TRUE;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_READ_ONLY,
                        book ? "Notebook snapshot is read-only" : "Cell is detached");
    return FALSE;
}

static void input_changed(IocNotebook *book)
{
    book->input_revision = ++book->revision;
}

gboolean ioc_notebook_set_kernel(IocNotebook *book, const char *id, const char *display_name,
                                 const char *language, GError **error)
{
    if (!can_edit(book, error))
        return FALSE;
    yyjson_val *meta = metadata(book);
    yyjson_val *spec = yyjson_obj_get(meta, "kernelspec");
    if (id && (!unique_fields(meta) || !writable_kernelspec(spec))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Malformed kernelspec or duplicate metadata keys");
        return FALSE;
    }
    if (!id || yyjson_equals_str(yyjson_obj_get(spec, "name"), id)) {
        if (book->kernel.id) {
            clear_kernel(book);
            input_changed(book);
        }
        return TRUE;
    }
    if (!valid_id(id, "-_.") ||
        !display_name || !*display_name || !g_utf8_validate(display_name, -1, NULL) ||
        !language || !*language || !g_utf8_validate(language, -1, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Expected a kernel ID, display name and language");
        return FALSE;
    }
    if (g_strcmp0(book->kernel.id, id) == 0 && g_str_equal(book->kernel.display_name, display_name) &&
        g_str_equal(book->kernel.language, language))
        return TRUE;
    KernelEdit edit = { g_strdup(id), g_strdup(display_name), g_strdup(language) };
    clear_kernel(book);
    book->kernel = edit;
    input_changed(book);
    return TRUE;
}

guint ioc_notebook_minor(const IocNotebook *book)
{
    return book->minor;
}

guint ioc_notebook_count(const IocNotebook *book)
{
    return book->cells->len;
}

IocCell *ioc_notebook_cell(const IocNotebook *book, guint index)
{
    return index < book->cells->len ? g_ptr_array_index(book->cells, index) : NULL;
}

char *ioc_notebook_baseline_digest(const IocNotebook *book)
{
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)book->backing->bytes,
                                       book->backing->length);
}

guint64 ioc_notebook_revision(const IocNotebook *book)
{
    return book->revision;
}

gboolean ioc_notebook_uncertain(const IocNotebook *book)
{
    return book->uncertain && (!book->origin || book->published);
}

gboolean ioc_notebook_is_dirty(const IocNotebook *book)
{
    if (book->kernel.id || book->backing->n_slots != book->cells->len)
        return TRUE;
    /* Untouched opens need no per-cell scan on each editor batch. Undo can
     * return later revisions to the saved state, so still compare those. */
    if (!book->revision)
        return FALSE;
    for (guint i = 0; i < book->cells->len; i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        if (cell->backing != book->backing || cell->slot != i || cell->edit || cell->override || cell->slide)
            return TRUE;
    }
    return FALSE;
}

static gboolean valid_range(const IocNotebook *book, guint first, guint n, GError **error)
{
    if (first <= book->cells->len && n <= book->cells->len - first)
        return TRUE;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Cell range is outside the notebook");
    return FALSE;
}

static gboolean valid_indices(const guint *indices, guint n, guint limit, GError **error)
{
    if (!indices || !n || n > limit)
        goto invalid;
    for (guint i = 0; i < n; i++) {
        if (indices[i] >= limit || (i && indices[i] <= indices[i - 1]))
            goto invalid;
    }
    return TRUE;
invalid:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid cell indices");
    return FALSE;
}

static GHashTable *ids_except(const IocNotebook *book, guint first, guint remove)
{
    GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < book->cells->len; i++) {
        const char *id = ioc_notebook_cell(book, i)->id;
        if (id && (i < first || i >= first + remove))
            g_hash_table_add(ids, (gpointer)id);
    }
    return ids;
}

static char *fresh_id(GHashTable *ids)
{
    char *id = g_uuid_string_random();
    while (g_hash_table_contains(ids, id)) {
        g_free(id);
        id = g_uuid_string_random();
    }
    return id;
}

static IocCells *cells_new(guint len)
{
    IocCells *cells = g_new0(IocCells, 1);
    cells->items = g_new0(IocCell *, len);
    cells->len = len;
    return cells;
}

void ioc_cells_free(IocCells *cells)
{
    if (!cells)
        return;
    for (guint i = 0; i < cells->len; i++) {
        if (cells->items[i])
            cell_free(cells->items[i]);
    }
    backing_unref(cells->spacing);
    g_free(cells->items);
    g_free(cells);
}

guint ioc_cells_count(const IocCells *cells)
{
    return cells ? cells->len : 0;
}

gboolean ioc_cells_keeps(const IocCells *cells, guint offset)
{
    return offset < ioc_cells_count(cells) && !cells->items[offset];
}

static void exchange_run(IocNotebook *book, guint first, guint remove, IocCell **out,
                         guint insert, IocCell **in)
{
    guint kept = book->cells->len - remove;
    for (guint i = 0; i < remove; i++) {
        out[i] = ioc_notebook_cell(book, first + i);
        out[i]->book = NULL;
    }
    if (insert > remove)
        g_ptr_array_set_size(book->cells, kept + insert);
    gpointer *items = book->cells->pdata;
    if (insert != remove && kept > first)
        memmove(items + first + insert, items + first + remove, (kept - first) * sizeof *items);
    if (insert < remove) {
        g_ptr_array_set_free_func(book->cells, NULL);
        g_ptr_array_set_size(book->cells, kept + insert);
        g_ptr_array_set_free_func(book->cells, cell_free);
    }
    for (guint i = 0; i < insert; i++) {
        IocCell *cell = in[i];
        cell->book = book;
        cell->execution_revision = 0; /* No snapshot predating this exchange can rebase. */
        g_ptr_array_index(book->cells, first + i) = cell;
    }
}

static gboolean exchange(IocNotebook *book, guint first, guint remove, IocCells **swap,
                         const guint *indices, IocSpliceFunc spliced, gpointer data, GError **error)
{
    guint kept = book->cells->len - remove;
    if (!swap || ioc_cells_count(*swap) > G_MAXINT - kept) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid cell exchange");
        return FALSE;
    }
    IocCells *in = *swap;
    guint insert = ioc_cells_count(in);
    if (!insert && !remove)
        return TRUE;
    if (insert) {
        g_autoptr(GHashTable) ids = ids_except(book, first, remove);
        guint unchanged = 0;
        for (guint i = 0; i < insert; i++) {
            const IocCell *cell = in->items[i];
            if (!cell) {
                if (remove != insert) {
                    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid conversion range");
                    return FALSE;
                }
                cell = ioc_notebook_cell(book, first + i);
                unchanged++;
            }
            const char *id = cell->id;
            if (id && !g_hash_table_add(ids, (gpointer)id)) {
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Duplicate cell ID '%s'; use Paste to create a copy", id);
                return FALSE;
            }
        }
        if (unchanged == insert)
            return TRUE;
    }

    /* One ownership transfer and spacing record for the entire edit. */
    IocCells *out = remove ? cells_new(remove) : NULL;
    guint len = kept + insert;
    Backing *layout = book->spacing ? book->spacing : book->backing;
    if (remove > insert && len < layout->n_slots)
        out->spacing = g_atomic_rc_box_acquire(layout);
    if (len <= book->backing->n_slots || (in && in->spacing)) {
        g_clear_pointer(&book->spacing, backing_unref);
        if (len > book->backing->n_slots && in)
            book->spacing = g_steal_pointer(&in->spacing);
    }
    if (insert == remove) {
        for (guint i = 0; i < insert; i++) {
            if (in->items[i])
                exchange_run(book, first + i, 1, out->items + i, 1, in->items + i);
        }
    } else if (!indices) {
        exchange_run(book, first, remove, out ? out->items : NULL, insert, in ? in->items : NULL);
    } else if (remove) {
        /* Remove from the right; restore from the left. In both directions
         * each run starts at its original index, even with unbuilt rows. */
        for (guint end = remove; end;) {
            guint start = end - 1;
            while (start && indices[start - 1] + 1 == indices[start])
                start--;
            exchange_run(book, indices[start], end - start, out->items + start, 0, NULL);
            if (spliced)
                spliced(indices[start], end - start, 0, data);
            end = start;
        }
    } else {
        for (guint start = 0; start < insert;) {
            guint end = start + 1;
            while (end < insert && indices[end - 1] + 1 == indices[end])
                end++;
            exchange_run(book, indices[start], 0, NULL, end - start, in->items + start);
            if (spliced)
                spliced(indices[start], 0, end - start, data);
            start = end;
        }
    }
    if (in) {
        in->len = 0;
        ioc_cells_free(in);
    }
    *swap = out;
    input_changed(book);
    return TRUE;
}

gboolean ioc_notebook_exchange(IocNotebook *book, guint first, guint remove, IocCells **swap,
                               GError **error)
{
    if (!can_edit(book, error) || !valid_range(book, first, remove, error))
        return FALSE;
    return exchange(book, first, remove, swap, NULL, NULL, NULL, error);
}

gboolean ioc_notebook_exchange_indices(IocNotebook *book, const guint *indices, guint n,
                                       IocCells **swap, IocSpliceFunc spliced, gpointer data, GError **error)
{
    if (!can_edit(book, error))
        return FALSE;
    guint insert = swap ? ioc_cells_count(*swap) : 0;
    if (!swap || (insert && insert != n) || insert > G_MAXINT - book->cells->len) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid cell exchange");
        return FALSE;
    }
    if (!valid_indices(indices, n, book->cells->len + insert, error))
        return FALSE;
    return exchange(book, 0, insert ? 0 : n, swap, indices, spliced, data, error);
}

IocCell *ioc_notebook_insert(IocNotebook *book, guint index, const char *kind)
{
    if (book->origin || index > book->cells->len || book->cells->len == G_MAXINT || !known_kind(kind))
        return NULL;
    IocCell *cell = g_new0(IocCell, 1);
    cell->book = book;
    cell->kind = g_strdup(kind);
    cell->source = g_string_new(NULL);
    if (book->minor >= 5)
        cell->id = g_uuid_string_random();
    g_ptr_array_insert(book->cells, index, cell);
    input_changed(book);
    return cell;
}

gboolean ioc_notebook_move(IocNotebook *book, guint from, guint to)
{
    if (book->origin || from >= book->cells->len || to >= book->cells->len)
        return FALSE;
    if (from != to) {
        IocCell *cell = g_ptr_array_steal_index(book->cells, from);
        g_ptr_array_insert(book->cells, to, cell);
        input_changed(book);
    }
    return TRUE;
}

gboolean ioc_notebook_remove(IocNotebook *book, guint index)
{
    if (book->origin || index >= book->cells->len || !ioc_cell_deletable(ioc_notebook_cell(book, index)))
        return FALSE;
    g_ptr_array_remove_index(book->cells, index);
    if (book->cells->len <= book->backing->n_slots)
        g_clear_pointer(&book->spacing, backing_unref);
    input_changed(book);
    return TRUE;
}

const char *ioc_cell_kind(const IocCell *cell)
{
    return cell->kind;
}

const char *ioc_cell_id(const IocCell *cell)
{
    return cell->id;
}

static yyjson_val *cell_metadata(const IocCell *cell)
{
    return yyjson_obj_get(cell->base, "metadata");
}

static const char *slide_type(const char *type)
{
    static const char *const roles[] = { "-", "slide", "subslide", "fragment", "notes", "skip" };
    if (!type)
        return NULL;
    if (!*type)
        return "-";
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        if (g_str_equal(type, roles[i]))
            return roles[i];
    }
    return NULL;
}

static const char *saved_slide_type(const IocCell *cell)
{
    yyjson_val *meta = cell_metadata(cell);
    yyjson_val *slides = yyjson_obj_get(meta, "slideshow");
    /* Never let an ambiguous marker turn an excluded cell into audience content. */
    if (!unique_fields(meta) || (slides && (!yyjson_is_obj(slides) || !unique_fields(slides))))
        return NULL;
    yyjson_val *role = yyjson_obj_get(slides, "slide_type");
    return role ? slide_type(c_string(role)) : "-";
}

const char *ioc_cell_slide_type(const IocCell *cell)
{
    return cell->slide ? cell->slide->type : saved_slide_type(cell);
}

static gboolean plain_target(yyjson_val *value)
{
    return !value || yyjson_equals_str(value, "") || yyjson_equals_str(value, "text/plain");
}

gboolean ioc_cell_raw_plain(const IocCell *cell)
{
    yyjson_val *meta = cell_metadata(cell);
    return g_str_equal(cell->kind, "raw") && unique_fields(meta) &&
           plain_target(yyjson_obj_get(meta, "format")) && plain_target(yyjson_obj_get(meta, "raw_mimetype"));
}

guint64 ioc_cell_revision(const IocCell *cell)
{
    return cell->revision;
}

gboolean ioc_cell_editable(const IocCell *cell)
{
    return known_kind(cell->kind) && !yyjson_is_false(yyjson_obj_get(cell_metadata(cell), "editable"));
}

gboolean ioc_cell_deletable(const IocCell *cell)
{
    return !yyjson_is_false(yyjson_obj_get(cell_metadata(cell), "deletable"));
}

gboolean ioc_cell_check_visibility(const IocCell *cell, guint index, GError **error)
{
    yyjson_val *jupyter = yyjson_obj_get(cell_metadata(cell), "jupyter");
    yyjson_val *source = yyjson_obj_get(jupyter, "source_hidden");
    yyjson_val *outputs = yyjson_obj_get(jupyter, "outputs_hidden");
    if ((jupyter && (!yyjson_is_obj(jupyter) || !unique_fields(jupyter))) ||
        (source && !yyjson_is_bool(source)) || (outputs && !yyjson_is_bool(outputs))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                    "Cell %u has malformed or ambiguous saved visibility", index + 1);
        return FALSE;
    }
    return TRUE;
}

gboolean ioc_cell_outputs_hidden(const IocCell *cell)
{
    yyjson_val *jupyter = yyjson_obj_get(cell_metadata(cell), "jupyter");
    return yyjson_is_true(yyjson_obj_get(jupyter, "outputs_hidden"));
}

gboolean ioc_cell_source_hidden(const IocCell *cell)
{
    yyjson_val *jupyter = yyjson_obj_get(cell_metadata(cell), "jupyter");
    return yyjson_is_true(yyjson_obj_get(jupyter, "source_hidden"));
}

const GString *ioc_cell_source(const IocCell *cell)
{
    return cell->edit ? cell->edit : cell->source;
}

gboolean ioc_cell_set_source(IocCell *cell, const char *text, gssize length, GError **error)
{
    if (!can_edit(cell->book, error))
        return FALSE;
    if (!cell->source) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Unknown cell type is read-only");
        return FALSE;
    }
    if (!ioc_cell_editable(cell)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                            "Cell metadata disables source editing");
        return FALSE;
    }
    if (length < 0)
        length = strlen(text);
    const GString *current = ioc_cell_source(cell);
    if (current->len == (gsize)length && (!length || !memcmp(current->str, text, length)))
        return TRUE;
    /* GLib's bounded UTF-8 validator stops at NUL even though JSON permits it. */
    const char *p = text, *end = text + length;
    while (p < end && !g_utf8_validate(p, end - p, &p)) {
        if (*p != '\0') {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Source is not UTF-8");
            return FALSE;
        }
        p++;
    }
    GString *edit = g_string_new_len(text, length);
    if (cell->edit)
        g_string_free(cell->edit, TRUE);
    if (g_string_equal(cell->source, edit)) {
        g_string_free(edit, TRUE);
        edit = NULL;
    }
    cell->edit = edit;
    cell->lines = 0;
    if (edit) {
        const char *line = edit->str, *limit = line + edit->len;
        while (line < limit) {
            cell->lines++;
            const char *newline = memchr(line, '\n', limit - line);
            line = newline ? newline + 1 : limit;
        }
    }
    input_changed(cell->book);
    cell->revision = cell->book->revision;
    return TRUE;
}

gboolean ioc_cell_execution_count(const IocCell *cell, guint64 *count)
{
    if (!cell->execution.has_count || !g_str_equal(cell->kind, "code"))
        return FALSE;
    *count = cell->execution.count;
    return TRUE;
}

yyjson_val *ioc_cell_outputs(const IocCell *cell)
{
    return g_str_equal(cell->kind, "code") ? cell->execution.outputs : NULL;
}

yyjson_val *ioc_cell_attachments(const IocCell *cell)
{
    yyjson_val *map = yyjson_obj_get(cell->base, "attachments");
    return yyjson_is_obj(map) ? map : NULL;
}

guint ioc_cell_output_count(const IocCell *cell)
{
    return yyjson_arr_size(ioc_cell_outputs(cell));
}

char *ioc_cell_outputs_json(const IocCell *cell)
{
    yyjson_val *outputs = ioc_cell_outputs(cell);
    return yyjson_arr_size(outputs) ? yyjson_val_write(outputs, 0, NULL) : g_strdup("[]");
}

static gboolean valid_outputs(yyjson_val *outputs)
{
    if (!yyjson_is_arr(outputs))
        return FALSE;
    size_t i, n;
    yyjson_val *output;
    yyjson_arr_foreach(outputs, i, n, output) {
        if (!yyjson_is_obj(output) || !unique_fields(output))
            return FALSE;
    }
    return TRUE;
}

static gboolean same_execution(Execution a, Execution b)
{
    if (a.has_count != b.has_count || (a.has_count && a.count != b.count))
        return FALSE;
    /* A newly inserted code cell has no base array yet, but represents []. */
    if (!a.outputs || !b.outputs)
        return !yyjson_arr_size(a.outputs) && !yyjson_arr_size(b.outputs);
    return yyjson_equals(a.outputs, b.outputs);
}

gboolean ioc_cell_set_execution(IocCell *cell, const guint64 *count, const char *outputs_json,
                                GError **error)
{
    if (!can_edit(cell->book, error))
        return FALSE;
    if (!g_str_equal(cell->kind, "code")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Only code cells can run");
        return FALSE;
    }
    gsize length = outputs_json ? strlen(outputs_json) : 0;
    g_autoptr(yyjson_doc) outputs = parse_json(outputs_json, length, error);
    if (!outputs)
        return FALSE;
    yyjson_val *array = yyjson_doc_get_root(outputs);
    if (!valid_outputs(array)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Expected an array of output objects with unique keys");
        return FALSE;
    }

    Execution next = { array, count != NULL, count ? *count : 0 };
    if (same_execution(cell->execution, next))
        return TRUE;
    Execution saved = saved_execution(cell->base);
    if (cell->override && same_execution(saved, next)) {
        g_clear_pointer(&cell->override, backing_unref);
        cell->execution = saved;
    } else {
        backing_unref(cell->override);
        cell->override = backing_new(g_steal_pointer(&outputs), NULL, length);
        cell->execution = next;
    }
    cell->revision = cell->execution_revision = ++cell->book->revision;
    return TRUE;
}

IocNotebook *ioc_notebook_snapshot(const IocNotebook *book)
{
    IocNotebook *copy = g_new0(IocNotebook, 1);
    copy->path = g_strdup(book->path);
    copy->source = book->source;
    copy->origin = g_atomic_rc_box_acquire(book->backing);
    copy->backing = g_atomic_rc_box_acquire(book->backing);
    if (book->spacing)
        copy->spacing = g_atomic_rc_box_acquire(book->spacing);
    copy->revision = book->revision;
    copy->input_revision = book->input_revision;
    copy->uncertain = book->uncertain;
    copy->minor = book->minor;
    copy->kernel = (KernelEdit){ g_strdup(book->kernel.id), g_strdup(book->kernel.display_name),
                                 g_strdup(book->kernel.language) };
    copy->cells = g_ptr_array_new_full(book->cells->len, cell_free);
    for (guint i = 0; i < book->cells->len; i++) {
        const IocCell *cell = ioc_notebook_cell(book, i);
        IocCell *frozen = g_new(IocCell, 1);
        *frozen = *cell;
        frozen->book = copy;
        frozen->kind = g_strdup(cell->kind);
        frozen->id = g_strdup(cell->id);
        frozen->slide = g_memdup2(cell->slide, sizeof(Slide));
        /* A read-only snapshot never needs the pre-edit decoded source. */
        if (cell->edit) {
            frozen->source = NULL;
            frozen->edit = g_string_new_len(cell->edit->str, cell->edit->len);
        } else if (cell->source) {
            frozen->source = g_string_new_len(cell->source->str, cell->source->len);
        }
        if (cell->backing)
            frozen->backing = g_atomic_rc_box_acquire(cell->backing);
        if (cell->override)
            frozen->override = g_atomic_rc_box_acquire(cell->override);
        g_ptr_array_add(copy->cells, frozen);
    }
    return copy;
}

/* Extra array slots may reuse one whitespace run plus a comma. */
#define MAX_SEPARATOR 256

static gboolean charge(gsize *remaining, gsize n, gsize width)
{
    if (n > *remaining / width)
        return FALSE;
    *remaining -= n * width;
    return TRUE;
}

static gboolean charge_backing(gsize *remaining, GHashTable *seen, Backing *backing)
{
    if (!backing || !g_hash_table_add(seen, backing))
        return TRUE;
    /* yyjson owns decoded text and values in addition to the raw input. */
    return charge(remaining, sizeof *backing, 1) &&
           charge(remaining, backing->length, backing->bytes ? 2 : 1) &&
           charge(remaining, yyjson_doc_get_val_count(backing->json), sizeof(yyjson_val)) &&
           charge(remaining, backing->n_slots, sizeof(Span));
}

gsize ioc_cells_size(const IocCells *cells)
{
    if (!cells)
        return 0;
    gsize left = G_MAXSIZE - sizeof *cells;
    g_autoptr(GHashTable) seen = g_hash_table_new(g_direct_hash, g_direct_equal);
    if (!charge(&left, cells->len, sizeof *cells->items) || !charge_backing(&left, seen, cells->spacing))
        return G_MAXSIZE;
    for (guint i = 0; i < cells->len; i++) {
        const IocCell *cell = cells->items[i];
        if (!cell)
            continue;
        if (!charge(&left, sizeof *cell + strlen(cell->kind) + 1, 1) ||
            (cell->id && !charge(&left, strlen(cell->id) + 1, 1)) ||
            (cell->slide && !charge(&left, sizeof(Slide), 1)) ||
            (cell->source && !charge(&left, cell->source->allocated_len + sizeof(GString), 1)) ||
            (cell->edit && !charge(&left, cell->edit->allocated_len + sizeof(GString), 1)) ||
            !charge_backing(&left, seen, cell->backing) || !charge_backing(&left, seen, cell->override))
            return G_MAXSIZE;
    }
    return G_MAXSIZE - left;
}

static Span cell_span(const IocCell *cell)
{
    return cell->backing ? cell->backing->slots[cell->slot] : (Span){0};
}

static gsize separator_length(const Backing *layout, guint slot)
{
    const char *start = slot ? layout->slots[slot - 1].end : layout->array.start + 1;
    return layout->slots[slot].start - start;
}

gboolean ioc_notebook_snapshot_fits(const IocNotebook *book, gsize limit)
{
    /* Charge all original spans, even removed ones. New string bytes can each
     * expand to a six-byte escape. Counts and fixed keys fit in the allowances
     * below. Compact output JSON cannot exceed its validated input length. */
    if (!charge(&limit, book->backing->length, 1))
        return FALSE;
    const KernelEdit *kernel = &book->kernel;
    if (kernel->id && (!charge(&limit, 80, 1) || !charge(&limit, strlen(kernel->id), 6) ||
                       !charge(&limit, strlen(kernel->display_name), 6) ||
                       !charge(&limit, strlen(kernel->language), 6)))
        return FALSE;
    for (guint i = 0; i < book->cells->len; i++) {
        const IocCell *cell = ioc_notebook_cell(book, i);
        if (i >= book->backing->n_slots) {
            gsize gap = book->spacing && i < book->spacing->n_slots ?
                        separator_length(book->spacing, i) : MAX_SEPARATOR + 1;
            if (!charge(&limit, gap, 1))
                return FALSE;
        }
        if (!cell->base && !charge(&limit, 192, 1))
            return FALSE;
        if (cell->backing && cell->backing != book->backing) {
            /* Restored and prepared cells are outside the baseline charge.
             * Allow for a fresh UUID and its key on a pasted cell. */
            Span raw = cell_span(cell);
            if (!charge(&limit, raw.end - raw.start, 1) || !charge(&limit, 48, 1))
                return FALSE;
        }
        if (cell->slide && !charge(&limit, 32 + sizeof cell->slide->json, 1))
            return FALSE;
        if (cell->override && (!charge(&limit, 64, 1) || !charge(&limit, cell->override->length, 1)))
            return FALSE;
        if (cell->edit) {
            yyjson_val *base = yyjson_obj_get(cell->base, "source");
            gsize n = yyjson_arr_size(base);
            if (!charge(&limit, cell->edit->len, 6) ||
                !charge(&limit, cell->lines, 2) ||
                (!yyjson_is_str(base) && cell->lines > n &&
                 !charge(&limit, cell->lines - n, n ? MAX_SEPARATOR + 1 : 1)))
                return FALSE;
        }
    }
    return TRUE;
}

/* yyjson exposes decoded values but not their source offsets. Locate boundaries
 * only in the strict JSON it already validated. No decoding, number conversion
 * or recursion into arbitrary notebook extensions here. */
static void skip_space(Span *input)
{
    while (input->start < input->end && g_ascii_isspace(*input->start))
        input->start++;
}

static gboolean consume(Span *input, char token)
{
    skip_space(input);
    if (input->start == input->end || *input->start != token)
        return FALSE;
    input->start++;
    return TRUE;
}

static gboolean take_value(Span *input, Span *value)
{
    skip_space(input);
    const char *p = input->start;
    gsize depth = 0;
    gboolean quoted = FALSE;
    for (; p < input->end; p++) {
        char c = *p;
        if (quoted) {
            if (c == '\\') {
                if (++p == input->end)
                    return FALSE;
            } else if (c == '"') {
                quoted = FALSE;
            }
        } else if (c == '"') {
            quoted = TRUE;
        } else if (c == '[' || c == '{') {
            depth++;
        } else if (!depth && (c == ',' || c == ':' || c == ']' || c == '}' || g_ascii_isspace(c))) {
            break;
        } else if (c == ']' || c == '}') {
            depth--;
        }
    }
    if (quoted || depth || p == input->start)
        return FALSE;
    *value = (Span){ input->start, p };
    input->start = p;
    return TRUE;
}

typedef struct {
    const char *name;
    gboolean (*write)(GString *out, Span raw, yyjson_val *base, gconstpointer data);
    gconstpointer data;
} Field;

/* Walk saved members in yyjson order so escaped keys need no special handling.
 * Consume edits as we go; only genuinely new fields need a key and separator. */
static gboolean write_object(GString *out, Span raw, yyjson_val *base, Field *fields, gsize count)
{
    if (!base) {
        raw.start = "{}";
        raw.end = raw.start + 2;
    }
    Span input = raw;
    if (!consume(&input, '{'))
        return FALSE;
    g_string_append_len(out, raw.start, input.start - raw.start);
    yyjson_obj_iter iter = yyjson_obj_iter_with(base);
    yyjson_val *key;
    gboolean seen = FALSE, comma = FALSE;
    while ((key = yyjson_obj_iter_next(&iter))) {
        Span name, member;
        const char *start = input.start;
        if (seen && !consume(&input, ','))
            return FALSE;
        /* A NULL writer omits a member and its separator. If all preceding
         * members were omitted, discard the leading comma too. */
        if (!comma)
            start = input.start;
        seen = TRUE;
        if (!take_value(&input, &name) || !consume(&input, ':') || !take_value(&input, &member))
            return FALSE;
        Field *field = NULL;
        for (gsize j = 0; j < count; j++) {
            if (fields[j].name && yyjson_equals_str(key, fields[j].name)) {
                field = &fields[j];
                field->name = NULL;
                break;
            }
        }
        if (field && !field->write)
            continue;
        g_string_append_len(out, start, (field ? member.start : member.end) - start);
        if (field && !field->write(out, member, yyjson_obj_iter_get_val(key), field->data))
            return FALSE;
        comma = TRUE;
    }
    const char *copy = input.start;
    if (!consume(&input, '}'))
        return FALSE;
    skip_space(&input);
    if (input.start != input.end)
        return FALSE;
    for (gsize j = 0; j < count; j++) {
        Field *field = &fields[j];
        if (field->name && field->write) {
            /* Field names are fixed notebook keys, never user input. */
            g_string_append_printf(out, "%s\"%s\":", comma ? "," : "", field->name);
            if (!field->write(out, (Span){0}, NULL, field->data))
                return FALSE;
            comma = TRUE;
        }
    }
    g_string_append_len(out, copy, raw.end - copy);
    return TRUE;
}

/* Retain the whitespace of each array slot, independently of which cell or
 * line now occupies it. New slots reuse a nearby separator. */
static gboolean split_array(Span raw, Span *items, gsize n)
{
    if (!consume(&raw, '['))
        return FALSE;
    for (gsize i = 0; i < n; i++) {
        if ((i && !consume(&raw, ',')) || !take_value(&raw, &items[i]))
            return FALSE;
    }
    return consume(&raw, ']') && raw.start == raw.end;
}

static gboolean member_span(Span input, yyjson_val *object, yyjson_val *wanted, Span *result)
{
    if (!consume(&input, '{'))
        return FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(object, i, n, key, value) {
        Span name, member;
        if ((i && !consume(&input, ',')) || !take_value(&input, &name) ||
            !consume(&input, ':') || !take_value(&input, &member))
            return FALSE;
        if (value == wanted) {
            *result = member;
            return TRUE;
        }
    }
    return FALSE;
}

/* Cache spans once per immutable document. A range may later contain cells
 * from several saves, and a clipboard copy need not scan unrelated cells. */
static gboolean index_cells(Backing *backing, yyjson_val *cells)
{
    Span input = { backing->bytes, backing->bytes + backing->length };
    yyjson_val *root = yyjson_doc_get_root(backing->json);
    gboolean found = root == cells ? take_value(&input, &backing->array) :
                     member_span(input, root, cells, &backing->array);
    if (!found)
        return FALSE;
    backing->n_slots = yyjson_arr_size(cells);
    backing->slots = g_new(Span, backing->n_slots);
    return split_array(backing->array, backing->slots, backing->n_slots);
}

static gboolean slide_baseline(IocCell *cell, Slide *saved, GError **error)
{
    if (!can_edit(cell->book, error))
        return FALSE;
    if (!ioc_cell_editable(cell)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "Cell is not editable");
        return FALSE;
    }
    yyjson_val *meta = cell_metadata(cell);
    yyjson_val *slides = yyjson_obj_get(meta, "slideshow");
    yyjson_val *role = yyjson_obj_get(slides, "slide_type");
    *saved = (Slide){ .type = saved_slide_type(cell), .slideshow = slides != NULL };
    if (!saved->type) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Unknown, malformed or ambiguous slideshow marker");
        return FALSE;
    }
    if (!role)
        return TRUE;
    Span raw;
    if (!member_span(cell_span(cell), cell->base, meta, &raw) ||
        !member_span(raw, meta, slides, &raw) || !member_span(raw, slides, role, &raw) ||
        (gsize)(raw.end - raw.start) >= sizeof saved->json) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not preserve original slideshow marker");
        return FALSE;
    }
    memcpy(saved->json, raw.start, raw.end - raw.start);
    return TRUE;
}

static Slide replace_slide(IocCell *cell, const Slide *saved, Slide next)
{
    Slide old = cell->slide ? *cell->slide : *saved;
    g_clear_pointer(&cell->slide, g_free);
    if (next.slideshow != saved->slideshow || !g_str_equal(next.json, saved->json))
        cell->slide = g_memdup2(&next, sizeof next);
    input_changed(cell->book);
    return old;
}

static Slide new_slide(const char *type)
{
    Slide slide = { .type = type, .slideshow = TRUE };
    g_snprintf(slide.json, sizeof slide.json, "\"%s\"", g_str_equal(type, "-") ? "" : type);
    return slide;
}

gboolean ioc_cell_set_slide_type(IocCell *cell, const char *type, IocSlideEdit **undo, GError **error)
{
    type = slide_type(type);
    if (!type || (undo && *undo)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid slideshow edit");
        return FALSE;
    }
    Slide saved;
    if (!slide_baseline(cell, &saved, error))
        return FALSE;
    if (g_str_equal(type, cell->slide ? cell->slide->type : saved.type))
        return TRUE;
    Slide next = !g_str_equal(type, "-") && g_str_equal(type, saved.type) ? saved : new_slide(type);
    Slide old = replace_slide(cell, &saved, next);
    if (undo) {
        *undo = g_new(IocSlideEdit, 1);
        **undo = (IocSlideEdit){ cell, next.type, old };
    }
    return TRUE;
}

gboolean ioc_cell_swap_slide_type(IocCell *cell, IocSlideEdit *edit, GError **error)
{
    Slide saved;
    if (!slide_baseline(cell, &saved, error))
        return FALSE;
    if (!edit || edit->cell != cell ||
        !g_str_equal(edit->expected, cell->slide ? cell->slide->type : saved.type)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Stale slideshow edit");
        return FALSE;
    }
    edit->expected = edit->swap.type;
    edit->swap = replace_slide(cell, &saved, edit->swap);
    return TRUE;
}

static void array_separator(GString *out, Span raw, const Span *items, gsize n, gsize i)
{
    if (!n) {
        if (i)
            g_string_append_c(out, ',');
        return;
    }
    gsize slot = MIN(i, n - 1);
    const char *start = slot ? items[slot - 1].end : raw.start + 1;
    gsize length = items[slot].start - start;
    /* Never multiply an arbitrarily large whitespace run on insertion. */
    if (i >= n && length > MAX_SEPARATOR) {
        g_string_append_c(out, ',');
        return;
    }
    if (i && !slot)
        g_string_append_c(out, ',');
    g_string_append_len(out, start, length);
}

static void array_end(GString *out, Span raw, const Span *items, gsize n)
{
    const char *suffix = n ? items[n - 1].end : raw.start + 1;
    g_string_append_len(out, suffix, raw.end - suffix);
}

static gboolean write_string(GString *out, Span raw, yyjson_val *base, const char *text, gsize len)
{
    if (yyjson_equals_strn(base, text, len)) {
        g_string_append_len(out, raw.start, raw.end - raw.start);
        return TRUE;
    }
    yyjson_val value = {0};
    if (!yyjson_set_strn(&value, text, len))
        return FALSE;
    g_autofree char *json = yyjson_val_write(&value, 0, NULL);
    if (!json)
        return FALSE;
    g_string_append(out, json);
    return TRUE;
}

static gboolean write_name(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    return write_string(out, raw, base, data, strlen(data));
}

static gboolean write_source(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const GString *text = data;
    if (yyjson_is_str(base))
        return write_string(out, raw, base, text->str, text->len);
    if (!base) {
        raw.start = "[]";
        raw.end = raw.start + 2;
    }
    gsize n = yyjson_arr_size(base);
    g_autofree Span *parts = g_new(Span, n);
    if (!split_array(raw, parts, n))
        return FALSE;
    yyjson_arr_iter iter = yyjson_arr_iter_with(base);
    const char *p = text->str, *end = p + text->len;
    g_string_append_c(out, '[');
    for (gsize i = 0; p < end; i++) {
        const char *newline = memchr(p, '\n', end - p);
        const char *next = newline ? newline + 1 : end;
        array_separator(out, raw, parts, n, i);
        Span part = i < n ? parts[i] : (Span){0};
        if (!write_string(out, part, yyjson_arr_iter_next(&iter), p, next - p))
            return FALSE;
        p = next;
    }
    array_end(out, raw, parts, n);
    return TRUE;
}

static gboolean write_literal(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    (void)raw;
    (void)base;
    g_string_append(out, data);
    return TRUE;
}

static gboolean write_slideshow(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const Slide *slide = data;
    Field role = { "slide_type", *slide->json ? write_literal : NULL, slide->json };
    return write_object(out, raw, base, &role, 1);
}

static gboolean write_cell_metadata(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const Slide *slide = data;
    Field slides = { "slideshow", slide && slide->slideshow ? write_slideshow : NULL, slide };
    return write_object(out, raw, base, &slides, 1);
}

static gboolean write_outputs(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const IocCell *cell = data;
    g_autofree char *json = ioc_cell_outputs_json(cell);
    if (!json)
        return FALSE;
    /* An execution override includes the count even when its outputs did not
     * change. Compare compact JSON on the save worker, without a recursive
     * comparison of opaque MIME data or losing key order and raw numbers. */
    if (base && yyjson_arr_size(base) == ioc_cell_output_count(cell)) {
        g_autofree char *saved = yyjson_val_write(base, 0, NULL);
        if (!saved)
            return FALSE;
        if (g_str_equal(saved, json)) {
            g_string_append_len(out, raw.start, raw.end - raw.start);
            return TRUE;
        }
    }
    g_string_append(out, json);
    return TRUE;
}

/* A target kind requests a transform; a replacement source denotes split or
 * merge. Otherwise this is the same lossless writer for save and clipboard. */
static gboolean write_cell(GString *out, const IocCell *cell, const char *target, const GString *source)
{
    Span raw = cell_span(cell);
    gboolean new_id = cell->id && !yyjson_equals_str(yyjson_obj_get(cell->base, "id"), cell->id);
    if (cell->base && !target && !new_id && !cell->edit && !cell->override && !cell->slide) {
        g_string_append_len(out, raw.start, raw.end - raw.start);
        return TRUE;
    }
    const char *kind = target ? target : cell->kind;
    gboolean code = g_str_equal(kind, "code");
    gboolean convert = !g_str_equal(kind, cell->kind);
    Field fields[7];
    gsize n = 0;
    if (!cell->base || convert)
        fields[n++] = (Field){ "cell_type", write_name, kind };
    if (new_id)
        fields[n++] = (Field){ "id", write_name, cell->id };
    if (!cell->base || cell->slide)
        fields[n++] = (Field){ "metadata", write_cell_metadata, cell->slide };
    if (target && code)
        fields[n++] = (Field){ .name = "attachments" };
    char number[32] = "null";
    if (target && !code) {
        fields[n++] = (Field){ .name = "execution_count" };
        fields[n++] = (Field){ .name = "outputs" };
    } else if (source || convert) {
        fields[n++] = (Field){ "execution_count", write_literal, "null" };
        fields[n++] = (Field){ "outputs", write_literal, "[]" };
    } else if (cell->override || (!cell->base && code)) {
        guint64 count;
        if (ioc_cell_execution_count(cell, &count))
            g_snprintf(number, sizeof number, "%" G_GUINT64_FORMAT, count);
        fields[n++] = (Field){ "execution_count", write_literal, number };
        fields[n++] = (Field){ "outputs", write_outputs, cell };
    }
    if (!cell->base || cell->edit || (source && !g_string_equal(source, cell->source)))
        fields[n++] = (Field){ "source", write_source, source ? source : ioc_cell_source(cell) };
    return write_object(out, raw, cell->base, fields, n);
}

static char *copy_cells(const IocNotebook *book, guint first, const guint *indices, guint n, GError **error)
{
    g_autoptr(GString) out = g_string_new("[");
    for (guint i = 0; i < n; i++) {
        if (i)
            g_string_append_c(out, ',');
        if (!write_cell(out, ioc_notebook_cell(book, indices ? indices[i] : first + i), NULL, NULL)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not copy cells");
            return NULL;
        }
    }
    g_string_append_c(out, ']');
    return g_string_free(g_steal_pointer(&out), FALSE);
}

char *ioc_notebook_copy_cells(const IocNotebook *book, guint first, guint n, GError **error)
{
    if (!valid_range(book, first, n, error))
        return NULL;
    return copy_cells(book, first, NULL, n, error);
}

char *ioc_notebook_copy_indices(const IocNotebook *book, const guint *indices, guint n, GError **error)
{
    if (!valid_indices(indices, n, book->cells->len, error))
        return NULL;
    return copy_cells(book, 0, indices, n, error);
}

static IocCells *parse_range(char *json, gboolean conversion, GError **error)
{
    gsize length = json ? strlen(json) : 0;
    g_autoptr(Backing) backing = backing_new(parse_json(json, length, error), json, length);
    if (!backing->json)
        return NULL;
    yyjson_val *array = yyjson_doc_get_root(backing->json);
    if (!yyjson_is_arr(array) || !yyjson_arr_size(array) || yyjson_arr_size(array) > G_MAXINT ||
        !index_cells(backing, array)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Expected a nonempty cell array");
        return NULL;
    }
    g_autoptr(IocCells) cells = cells_new(backing->n_slots);
    g_autoptr(GHashTable) ids = g_hash_table_new(g_str_hash, g_str_equal);
    size_t i, n;
    yyjson_val *value;
    yyjson_arr_foreach(array, i, n, value) {
        if (conversion && yyjson_is_null(value))
            continue;
        IocCell *cell = cells->items[i] = g_new0(IocCell, 1);
        cell->backing = g_atomic_rc_box_acquire(backing);
        cell->slot = i;
        const char *problem = load_cell(cell, value, ids);
        if (problem) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Cell %zu: %s", i + 1, problem);
            return NULL;
        }
    }
    return g_steal_pointer(&cells);
}

IocCells *ioc_cells_paste(IocNotebook *book, const char *json, GError **error)
{
    if (!can_edit(book, error))
        return NULL;
    g_autoptr(IocCells) cells = parse_range(g_strdup(json), FALSE, error);
    if (!cells)
        return NULL;
    g_autoptr(GHashTable) ids = ids_except(book, 0, 0);
    for (guint i = 0; i < cells->len; i++) {
        IocCell *cell = cells->items[i];
        if (g_str_equal(cell->kind, "code") && yyjson_obj_get(cell->base, "attachments")) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Code cell %u has attachments; move or remove them before pasting", i + 1);
            return NULL;
        }
        yyjson_val *id = yyjson_obj_get(cell->base, "id");
        if (id)
            g_hash_table_add(ids, (gpointer)yyjson_get_str(id));
    }
    for (guint i = 0; i < cells->len; i++) {
        IocCell *cell = cells->items[i];
        if (book->minor >= 5 || cell->id) {
            g_free(cell->id);
            cell->id = fresh_id(ids);
            g_hash_table_add(ids, cell->id);
        }
    }
    return g_steal_pointer(&cells);
}

static gboolean can_transform(const IocCell *cell, guint index, const char *target, gboolean later,
                              GError **error)
{
    if (!ioc_cell_source(cell)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Cell %u has an unknown type; select only code, markdown or raw cells", index + 1);
        return FALSE;
    }
    gboolean editable = ioc_cell_editable(cell);
    if (!editable || (later && !ioc_cell_deletable(cell))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                    editable ? "Cell %u cannot be deleted" : "Cell %u is not editable", index + 1);
        return FALSE;
    }
    yyjson_val *attachments = yyjson_obj_get(cell->base, "attachments");
    if (attachments && (!yyjson_is_obj(attachments) ||
        (yyjson_obj_size(attachments) && (later || g_str_equal(target, "code"))))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Cell %u has incompatible attachments; move or remove them first", index + 1);
        return FALSE;
    }
    if (!g_str_equal(cell->kind, "code")) {
        yyjson_val *outputs = yyjson_obj_get(cell->base, "outputs");
        yyjson_val *count = yyjson_obj_get(cell->base, "execution_count");
        if ((outputs && (!yyjson_is_arr(outputs) || yyjson_arr_size(outputs))) ||
            (count && !yyjson_is_null(count))) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Cell %u is not code; move its unexpected outputs or execution count first", index + 1);
            return FALSE;
        }
    }
    if (!later)
        return TRUE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(cell->base, i, n, key, value) {
        if (!yyjson_equals_str(key, "cell_type") && !yyjson_equals_str(key, "source") &&
            !yyjson_equals_str(key, "id") && !yyjson_equals_str(key, "metadata") &&
            !yyjson_equals_str(key, "attachments") && !yyjson_equals_str(key, "outputs") &&
            !yyjson_equals_str(key, "execution_count")) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Cell %u has an extra field '%s'; move it to the first cell before merging",
                        index + 1, yyjson_get_str(key));
            return FALSE;
        }
    }
    return TRUE;
}

/* The second half of a split and every absorbed cell of a merge must
 * continue the first cell with the same exclusion, visibility and raw target. */
typedef struct {
    const char *role, *format, *mime;
    yyjson_val *source_hidden, *outputs_hidden;
} Continuation;

static gboolean check_continuation(const IocCell *cell, guint index, gboolean later,
                                   Continuation *tail, GError **error)
{
    const char *role = ioc_cell_slide_type(cell);
    if (!role) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                    "Cell %u has an unknown, malformed or ambiguous slideshow marker", index + 1);
        return FALSE;
    }
    if (!ioc_cell_check_visibility(cell, index, error))
        return FALSE;
    yyjson_val *meta = cell_metadata(cell);
    yyjson_val *jupyter = yyjson_obj_get(meta, "jupyter");
    yyjson_val *source = yyjson_obj_get(jupyter, "source_hidden");
    yyjson_val *outputs = yyjson_obj_get(jupyter, "outputs_hidden");
    yyjson_val *raw = g_str_equal(cell->kind, "raw") ? meta : NULL;
    yyjson_val *format_value = yyjson_obj_get(raw, "format");
    yyjson_val *mime_value = yyjson_obj_get(raw, "raw_mimetype");
    const char *format = c_string(format_value), *mime = c_string(mime_value);
    if ((format_value && !format) || (mime_value && !mime)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Cell %u has an invalid raw target", index + 1);
        return FALSE;
    }
    if (!later) {
        gboolean excluded = g_str_equal(role, "notes") || g_str_equal(role, "skip");
        *tail = (Continuation){ excluded ? role : "-", format, mime, source, outputs };
        return TRUE;
    }
    if (!g_str_equal(role, tail->role)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Cell %u has slideshow role '%s'; merging requires '%s'", index + 1, role, tail->role);
        return FALSE;
    }
    /* Distinguish an explicit false from an absent flag. */
    if (yyjson_get_tag(source) != yyjson_get_tag(tail->source_hidden) ||
        yyjson_get_tag(outputs) != yyjson_get_tag(tail->outputs_hidden)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Cell %u has different saved source or output visibility", index + 1);
        return FALSE;
    }
    if (g_strcmp0(format, tail->format) || g_strcmp0(mime, tail->mime)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Cell %u has a different raw target", index + 1);
        return FALSE;
    }
    /* Check the original containers, even when a pending edit supplies the
     * effective role. Never discard a sibling or any unrelated metadata. */
    yyjson_val *slides = yyjson_obj_get(meta, "slideshow");
    gsize fields = (slides != NULL) + (jupyter != NULL) + (format != NULL) + (mime != NULL);
    gsize flags = (source != NULL) + (outputs != NULL);
    if (yyjson_obj_size(meta) != fields || yyjson_obj_size(jupyter) != flags ||
        yyjson_obj_size(slides) != (yyjson_obj_get(slides, "slide_type") != NULL)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Cell %u has metadata; move it to the first cell before merging", index + 1);
        return FALSE;
    }
    return TRUE;
}

static gboolean write_visibility(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const Continuation *tail = data;
    Field fields[] = {
        { tail->source_hidden ? "source_hidden" : NULL, write_literal,
          yyjson_is_true(tail->source_hidden) ? "true" : "false" },
        { tail->outputs_hidden ? "outputs_hidden" : NULL, write_literal,
          yyjson_is_true(tail->outputs_hidden) ? "true" : "false" },
    };
    return write_object(out, raw, base, fields, G_N_ELEMENTS(fields));
}

static gboolean write_continuation(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const Continuation *tail = data;
    Slide slide = new_slide(tail->role);
    Field fields[] = {
        { g_str_equal(tail->role, "-") ? NULL : "slideshow", write_slideshow, &slide },
        { tail->source_hidden || tail->outputs_hidden ? "jupyter" : NULL, write_visibility, tail },
        { tail->format ? "format" : NULL, write_name, tail->format },
        { tail->mime ? "raw_mimetype" : NULL, write_name, tail->mime },
    };
    return write_object(out, raw, base, fields, G_N_ELEMENTS(fields));
}

static gboolean write_split_tail(GString *out, const IocNotebook *book, const IocCell *cell,
                                  const GString *tail, const Continuation *metadata)
{
    g_autoptr(GHashTable) ids = ids_except(book, 0, 0);
    g_autofree char *id = book->minor >= 5 ? fresh_id(ids) : NULL;
    /* Attachment references may occur on either side of the cursor. Keep
     * the original map intact on the first cell and copy it to the second. */
    yyjson_val *map = ioc_cell_attachments(cell);
    g_autofree char *attachments = yyjson_obj_size(map) ? yyjson_val_write(map, 0, NULL) : NULL;
    if (yyjson_obj_size(map) && !attachments)
        return FALSE;
    gboolean code = g_str_equal(cell->kind, "code");
    Field fields[] = {
        { "cell_type", write_name, cell->kind },
        { id ? "id" : NULL, write_name, id },
        { "metadata", write_continuation, metadata },
        { attachments ? "attachments" : NULL, write_literal, attachments },
        { code ? "execution_count" : NULL, write_literal, "null" },
        { code ? "outputs" : NULL, write_literal, "[]" },
        { "source", write_source, tail },
    };
    return write_object(out, (Span){0}, NULL, fields, G_N_ELEMENTS(fields));
}

IocCells *ioc_cells_transform(IocNotebook *book, guint first, guint n, const char *operation,
                              gsize byte_offset, GError **error)
{
    if (!can_edit(book, error) || !valid_range(book, first, n, error))
        return NULL;
    gboolean split = g_strcmp0(operation, "split") == 0;
    gboolean merge = g_strcmp0(operation, "merge") == 0;
    if (!operation || !n || (split && n != 1) || (merge && n < 2) ||
        (!split && !merge && !known_kind(operation))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "Convert one or more cells, split one cell or merge at least two cells");
        return NULL;
    }
    IocCell *head = ioc_notebook_cell(book, first);
    const char *target = split || merge ? head->kind : operation;
    Continuation tail = {0};
    for (guint i = 0; i < n; i++) {
        IocCell *cell = ioc_notebook_cell(book, first + i);
        if (merge && !g_str_equal(cell->kind, target)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "Select cells of the same type to merge");
            return NULL;
        }
        if (!can_transform(cell, first + i, target, merge && i, error) ||
            ((split || merge) && !check_continuation(cell, first + i, i != 0, &tail, error)))
            return NULL;
    }

    g_autoptr(GString) out = g_string_new("[");
    if (split) {
        const GString *text = ioc_cell_source(head);
        if (byte_offset > text->len || (text->str[byte_offset] & 0xc0) == 0x80) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Split at a UTF-8 character boundary within the cell");
            return NULL;
        }
        GString left = { text->str, byte_offset, 0 };
        GString right = { text->str + byte_offset, text->len - byte_offset, 0 };
        if (!write_cell(out, head, target, &left))
            goto failed;
        g_string_append_c(out, ',');
        if (!write_split_tail(out, book, head, &right, &tail))
            goto failed;
    } else if (merge) {
        g_autoptr(GString) text = g_string_new(NULL);
        for (guint i = 0; i < n; i++) {
            const GString *part = ioc_cell_source(ioc_notebook_cell(book, first + i));
            if (i)
                g_string_append_c(text, '\n');
            g_string_append_len(text, part->str, part->len);
        }
        if (!write_cell(out, head, target, text))
            goto failed;
    } else {
        for (guint i = 0; i < n; i++) {
            if (i)
                g_string_append_c(out, ',');
            IocCell *cell = ioc_notebook_cell(book, first + i);
            if (g_str_equal(cell->kind, target))
                g_string_append(out, "null");
            else if (!write_cell(out, cell, target, NULL))
                goto failed;
        }
    }
    g_string_append_c(out, ']');
    return parse_range(g_string_free(g_steal_pointer(&out), FALSE), !split && !merge, error);

failed:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not serialize transformed cells");
    return NULL;
}

static gboolean write_cells(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const IocNotebook *book = data;
    gsize n = yyjson_arr_size(base);
    const Span *items = book->backing->slots;
    g_string_append_c(out, '[');
    for (guint i = 0; i < book->cells->len; i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        if (i >= n && book->spacing && i < book->spacing->n_slots)
            array_separator(out, book->spacing->array, book->spacing->slots, book->spacing->n_slots, i);
        else
            array_separator(out, raw, items, n, i);
        if (!write_cell(out, cell, NULL, NULL))
            return FALSE;
    }
    array_end(out, raw, items, n);
    return TRUE;
}

static gboolean write_spec(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    const KernelEdit *kernel = data;
    Field fields[] = {
        { "name", write_name, kernel->id },
        { "display_name", write_name, kernel->display_name },
        { "language", write_name, kernel->language },
    };
    return write_object(out, raw, base, fields, G_N_ELEMENTS(fields));
}

static gboolean write_metadata(GString *out, Span raw, yyjson_val *base, gconstpointer data)
{
    Field spec = { "kernelspec", write_spec, data };
    return write_object(out, raw, base, &spec, 1);
}

static char *write_document(const IocNotebook *book)
{
    const Backing *backing = book->backing;
    g_autoptr(GString) out = g_string_sized_new(backing->length);
    Span raw = { backing->bytes, backing->bytes + backing->length };
    Field fields[] = {
        { "cells", write_cells, book },
        { "metadata", write_metadata, &book->kernel },
    };
    if (!write_object(out, raw, yyjson_doc_get_root(backing->json), fields, book->kernel.id ? 2 : 1))
        return NULL;
    return g_string_free(g_steal_pointer(&out), FALSE);
}

char *ioc_notebook_serialize(const IocNotebook *book, GError **error)
{
    if (!ioc_notebook_is_dirty(book))
        return g_strdup(book->backing->bytes);
    char *json = write_document(book);
    if (!json)
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not serialize notebook");
    return json;
}

static void install(IocNotebook *book, Backing *next, guint64 revision)
{
    yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(next->json), "cells");
    size_t i, n;
    yyjson_val *value;
    yyjson_arr_foreach(cells, i, n, value) {
        IocCell *cell = ioc_notebook_cell(book, i);
        Execution saved = saved_execution(value);
        if (cell->execution_revision > revision && !same_execution(cell->execution, saved)) {
            /* A post-cut undo can point into the OLD baseline, with no override
             * left to pin it. Keep that pair just like any other newer result. */
            if (!cell->override)
                cell->override = g_atomic_rc_box_acquire(cell->backing ? cell->backing : book->backing);
        } else {
            g_clear_pointer(&cell->override, backing_unref);
            cell->execution = saved;
        }
        backing_unref(cell->backing);
        cell->backing = g_atomic_rc_box_acquire(next);
        cell->base = value;
        cell->slot = i;
        g_clear_pointer(&cell->slide, g_free);
        if (cell->edit) {
            if (cell->source)
                g_string_free(cell->source, TRUE);
            cell->source = g_steal_pointer(&cell->edit);
        }
    }
    clear_kernel(book);
    g_clear_pointer(&book->spacing, backing_unref);
    backing_unref(book->backing);
    book->backing = g_atomic_rc_box_acquire(next);
}

gboolean ioc_notebook_rebase(IocNotebook *live, IocNotebook *saved_snapshot)
{
    if (live->origin || !saved_snapshot->published || live->backing != saved_snapshot->origin ||
        live->input_revision != saved_snapshot->input_revision)
        return FALSE;
    if (live->backing != saved_snapshot->backing)
        install(live, saved_snapshot->backing, saved_snapshot->revision);
    g_free(live->path);
    live->path = g_strdup(saved_snapshot->path);
    live->source = saved_snapshot->source;
    live->uncertain = saved_snapshot->uncertain;
    return TRUE;
}

static gboolean commit(IocNotebook *book, const char *path, gboolean replace, GError **error)
{
    book->published = FALSE;
    g_autofree char *json = ioc_notebook_serialize(book, error);
    if (!json)
        return FALSE;
    gsize length = strlen(json);
    g_autoptr(IocNotebook) candidate = load_owned(g_steal_pointer(&json), length, error);
    if (!candidate)
        return FALSE;
    IocWriteResult result = ioc_write_atomic(path, candidate->backing->bytes,
                                             replace ? book->backing->bytes : NULL, &book->source, error);
    if (result == IOC_WRITE_FAILED)
        return FALSE;
    install(book, candidate->backing, book->revision);
    if (!replace) {
        g_free(book->path);
        book->path = g_strdup(path);
    }
    book->published = TRUE;
    book->uncertain = result == IOC_WRITE_UNCERTAIN;
    return !book->uncertain;
}

gboolean ioc_notebook_save(IocNotebook *book, GError **error)
{
    if (!book->path) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "No path; use Save As");
        return FALSE;
    }
    if (!book->uncertain && !ioc_notebook_is_dirty(book)) {
        book->published = ioc_verify_original(book->path, book->backing->bytes, error);
        return book->published;
    }
    return commit(book, book->path, TRUE, error);
}

gboolean ioc_notebook_save_as(IocNotebook *book, const char *path, GError **error)
{
    g_autofree char *absolute = absolute_path(path);
    return commit(book, absolute, FALSE, error);
}
