#pragma once

#include <gio/gio.h>
#include <sys/stat.h>
#include <yyjson.h>

typedef struct IocNotebook IocNotebook;
typedef struct IocCell IocCell;
typedef struct IocCells IocCells;
typedef struct IocSlideEdit IocSlideEdit;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocSlideEdit, g_free)

IocNotebook *ioc_notebook_new(void);
IocNotebook *ioc_notebook_open(const char *path, GError **error);
IocNotebook *ioc_notebook_parse(const char *json, gsize length, GError **error);
void ioc_notebook_free(IocNotebook *book);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocNotebook, ioc_notebook_free)

/* Borrowed strings. No path for untitled documents; no kernel is required. */
const char *ioc_notebook_path(const IocNotebook *book);
/* The last file opened or published, even if its path now points elsewhere. */
gboolean ioc_notebook_is_source(const IocNotebook *book, const struct stat *file);
const char *ioc_notebook_kernel(const IocNotebook *book);
const char *ioc_notebook_language(const IocNotebook *book);
/* Saved language_info strings are not hints for a newly selected kernel. */
const char *ioc_notebook_language_info(const IocNotebook *book, const char *key);
/* NULL or the saved ID restores the saved kernelspec, ignoring the other arguments.
 * A new ID uses ASCII letters, digits, '.', '-' or '_' and requires a nonempty
 * UTF-8 display name and language. */
gboolean ioc_notebook_set_kernel(IocNotebook *book, const char *id, const char *display_name,
                                 const char *language, GError **error);
guint ioc_notebook_minor(const IocNotebook *book);
gboolean ioc_notebook_is_dirty(const IocNotebook *book);
/* Effective changes, including undo, advance this per-document counter; saves do not. */
guint64 ioc_notebook_revision(const IocNotebook *book);
/* Owned SHA-256 of the last saved bytes, not of pending edits. */
char *ioc_notebook_baseline_digest(const IocNotebook *book);
/* Conservative serialized JSON byte bound, excluding record framing. No serialization. */
gboolean ioc_notebook_snapshot_fits(const IocNotebook *book, gsize limit);
/* Capture on the owning thread. The independent, read-only copy can be handed
 * to one worker for serialization or Save/Save As. Free it like any notebook. */
IocNotebook *ioc_notebook_snapshot(const IocNotebook *book);
/* After the worker returns TRUE or reports uncertain publication, install its
 * baseline on the owner thread before replaying pending edits. Only execution
 * may change between capture and rebase. Reject stale/failed snapshots without
 * modifying live. Neither argument is consumed. */
gboolean ioc_notebook_rebase(IocNotebook *live, IocNotebook *saved_snapshot);
/* A failed directory sync after rename advances path and baseline despite
 * save returning FALSE. On a snapshot this reports only its last save attempt;
 * on a live book it persists until a successful save. Separate from dirty. */
gboolean ioc_notebook_uncertain(const IocNotebook *book);

/* Cells are borrowed until removed or the notebook is freed. Moving or saving
 * does not invalidate a cell. Indices and persisted IDs are not object handles. */
guint ioc_notebook_count(const IocNotebook *book);
IocCell *ioc_notebook_cell(const IocNotebook *book, guint index);
IocCell *ioc_notebook_insert(IocNotebook *book, guint index, const char *kind);
gboolean ioc_notebook_move(IocNotebook *book, guint from, guint to);
gboolean ioc_notebook_remove(IocNotebook *book, guint index);

/* Owned, detached range. NULL represents an empty range. Size estimates
 * retained memory, counting shared JSON storage once within this range. */
void ioc_cells_free(IocCells *cells);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocCells, ioc_cells_free)
guint ioc_cells_count(const IocCells *cells);
/* Conversion and its inverse span the whole range, but leave matching
 * offsets live. Such a range requires an equal-length exchange. */
gboolean ioc_cells_keeps(const IocCells *cells, guint offset);
gsize ioc_cells_size(const IocCells *cells);
/* Replace [first, first + remove) with *swap. On success *swap owns the
 * removed handles, even across Save. For the inverse, remove the number
 * inserted. On failure neither argument changes. This undo primitive does
 * not enforce metadata permissions: check those at the user action. */
gboolean ioc_notebook_exchange(IocNotebook *book, guint first, guint remove, IocCells **swap,
                               GError **error);
/* Indexed operations take a nonempty, strictly increasing list. With *swap
 * NULL, detach the listed cells right to left; otherwise restore its n cells
 * left to right at those final positions. Same ownership/permissions as exchange.
 * All checks precede the first splice. The optional observer can mirror each
 * contiguous run immediately after it is applied, but must not edit the book. */
typedef void (*IocSpliceFunc)(guint first, guint remove, guint insert, gpointer data);
gboolean ioc_notebook_exchange_indices(IocNotebook *book, const guint *indices, guint n,
                                       IocCells **swap, IocSpliceFunc spliced, gpointer data, GError **error);
/* Owned JSON array for the internal clipboard. Paste assigns fresh IDs
 * (ID-less cells stay ID-less in pre-4.5 notebooks). Paste and transform
 * prepare a range without modifying the notebook. */
char *ioc_notebook_copy_cells(const IocNotebook *book, guint first, guint n, GError **error);
char *ioc_notebook_copy_indices(const IocNotebook *book, const guint *indices, guint n, GError **error);
IocCells *ioc_cells_paste(IocNotebook *book, const char *json, GError **error);
/* code/markdown/raw, split (one cell, UTF-8 byte boundary), or merge (two
 * or more like cells). Split keeps metadata on the first half, carrying
 * exclusions, visibility, raw target and attachments to the second. Merge
 * keeps the first role and refuses incompatible or lossy combinations.
 * Confirm discarding code results before applying a split, merge or conversion
 * out of code. */
IocCells *ioc_cells_transform(IocNotebook *book, guint first, guint n, const char *operation,
                              gsize byte_offset, GError **error);

const char *ioc_cell_kind(const IocCell *cell);
const char *ioc_cell_id(const IocCell *cell);
/* Last source/result edit, not a move, save or reattachment. */
guint64 ioc_cell_revision(const IocCell *cell);
gboolean ioc_cell_editable(const IocCell *cell);
gboolean ioc_cell_deletable(const IocCell *cell);
/* Require unambiguous Jupyter visibility before projection or structural edits. */
gboolean ioc_cell_check_visibility(const IocCell *cell, guint index, GError **error);
gboolean ioc_cell_outputs_hidden(const IocCell *cell);
gboolean ioc_cell_source_hidden(const IocCell *cell);
/* Borrowed slide/subslide/fragment/notes/skip, "-" for absent, "" or "-",
 * NULL for malformed, ambiguous or unknown markers. */
const char *ioc_cell_slide_type(const IocCell *cell);
/* Only raw cells with unambiguous absent, empty or text/plain raw_mimetype. */
gboolean ioc_cell_raw_plain(const IocCell *cell);
/* In-place, without changing source/result revision. Both "-" and "" choose
 * Continue (written as "" on change). Optional *undo must start NULL; it stays
 * NULL on failure or no-op. Keep the token for this same cell in history order,
 * swap for both undo and redo (also across saves), and g_free when discarded. */
gboolean ioc_cell_set_slide_type(IocCell *cell, const char *type, IocSlideEdit **undo, GError **error);
gboolean ioc_cell_swap_slide_type(IocCell *cell, IocSlideEdit *edit, GError **error);
/* Borrowed until the next source edit. Unknown cell types have no editable
 * source. Use the length, not strlen: JSON strings can contain U+0000. */
const GString *ioc_cell_source(const IocCell *cell);
gboolean ioc_cell_set_source(IocCell *cell, const char *text, gssize length, GError **error);
gboolean ioc_cell_execution_count(const IocCell *cell, guint64 *count);
guint ioc_cell_output_count(const IocCell *cell);
/* Borrowed read-only array (possibly NULL), invalidated by execution edits
 * and saves. Non-code cells' extra fields are opaque, not results. */
yyjson_val *ioc_cell_outputs(const IocCell *cell);
/* Borrowed read-only attachment map (possibly NULL), invalidated by saves. */
yyjson_val *ioc_cell_attachments(const IocCell *cell);
/* Owned compact JSON, including "[]" when there are no outputs. */
char *ioc_cell_outputs_json(const IocCell *cell);
/* Code cells only. Replace outputs with a JSON array of objects. A NULL count
 * means JSON null; pass NULL and "[]" to clear. */
gboolean ioc_cell_set_execution(IocCell *cell, const guint64 *count, const char *outputs_json,
                                GError **error);

/* Returns owned UTF-8 JSON. Saving in place checks for external changes;
 * Save As only creates new files. Neither operation starts a kernel. */
char *ioc_notebook_serialize(const IocNotebook *book, GError **error);
gboolean ioc_notebook_save(IocNotebook *book, GError **error);
gboolean ioc_notebook_save_as(IocNotebook *book, const char *path, GError **error);
