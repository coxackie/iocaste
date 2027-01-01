#include "window.h"
#include "navigation.h"
#include "outline.h"

#include <string.h>

#define HISTORY_LIMIT 64
#define HISTORY_BYTES (64 * 1024 * 1024)

typedef struct {
    guint anchor, last;
    guint first, n;
    guint *indices; /* Only for disjoint sets, in document order. */
} Selection;

typedef struct {
    Selection before, after;
    /* Moves and slideshow edits keep live handles. Other operations exchange
     * just the affected cells. */
    guint from, to;
    guint first, live;
    gboolean edit_on_redo;
    const guint *indices; /* Borrows before.indices for Cut/Delete only. */
    IocCells *swap;
    IocSlideEdit *slide;
    GPtrArray *sources; /* Local result provenance, never serialized. */
    guint64 revision;
    gsize bytes;
} Change;

struct IocStructure {
    GQueue undo, redo;
    GdkClipboard *clipboard;
    guint64 role_epoch;
    guint role_index;
    gboolean role_valid;
};

static Selection selection(IocWindow *self)
{
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    guint n = gtk_bitset_get_size(self->selection);
    Selection result = { self->anchor, self->selected, first, n, NULL };
    if (n != end - first) {
        result.indices = g_new(guint, n);
        GtkBitsetIter iter;
        guint i = 0, index;
        for (gboolean valid = gtk_bitset_iter_init_first(&iter, self->selection, &index); valid;
             valid = gtk_bitset_iter_next(&iter, &index))
            result.indices[i++] = index;
    }
    return result;
}

static Selection range_selection(guint first, guint n)
{
    return (Selection){ first, n ? first + n - 1 : first, first, n, NULL };
}

static void select_cells(IocWindow *self, Selection target)
{
    if (!target.n || (!target.indices && MIN(target.anchor, target.last) == target.first &&
                      MAX(target.anchor, target.last) + 1 == target.first + target.n)) {
        ioc_editor_select_range(self, target.anchor, target.last);
        return;
    }
    g_autoptr(GtkBitset) set = target.indices ? gtk_bitset_new_empty() : gtk_bitset_new_range(target.first, target.n);
    if (target.indices) {
        for (guint i = 0; i < target.n; i++)
            gtk_bitset_add(set, target.indices[i]);
    }
    ioc_editor_select_set(self, set, target.anchor, target.last);
}

static guint change_index(const Change *change, guint i)
{
    return change->indices ? change->indices[i] : change->first + i;
}

static void change_free(gpointer data)
{
    Change *change = data;
    g_free(change->before.indices);
    ioc_cells_free(change->swap);
    g_free(change->slide);
    g_clear_pointer(&change->sources, g_ptr_array_unref);
    g_free(change);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Change, change_free)

void ioc_structure_reset(IocWindow *self)
{
    g_queue_clear_full(&self->structure->undo, change_free);
    g_queue_clear_full(&self->structure->redo, change_free);
}

void ioc_structure_free(IocWindow *self)
{
    if (self->structure) {
        ioc_structure_reset(self);
        g_clear_pointer(&self->structure, g_free);
    }
}

static void push(IocWindow *self, Change *change, gboolean redo)
{
    IocStructure *s = self->structure;
    GQueue *stack = redo ? &s->redo : &s->undo;
    change->revision = ioc_notebook_revision(self->book);
    change->bytes = ioc_cells_size(change->swap);
    if (change->before.indices && change->bytes < HISTORY_BYTES)
        change->bytes += MIN(change->before.n, HISTORY_BYTES / sizeof(guint)) * sizeof(guint);
    for (guint i = 0; change->sources && i < change->sources->len && change->bytes < HISTORY_BYTES; i++) {
        const char *source = g_ptr_array_index(change->sources, i);
        change->bytes += sizeof source + (source ? strlen(source) + 1 : 0);
    }
    g_queue_push_head(stack, change);
    /* The nearest inverse is always retained, even for a single oversized
     * deletion. Never leave a gap between a stack and the current document. */
    gsize left = HISTORY_BYTES;
    guint slots = HISTORY_LIMIT;
    GQueue *queues[] = {stack, redo ? &s->undo : &s->redo};
    for (guint i = 0; i < G_N_ELEMENTS(queues); i++) {
        GQueue *q = queues[i];
        for (GList *p = q->head; p; p = p->next) {
            Change *item = p->data;
            if (!slots || (item != change && item->bytes > left)) {
                while (q->tail != p)
                    change_free(g_queue_pop_tail(q));
                change_free(g_queue_pop_tail(q));
                break;
            }
            slots--;
            left -= MIN(item->bytes, left);
        }
    }
}

static void applied(IocWindow *self, Change *change, gboolean undo)
{
    push(self, change, undo);
    if (change->slide) {
        /* No splice or reselection: leave focus, text undo and live results alone. */
        if (self->structure->role_index == change->first)
            self->structure->role_index = G_MAXUINT;
        ioc_editor_update_marker(self, change->first);
        ioc_window_update(self);
    } else {
        select_cells(self, undo ? change->before : change->after);
    }
}

static void record(IocWindow *self, Change *change)
{
    g_queue_clear_full(&self->structure->redo, change_free);
    applied(self, change, FALSE);
}

static gboolean available(IocWindow *self, const Change *change)
{
    if (change->first > self->rows->len)
        return FALSE;
    for (guint i = 0; i < change->live; i++) {
        guint index = change_index(change, i);
        if (index >= self->rows->len || ioc_execution_pending(self, g_ptr_array_index(self->rows, index)))
            return FALSE;
    }
    return TRUE;
}

static gboolean role_input(IocWindow *self, guint index)
{
    GtkWidget *input = ioc_editor_input(self, index);
    if (!GTK_IS_TEXT_VIEW(input) || !gtk_text_view_get_editable(GTK_TEXT_VIEW(input)) || !gtk_widget_get_sensitive(input))
        return FALSE;
    GtkWidget *card = g_ptr_array_index(self->rows, index);
    return !g_object_get_data(G_OBJECT(card), "pending-edit");
}

static gboolean can_replay(IocWindow *self, GQueue *stack)
{
    Change *change = g_queue_peek_head(stack);
    return change && (change->from != change->to || available(self, change)) &&
           (!change->slide || role_input(self, change->first));
}

static const char *clipboard_cells(IocWindow *self)
{
    GdkContentProvider *provider = gdk_clipboard_get_content(self->structure->clipboard);
    return provider ? g_object_get_data(G_OBJECT(provider), "iocaste-cells") : NULL;
}

static gboolean single_cell(IocWindow *self)
{
    return self->selected < self->rows->len && gtk_bitset_get_size(self->selection) == 1 &&
           gtk_bitset_contains(self->selection, self->selected);
}

static void update_role(IocWindow *self, gboolean editable)
{
    IocStructure *s = self->structure;
    guint index = single_cell(self) ? self->selected : G_MAXUINT;
    /* Source/result edits and saves cannot change roles. Avoid validating
     * metadata on every keystroke; splices, moves and resets advance the epoch. */
    if (s->role_epoch != self->structure_epoch || s->role_index != index) {
        const char *role = index == G_MAXUINT ? NULL : ioc_cell_slide_type(ioc_notebook_cell(self->book, index));
        s->role_epoch = self->structure_epoch;
        s->role_index = index;
        s->role_valid = role != NULL;
        GAction *action = g_action_map_lookup_action(G_ACTION_MAP(self), "slide-role");
        g_simple_action_set_state(G_SIMPLE_ACTION(action), g_variant_new_string(role ? role : "-"));
    }
    ioc_window_enable(self, "slide-role", editable && s->role_valid && role_input(self, index));
}

void ioc_structure_update(IocWindow *self, gboolean ready)
{
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    guint total = ioc_notebook_count(self->book);
    gboolean selected = ready && first < end;
    gboolean up = selected && ioc_outline_neighbor(self, self->selected, TRUE) != G_MAXUINT;
    gboolean down = selected && ioc_outline_neighbor(self, self->selected, FALSE) != G_MAXUINT;
    gboolean change = ready && !self->reading;
    gboolean range = selected && gtk_bitset_get_size(self->selection) == end - first;
    gboolean deletable = change && selected, editable = change && range;
    gboolean merge = editable && end > first + 1;
    GtkBitsetIter iter;
    guint i;
    for (gboolean valid = deletable && gtk_bitset_iter_init_first(&iter, self->selection, &i); valid;
         valid = gtk_bitset_iter_next(&iter, &i)) {
        if (i >= self->rows->len || ioc_execution_pending(self, g_ptr_array_index(self->rows, i))) {
            deletable = editable = FALSE;
            break;
        }
        IocCell *cell = ioc_notebook_cell(self->book, i);
        deletable &= ioc_cell_deletable(cell);
        editable = editable && ioc_cell_editable(cell) && GTK_IS_TEXT_VIEW(ioc_editor_input(self, i));
        if (merge && i != first)
            merge = ioc_cell_deletable(cell) &&
                    g_str_equal(ioc_cell_kind(cell), ioc_cell_kind(ioc_notebook_cell(self->book, first)));
    }
    ioc_window_enable(self, "previous", up);
    ioc_window_enable(self, "next", down);
    ioc_window_enable(self, "extend-up", selected && self->selected > 0);
    ioc_window_enable(self, "extend-down", selected && self->selected + 1 < total);
    ioc_window_enable(self, "select-cells", selected);
    ioc_window_enable(self, "move-up", change && range && first > 0);
    ioc_window_enable(self, "move-down", change && range && end < total);
    ioc_window_enable(self, "insert", change);
    ioc_window_enable(self, "insert-above", change);
    ioc_window_enable(self, "copy-cells", selected);
    ioc_window_enable(self, "cut-cells", deletable);
    ioc_window_enable(self, "paste-cells", change && clipboard_cells(self));
    ioc_window_enable(self, "duplicate", change && selected);
    ioc_window_enable(self, "delete", deletable);
    ioc_window_enable(self, "convert", editable);
    update_role(self, editable);
    ioc_window_enable(self, "split", editable && end == first + 1 && gtk_widget_is_visible(ioc_editor_input(self, first)));
    ioc_window_enable(self, "merge", editable && merge);
    ioc_window_enable(self, "undo-cells", change && can_replay(self, &self->structure->undo));
    ioc_window_enable(self, "redo-cells", change && can_replay(self, &self->structure->redo));
}

static void select_all(IocWindow *self, guint last)
{
    ioc_editor_select_range(self, 0, last);
}

static void navigate(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "select-cells")) {
        guint count = ioc_notebook_count(self->book);
        if (count && !ioc_editor_defer_jump(self, count - 1, select_all))
            select_all(self, count - 1);
    } else if (g_str_has_prefix(name, "extend-")) {
        guint next = g_str_equal(name, "extend-up") ? self->selected - 1 : self->selected + 1;
        ioc_editor_select_range(self, self->anchor, next);
    } else {
        ioc_editor_focus(self, ioc_outline_neighbor(self, self->selected, g_str_equal(name, "previous")));
    }
}

static gboolean reorder(IocWindow *self, guint from, guint to)
{
    ioc_editor_ensure(self, MAX(from, to));
    if (!ioc_notebook_move(self->book, from, to))
        return FALSE;
    ioc_editor_reorder(self, from, to);
    return TRUE;
}

static void move(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    if (gtk_bitset_get_size(self->selection) != end - first)
        return;
    gboolean up = g_str_equal(g_action_get_name(G_ACTION(action)), "move-up");
    guint from = up ? first - 1 : end;
    guint to = up ? end - 1 : first;
    Selection before = selection(self);
    if (!reorder(self, from, to))
        return;
    Change *change = g_new0(Change, 1);
    change->before = before;
    change->after = (Selection){up ? before.anchor - 1 : before.anchor + 1,
                                up ? before.last - 1 : before.last + 1,
                                up ? first - 1 : first + 1, before.n, NULL};
    change->from = from;
    change->to = to;
    record(self, change);
}

static void insert_cell(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    IocWindow *self = data;
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    guint at = g_str_equal(g_action_get_name(G_ACTION(action)), "insert-above") ? first : end;
    if (!ioc_notebook_insert(self->book, at, g_variant_get_string(parameter, NULL)))
        return;
    Change *change = g_new0(Change, 1);
    change->before = selection(self);
    change->after = range_selection(at, 1);
    change->first = at;
    change->live = 1;
    change->edit_on_redo = TRUE;
    ioc_editor_splice(self, at, 0, 1, TRUE);
    ioc_editor_renumber(self);
    record(self, change);
}

typedef struct {
    IocWindow *self;
    Change *change;
    guint remaining;
    gboolean edit;
} Splice;

static void keep_source(Change *change, guint i, char *source)
{
    if (!source)
        return;
    if (!change->sources) {
        change->sources = g_ptr_array_new_with_free_func(g_free);
        g_ptr_array_set_size(change->sources, change->live);
    }
    g_ptr_array_index(change->sources, i) = source;
}

static void spliced(guint first, guint remove, guint insert, gpointer data)
{
    Splice *splice = data;
    Change *change = splice->change;
    /* Runs are removed from the right. Keep provenance in document order,
     * without retaining GTK widgets or transient display associations. */
    splice->remaining -= remove;
    /* Only equal-length conversions can have gaps. Mirror each changed
     * run without detaching the intervening editors or their live results. */
    guint start = 0;
    for (guint i = 0; i < remove; i++) {
        if (ioc_cells_keeps(change->swap, i)) {
            if (i > start)
                ioc_editor_splice(splice->self, first + start, i - start, i - start, splice->edit);
            start = i + 1;
            continue;
        }
        GtkWidget *card = g_ptr_array_index(splice->self->rows, first + i);
        keep_source(change, splice->remaining + i, g_object_steal_data(G_OBJECT(card), "output-source"));
    }
    if (start < remove || start < insert)
        ioc_editor_splice(splice->self, first + start, remove - start, insert - start, splice->edit);
}

static gboolean exchange(IocWindow *self, Change *change, gboolean edit)
{
    guint n = ioc_cells_count(change->swap);
    g_autoptr(GError) error = NULL;
    g_autoptr(GPtrArray) restore = g_steal_pointer(&change->sources);
    Splice splice = { self, change, change->live, edit };
    gboolean ok;
    if (change->indices) {
        ok = ioc_notebook_exchange_indices(self->book, change->indices, change->before.n,
                                           &change->swap, spliced, &splice, &error);
    } else {
        ok = ioc_notebook_exchange(self->book, change->first, change->live, &change->swap, &error);
        if (ok)
            spliced(change->first, change->live, n, &splice);
    }
    if (!ok) {
        change->sources = g_steal_pointer(&restore);
        ioc_window_error(self, "Cannot Change Cells", error->message);
        return FALSE;
    }
    if (change->live != n)
        ioc_editor_renumber(self);
    change->live = n;
    for (guint i = 0; restore && i < n; i++) {
        char *source = g_steal_pointer(&g_ptr_array_index(restore, i));
        if (source) {
            GtkWidget *card = g_ptr_array_index(self->rows, change_index(change, i));
            g_object_set_data_full(G_OBJECT(card), "output-source", source, g_free);
            ioc_editor_status(card, "");
        }
    }
    return TRUE;
}

static Change *change_new(IocWindow *self, guint first, guint remove, IocCells *incoming)
{
    Change *change = g_new0(Change, 1);
    change->before = selection(self);
    change->first = first;
    change->live = remove;
    change->indices = remove ? change->before.indices : NULL;
    change->swap = incoming;
    return change;
}

static void replace(IocWindow *self, Change *change, gboolean edit)
{
    if (!exchange(self, change, edit)) {
        change_free(change);
        return;
    }
    guint count = ioc_notebook_count(self->book);
    guint start = count ? MIN(change->first, count - 1) : 0;
    change->after = range_selection(start, change->live ? change->live : MIN(count, 1u));
    record(self, change);
}

static void replay(IocWindow *self, gboolean redo)
{
    GQueue *stack = redo ? &self->structure->redo : &self->structure->undo;
    if (!can_replay(self, stack))
        return;
    Change *change = g_queue_peek_head(stack);
    if (change->slide) {
        IocCell *cell = ioc_notebook_cell(self->book, change->first);
        g_autoptr(GError) error = NULL;
        if (!ioc_cell_swap_slide_type(cell, change->slide, &error)) {
            ioc_window_error(self, "Cannot Change Presentation Role", error->message);
            return;
        }
    } else if (change->from != change->to) {
        if (!reorder(self, redo ? change->from : change->to, redo ? change->to : change->from))
            return;
    } else if (!exchange(self, change, redo && change->edit_on_redo)) {
        return;
    }
    g_queue_pop_head(stack);
    applied(self, change, !redo);
}

typedef struct {
    IocNotebook *book;
    guint64 revision;
    Change *pending;
    GPtrArray *targets;
} Confirmation;

static void confirmation_free(gpointer data)
{
    Confirmation *confirm = data;
    g_clear_pointer(&confirm->pending, change_free);
    g_clear_pointer(&confirm->targets, g_ptr_array_unref);
    g_free(confirm);
}

static void response(AdwAlertDialog *alert, const char *id, IocWindow *self)
{
    Confirmation *confirm = g_object_get_data(G_OBJECT(alert), "change");
    if (g_str_equal(id, "cancel") || self->closing || self->busy || self->reading || self->book != confirm->book)
        return;
    /* A delayed paste can land during confirmation. Delete detaches the
     * actual, latest cells into undo; transforms would apply stale copies. */
    Change *change = confirm->pending;
    gboolean current = confirm->revision == ioc_notebook_revision(self->book);
    if (confirm->targets) {
        current = available(self, change);
        for (guint i = 0; current && i < change->live; i++) {
            guint index = change_index(change, i);
            current = g_ptr_array_index(confirm->targets, i) == g_ptr_array_index(self->rows, index) &&
                      ioc_cell_deletable(ioc_notebook_cell(self->book, index));
        }
    } else if (change) {
        current = current && available(self, change);
    } else {
        GQueue *stack = g_str_equal(id, "redo") ? &self->structure->redo : &self->structure->undo;
        current = current && can_replay(self, stack);
    }
    if (!current) {
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new("Notebook changed. Try the operation again."));
        return;
    }
    if (change)
        replace(self, g_steal_pointer(&confirm->pending), TRUE);
    else
        replay(self, g_str_equal(id, "redo"));
}

static void ask(IocWindow *self, Change *pending, const char *id,
                const char *title, const char *body, const char *button)
{
    Confirmation *confirm = g_new0(Confirmation, 1);
    *confirm = (Confirmation){self->book, ioc_notebook_revision(self->book), pending, NULL};
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_alert_dialog_new(title, body));
    g_object_set_data_full(G_OBJECT(alert), "change", confirm, confirmation_free);
    if (g_str_equal(id, "delete")) {
        confirm->targets = g_ptr_array_new_with_free_func(g_object_unref);
        for (guint i = 0; i < pending->live; i++) {
            GtkWidget *card = g_ptr_array_index(self->rows, change_index(pending, i));
            g_ptr_array_add(confirm->targets, g_object_ref(card));
        }
    }
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", id, button, NULL);
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, "cancel");
    adw_alert_dialog_set_response_appearance(alert, id, ADW_RESPONSE_DESTRUCTIVE);
    g_signal_connect_object(alert, "response", G_CALLBACK(response), self, 0);
    adw_dialog_present(ADW_DIALOG(alert), GTK_WIDGET(self));
}

static gboolean can_change(IocWindow *self)
{
    return self->structure && self->book && !self->reading && !self->busy && !self->picker && !self->closing &&
           !adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self));
}

static void slide_role(GSimpleAction *action, GVariant *state, gpointer data)
{
    IocWindow *self = data;
    if (!g_action_get_enabled(G_ACTION(action)) || !can_change(self) || !single_cell(self))
        return;
    guint index = self->selected;
    const char *role = g_variant_get_string(state, NULL);
    /* The file accepts an empty reset spelling, but action targets use '-' only. */
    if (!*role || !role_input(self, index) || ioc_execution_pending(self, g_ptr_array_index(self->rows, index)))
        return;
    IocSlideEdit *edit = NULL;
    if (!ioc_cell_set_slide_type(ioc_notebook_cell(self->book, index), role, &edit, NULL) || !edit)
        return;
    Change *change = g_new0(Change, 1);
    change->first = index;
    change->live = 1;
    change->slide = edit;
    record(self, change);
}

static void history(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    if (!can_change(self))
        return;
    gboolean redo = g_str_equal(g_action_get_name(G_ACTION(action)), "redo-cells");
    GQueue *stack = redo ? &self->structure->redo : &self->structure->undo;
    if (!can_replay(self, stack))
        return;
    Change *change = g_queue_peek_head(stack);
    for (guint i = 0; !change->slide && i < change->live; i++) {
        if (!ioc_cells_keeps(change->swap, i) &&
            ioc_cell_revision(ioc_notebook_cell(self->book, change_index(change, i))) > change->revision) {
            ask(self, NULL, redo ? "redo" : "undo",
                redo ? "Redo Cell Operation?" : "Undo Cell Operation?",
                "This will remove newer edits or results from the notebook. They will only be kept in cell history.",
                redo ? "_Redo" : "_Undo");
            return;
        }
    }
    replay(self, redo);
}

static void transform(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    IocWindow *self = data;
    const char *name = g_action_get_name(G_ACTION(action));
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    guint n = gtk_bitset_get_size(self->selection);
    if (g_str_equal(name, "delete")) {
        g_autofree char *title = n == 1 ? g_strdup("Delete Cell?") : g_strdup_printf("Delete %u Cells?", n);
        ask(self, change_new(self, first, n, NULL), "delete", title, "This also removes their saved outputs.", "_Delete");
        return;
    }
    if (n != end - first)
        return;
    const char *op = parameter ? g_variant_get_string(parameter, NULL) : name;
    if (parameter && !g_str_equal(op, "code") && !g_str_equal(op, "markdown") && !g_str_equal(op, "raw"))
        return;
    gboolean changes = FALSE, discard = FALSE;
    for (guint i = first; i < end; i++) {
        IocCell *cell = ioc_notebook_cell(self->book, i);
        if (g_str_equal(ioc_cell_kind(cell), op))
            continue;
        changes = TRUE;
        guint64 count;
        if (ioc_cell_output_count(cell) || ioc_cell_execution_count(cell, &count))
            discard = TRUE;
    }
    if (!changes)
        return;
    gsize offset = 0;
    if (g_str_equal(op, "split")) {
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(self, first)));
        GtkTextIter iter;
        gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
        const char *source = ioc_cell_source(ioc_notebook_cell(self->book, first))->str;
        offset = g_utf8_offset_to_pointer(source, gtk_text_iter_get_offset(&iter)) - source;
    }
    g_autoptr(GError) error = NULL;
    IocCells *incoming = ioc_cells_transform(self->book, first, n, op, offset, &error);
    if (!incoming) {
        ioc_window_error(self, "Cannot Change Cells", error->message);
        return;
    }
    Change *change = change_new(self, first, n, incoming);

    if (discard)
        ask(self, change, "transform", "Clear Results and Change Cells?",
            "Outputs and execution counts of the changed code cells will be removed.", "_Clear and Change");
    else
        replace(self, change, TRUE);
}

static gboolean offer_cells(IocWindow *self, const Selection *selected, char *json)
{
    /* Other applications get plain source, not a notebook with possibly
     * sensitive outputs. Only a local provider carries our complete records. */
    g_autoptr(GString) source = g_string_new(NULL);
    for (guint i = 0; i < selected->n; i++) {
        guint index = selected->indices ? selected->indices[i] : selected->first + i;
        const GString *part = ioc_cell_source(ioc_notebook_cell(self->book, index));
        if (i)
            g_string_append_c(source, '\n');
        if (part)
            g_string_append_len(source, part->str, part->len);
    }
    g_autoptr(GdkContentProvider) provider = gdk_content_provider_new_typed(G_TYPE_STRING, source->str);
    g_object_set_data_full(G_OBJECT(provider), "iocaste-cells", json, g_free);
    return gdk_clipboard_set_content(self->structure->clipboard, provider);
}

static void clipboard(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    const char *name = g_action_get_name(G_ACTION(action));
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    gboolean cut = g_str_equal(name, "cut-cells");
    guint remove = cut ? gtk_bitset_get_size(self->selection) : 0;
    g_autoptr(Change) change = change_new(self, cut ? first : end, remove, NULL);
    g_autoptr(GError) error = NULL;
    g_autofree char *copy = NULL;
    if (!g_str_equal(name, "paste-cells")) {
        const Selection *selected = &change->before;
        copy = selected->indices ? ioc_notebook_copy_indices(self->book, selected->indices, selected->n, &error)
                                 : ioc_notebook_copy_cells(self->book, first, selected->n, &error);
        if (!copy) {
            ioc_window_error(self, "Cannot Copy Cells", error->message);
            return;
        }
        if (!g_str_equal(name, "duplicate")) {
            /* Clipboard ownership changes synchronously notify other listeners. */
            IocNotebook *book = self->book;
            guint64 revision = ioc_notebook_revision(book);
            if (!offer_cells(self, selected, g_steal_pointer(&copy)))
                ioc_window_error(self, "Cannot Copy Cells", "The clipboard is unavailable.");
            else if (cut && self->book == book && revision == ioc_notebook_revision(book) && available(self, change))
                replace(self, g_steal_pointer(&change), FALSE);
            return;
        }
    }
    const char *json = copy ? copy : clipboard_cells(self);
    if (!json)
        return;
    change->swap = ioc_cells_paste(self->book, json, &error);
    if (!change->swap)
        ioc_window_error(self, "Cannot Paste Cells", error->message);
    else
        replace(self, g_steal_pointer(&change), FALSE);
}

static void clipboard_changed(GdkClipboard *clipboard, IocWindow *self)
{
    (void)clipboard;
    if (self->structure && self->book)
        ioc_window_enable(self, "paste-cells", can_change(self) && clipboard_cells(self));
}

void ioc_structure_setup(IocWindow *self)
{
    const GActionEntry actions[] = {
        { .name = "insert", .activate = insert_cell, .parameter_type = "s" },
        { .name = "insert-above", .activate = insert_cell, .parameter_type = "s" },
        { .name = "previous", .activate = navigate }, { .name = "next", .activate = navigate },
        { .name = "extend-up", .activate = navigate }, { .name = "extend-down", .activate = navigate },
        { .name = "select-cells", .activate = navigate },
        { .name = "move-up", .activate = move }, { .name = "move-down", .activate = move },
        { .name = "undo-cells", .activate = history }, { .name = "redo-cells", .activate = history },
        { .name = "copy-cells", .activate = clipboard }, { .name = "cut-cells", .activate = clipboard },
        { .name = "paste-cells", .activate = clipboard }, { .name = "duplicate", .activate = clipboard },
        { .name = "delete", .activate = transform }, { .name = "split", .activate = transform },
        { .name = "merge", .activate = transform },
        { .name = "convert", .activate = transform, .parameter_type = "s" },
        { .name = "slide-role", .parameter_type = "s", .state = "'-'", .change_state = slide_role },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    self->structure = g_new0(IocStructure, 1);
    self->structure->clipboard = gtk_widget_get_clipboard(GTK_WIDGET(self));
    g_signal_connect_object(self->structure->clipboard, "changed", G_CALLBACK(clipboard_changed), self, 0);
}
