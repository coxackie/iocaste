#include "window.h"
#include "displays.h"
#include "interaction.h"
#include "navigation.h"
#include "outline.h"
#include "results.h"
#include "widgets.h"

#include <string.h>

/* A card and its cell move together, and cannot be deleted while pending.
 * Only the active request owns a window reference, through its completion. */
typedef struct {
    IocCell *cell;
    GtkWidget *card;
    char *code;
    guint64 batch;
    IocWindow *window;
    IocOutput *output;
    GCancellable *interrupt;
    CylleneInput *prompt;
    char *exit_message;
    gboolean failed;
    gint64 started_us;
    guint redraw, timer;
} Run;

struct IocExecution {
    GPtrArray *specs;
    GHashTable *titles;  /* Spec → plain label, before GTK mnemonic escaping. */
    const CylleneSpec *shown_spec;
    GMenu *choices;
    GtkLabel *label;
    GtkWidget *kernel_spinner, *cell_spinner;
    gboolean runnable;
    CylleneSession *session;
    IocDisplays *displays;
    GCancellable *starting;
    gboolean restart;
    GQueue after_restart;  /* Confirmed snapshots, not queued on the old session. */
    GQueue queue;
    guint64 batch;
    guint64 last_selection;
    guint selection_size;
    Run *active;
    GtkWidget *last_failed;  /* Weak; a restored cell has a new card. */
    AdwToast *failure_toast;  /* Weak; only the latest notice can jump. */
    guint failure_index, skipped;
    const char *base_status;  /* Static text, without elapsed time or queue length. */
};

static const char kernel_hint[] = "Kernel Controls · Shut down before changing kernels";

static void start(IocWindow *self);
static void dispatch(IocWindow *self);
static void enqueue_batch(IocExecution *exec, GQueue *snapshots);

static void run_free(gpointer data)
{
    Run *run = data;
    g_clear_handle_id(&run->redraw, g_source_remove);
    g_clear_handle_id(&run->timer, g_source_remove);
    g_clear_object(&run->interrupt);
    g_clear_pointer(&run->prompt, cyllene_input_unref);
    g_free(run->exit_message);
    ioc_output_free(run->output);
    g_free(run->code);
    g_clear_object(&run->window);
    g_free(run);
}

void ioc_execution_free(IocExecution *exec)
{
    g_clear_weak_pointer(&exec->last_failed);
    g_clear_weak_pointer(&exec->failure_toast);
    g_queue_clear_full(&exec->queue, run_free);
    g_queue_clear_full(&exec->after_restart, run_free);
    ioc_displays_free(exec->displays);
    g_clear_object(&exec->session);
    g_clear_object(&exec->starting);
    g_clear_object(&exec->choices);
    g_clear_object(&exec->cell_spinner);
    g_clear_pointer(&exec->titles, g_hash_table_unref);
    g_clear_pointer(&exec->specs, g_ptr_array_unref);
    g_free(exec);
}

static const CylleneSpec *lookup(IocExecution *exec, const char *id)
{
    if (exec->specs && id) {
        for (guint i = 0; i < exec->specs->len; i++) {
            const CylleneSpec *spec = g_ptr_array_index(exec->specs, i);
            if (g_str_equal(cyllene_spec_id(spec), id))
                return spec;
        }
    }
    return NULL;
}

typedef enum { CELL_IDLE, CELL_QUEUED, CELL_RUNNING, CELL_FAILED } Activity;

typedef struct {
    GtkOverlay *slot;
    GtkWidget *button, *mark;
    Activity activity;
    Activity result;  /* Queuing a retry only masks the last completed state. */
    guint64 selection;  /* Run Selected membership follows the live card, never its index or saved ID. */
    gboolean reading;
} Indicator;

static void run_clicked(GtkWidget *button, GtkWidget *card)
{
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
    guint index;
    if (!self || !self->execution || !self->execution->runnable || self->reading ||
        !gtk_widget_is_visible(button) || !gtk_widget_is_sensitive(button) ||
        !g_ptr_array_find(self->rows, card, &index))
        return;
    /* win.run describes the current editor, not necessarily the hovered card. */
    ioc_editor_focus(self, index);
    if (self->selected == index && g_action_group_get_action_enabled(G_ACTION_GROUP(self), "run"))
        gtk_widget_activate_action(GTK_WIDGET(self), "win.run", NULL);
}

static void update_indicator(GtkWidget *card, GParamSpec *property, Indicator *indicator)
{
    (void)property;
    gboolean failed = indicator->activity == CELL_FAILED;
    gboolean show = !indicator->reading && (indicator->activity == CELL_IDLE || failed) &&
                    (gtk_widget_has_css_class(card, "selected") || gtk_widget_has_css_class(card, "cell-hover"));
    if (show && !indicator->button) {
        GtkWidget *button = indicator->button = gtk_button_new_from_icon_name("media-playback-start-symbolic");
        gtk_widget_add_css_class(button, "flat");
        gtk_widget_add_css_class(button, "cell-run");
        gtk_widget_set_focus_on_click(button, FALSE);
        g_signal_connect_object(button, "clicked", G_CALLBACK(run_clicked), card, 0);
        gtk_overlay_set_child(indicator->slot, button);
    }
    if (show) {
        IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
        gtk_widget_set_sensitive(indicator->button, self && self->execution && self->execution->runnable);
        gtk_widget_set_tooltip_text(indicator->button, failed ? "Run Cell Again (Ctrl+Enter) · Last run failed" :
                                                               "Run Cell (Ctrl+Enter)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(indicator->button), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       failed ? "Run Cell Again · Last run failed" : "Run Cell", -1);
    }
    if (indicator->button)
        gtk_widget_set_visible(indicator->button, show);
}

void ioc_execution_add_indicator(GtkWidget *card, GtkWidget *row)
{
    if (!g_object_get_data(G_OBJECT(card), "prompt") || !GTK_IS_TEXT_VIEW(g_object_get_data(G_OBJECT(card), "input")))
        return;
    Indicator *indicator = g_new0(Indicator, 1);
    GtkWidget *slot = gtk_overlay_new();
    indicator->slot = GTK_OVERLAY(slot);
    /* Reserve the button including its margins, even before the first hover. */
    gtk_widget_set_size_request(slot, 28, 28);
    gtk_widget_set_valign(slot, GTK_ALIGN_START);
    gtk_box_prepend(GTK_BOX(row), slot);
    g_object_set_data_full(G_OBJECT(card), "cell-indicator", indicator, g_free);
    g_signal_connect(card, "notify::css-classes", G_CALLBACK(update_indicator), indicator);
    update_indicator(card, NULL, indicator);
}

void ioc_execution_indicator_reading(GtkWidget *card, gboolean reading)
{
    Indicator *indicator = g_object_get_data(G_OBJECT(card), "cell-indicator");
    if (indicator) {
        indicator->reading = reading;
        update_indicator(card, NULL, indicator);
    }
}

static void activity(IocExecution *exec, GtkWidget *card, Activity state)
{
    Indicator *indicator = g_object_get_data(G_OBJECT(card), "cell-indicator");
    if (!indicator || indicator->activity == state)
        return;
    if (indicator->mark) {
        gtk_overlay_remove_overlay(indicator->slot, indicator->mark);
        indicator->mark = NULL;
    }
    if (indicator->activity == CELL_FAILED || state == CELL_FAILED)
        ioc_outline_failure_changed(IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW)));
    indicator->activity = state;
    const char *tip = NULL;
    if (state != CELL_IDLE) {
        GtkWidget *mark;
        if (state == CELL_RUNNING) {
            /* There is at most one active Run per window. */
            if (!exec->cell_spinner)
                exec->cell_spinner = g_object_ref_sink(adw_spinner_new());
            mark = exec->cell_spinner;
            tip = "Execution in progress";
        } else if (state == CELL_QUEUED) {
            mark = gtk_image_new_from_icon_name("preferences-system-time-symbolic");
            tip = "Queued";
        } else {
            mark = gtk_image_new_from_icon_name("dialog-error-symbolic");
            gtk_widget_add_css_class(mark, "error");
            gtk_image_set_pixel_size(GTK_IMAGE(mark), 12);
            tip = "Last run failed";
        }
        gboolean badge = state == CELL_FAILED;
        gtk_widget_set_halign(mark, badge ? GTK_ALIGN_END : GTK_ALIGN_CENTER);
        gtk_widget_set_valign(mark, badge ? GTK_ALIGN_START : GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(mark, badge ? 0 : 4);
        gtk_widget_set_margin_top(mark, badge ? 0 : 4);
        gtk_widget_set_can_target(mark, FALSE);
        gtk_accessible_update_property(GTK_ACCESSIBLE(mark), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
        gtk_overlay_add_overlay(indicator->slot, mark);
        indicator->mark = mark;
    }
    gtk_widget_set_tooltip_text(GTK_WIDGET(indicator->slot), tip);
    update_indicator(card, NULL, indicator);
}

gboolean ioc_execution_failed(GtkWidget *card)
{
    Indicator *indicator = g_object_get_data(G_OBJECT(card), "cell-indicator");
    return indicator && indicator->activity == CELL_FAILED;
}

static void forget_failure(IocExecution *exec)
{
    g_clear_weak_pointer(&exec->last_failed);
    if (exec->failure_toast) {
        adw_toast_dismiss(exec->failure_toast);
        g_clear_weak_pointer(&exec->failure_toast);
    }
}

static void forget_progress(IocExecution *exec, GtkWidget *card)
{
    Indicator *indicator = g_object_get_data(G_OBJECT(card), "cell-indicator");
    if (indicator)
        indicator->result = CELL_IDLE;
    if (exec->last_failed == card)
        forget_failure(exec);
    GtkWidget *label = g_object_steal_data(G_OBJECT(card), "elapsed");
    if (label)
        gtk_box_remove(GTK_BOX(gtk_widget_get_parent(label)), label);
}

void ioc_execution_forget(IocWindow *self, GtkWidget *card)
{
    if (self->execution) {
        forget_progress(self->execution, card);
        g_object_set_data(G_OBJECT(card), "run-skipped", NULL);
        activity(self->execution, card, CELL_IDLE);
        ioc_displays_forget(self->execution->displays, G_OBJECT(card));
    }
}

static GtkWidget *running_card(IocExecution *exec)
{
    Run *run = exec->active ? exec->active : g_queue_peek_head(&exec->queue);
    return run ? run->card : NULL;
}

static void navigate(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    IocExecution *exec = self->execution;
    if (!exec || self->phase == IOC_STOPPING)
        return;
    const char *name = g_action_get_name(G_ACTION(action));
    gboolean failed = g_str_equal(name, "go-failed");
    GtkWidget *card = failed ? exec->last_failed : running_card(exec);
    guint index;
    if (!card || !g_ptr_array_find(self->rows, card, &index) || (failed && !ioc_execution_failed(card)))
        return;
    if (failed && g_object_get_data(G_OBJECT(card), "show-outputs"))
        ioc_editor_show_outputs(self, index);
    else
        ioc_editor_jump(self, index);
}

static void jump_to_failure(AdwToast *toast, IocWindow *self)
{
    /* A superseded toast can still be animating out. Don't redirect its
     * click to a newer failure, even on the same card. */
    if (self->execution && self->execution->failure_toast == toast)
        g_action_group_activate_action(G_ACTION_GROUP(self), "go-failed", NULL);
}

static void show_failure(IocWindow *self)
{
    IocExecution *exec = self->execution;
    /* While the notice is visible follow structural edits, not old indices. */
    if (exec->failure_toast && exec->failure_index < self->rows->len &&
        g_ptr_array_index(self->rows, exec->failure_index) == exec->last_failed)
        return;
    if (!exec->last_failed || !g_ptr_array_find(self->rows, exec->last_failed, &exec->failure_index)) {
        forget_failure(exec);
        return;
    }
    g_autofree char *title = g_strdup_printf("Failed at %u · %u skipped", exec->failure_index + 1, exec->skipped);
    if (exec->failure_toast) {
        adw_toast_set_title(exec->failure_toast, title);
        return;
    }
    AdwToast *toast = adw_toast_new(title);
    g_set_weak_pointer(&exec->failure_toast, toast);
    adw_toast_set_priority(toast, ADW_TOAST_PRIORITY_HIGH);
    adw_toast_set_button_label(toast, "Go to Cell");
    g_signal_connect_object(toast, "button-clicked", G_CALLBACK(jump_to_failure), self, 0);
    adw_toast_overlay_add_toast(self->overlay, toast);
}

static gboolean contains_card(const GQueue *runs, GtkWidget *card)
{
    for (GList *p = runs->head; p; p = p->next) {
        Run *run = p->data;
        if (run->card == card)
            return TRUE;
    }
    return FALSE;
}

gboolean ioc_execution_pending(IocWindow *self, GtkWidget *card)
{
    IocExecution *exec = self->execution;
    return (exec->active && exec->active->card == card) || contains_card(&exec->queue, card) ||
           contains_card(&exec->after_restart, card);
}

CylleneSession *ioc_execution_idle_session(IocWindow *self)
{
    IocExecution *exec = self->execution;
    return exec && self->phase == IOC_IDLE && !exec->queue.length ? exec->session : NULL;
}

static gboolean can_clear_all(IocWindow *self)
{
    return !self->busy && !self->build_source && self->rows->len &&
           (self->phase == IOC_OFF || self->phase == IOC_IDLE);
}

static gboolean can_clear_selected(IocWindow *self)
{
    GtkBitsetIter iter;
    guint i;
    gboolean code = FALSE;
    for (gboolean valid = gtk_bitset_iter_init_first(&iter, self->selection, &i); valid;
         valid = gtk_bitset_iter_next(&iter, &i)) {
        if (i >= self->rows->len)
            return FALSE;
        if (!g_str_equal(ioc_cell_kind(ioc_notebook_cell(self->book, i)), "code"))
            continue;
        if (ioc_execution_pending(self, g_ptr_array_index(self->rows, i)))
            return FALSE;
        code = TRUE;
    }
    return code;
}

static gboolean can_run(IocWindow *self, const CylleneSpec *spec)
{
    return spec && !self->reading && self->phase != IOC_STOPPING && self->phase != IOC_INTERRUPTING &&
           !self->execution->after_restart.length;
}

static gboolean ranges_ready(IocWindow *self)
{
    return !self->build_source && self->rows->len && self->rows->len == ioc_notebook_count(self->book);
}

static gboolean can_restart_run(IocWindow *self)
{
    return self->execution && self->execution->session && !self->reading && !self->busy && !self->picker &&
           !self->closing && ranges_ready(self) &&
           (self->phase == IOC_IDLE || self->phase == IOC_BUSY || self->phase == IOC_SYNC) &&
           lookup(self->execution, ioc_notebook_kernel(self->book));
}

static IocCell *runnable_cell(IocWindow *self, guint i, gboolean single)
{
    IocCell *cell = ioc_notebook_cell(self->book, i);
    if (!g_str_equal(ioc_cell_kind(cell), "code") || !GTK_IS_TEXT_VIEW(ioc_editor_input(self, i)))
        return NULL;
    const GString *source = ioc_cell_source(cell);
    return single || strspn(source->str, " \t\n\r\f\v") != source->len ? cell : NULL;
}

static gboolean has_runnable_selection(IocWindow *self)
{
    if (gtk_bitset_get_maximum(self->selection) >= self->rows->len)
        return FALSE;
    /* Edits refresh actions synchronously. Visit only members, not the gaps. */
    GtkBitsetIter iter;
    guint i;
    for (gboolean valid = gtk_bitset_iter_init_first(&iter, self->selection, &i); valid;
         valid = gtk_bitset_iter_next(&iter, &i))
        if (runnable_cell(self, i, FALSE))
            return TRUE;
    return FALSE;
}

guint ioc_execution_runnable_count(IocWindow *self, guint first, guint end)
{
    if (first >= end || end > self->rows->len)
        return 0;
    guint count = 0;
    for (guint i = first; i < end; i++)
        if (runnable_cell(self, i, FALSE))
            count++;
    return count;
}

/* A new document or restored cell has fresh cards. Never retain old editors,
 * and never shrink a repeat to the surviving or still nonblank members. */
static gboolean last_selection(IocWindow *self, GtkBitset *members)
{
    IocExecution *exec = self->execution;
    if (!exec->selection_size)
        return FALSE;
    guint found = 0;
    for (guint i = 0; i < self->rows->len; i++) {
        Indicator *indicator = g_object_get_data(g_ptr_array_index(self->rows, i), "cell-indicator");
        if (!indicator || indicator->selection != exec->last_selection)
            continue;
        if (!runnable_cell(self, i, FALSE))
            return FALSE;
        if (members)
            gtk_bitset_add(members, i);
        if (++found == exec->selection_size)
            return TRUE;
    }
    exec->selection_size = 0;
    return FALSE;
}

static void update_subtitle(IocWindow *self)
{
    IocExecution *exec = self->execution;
    GtkLabel *elapsed = exec->active && self->phase != IOC_STOPPING ?
                        g_object_get_data(G_OBJECT(exec->active->card), "elapsed") : NULL;
    g_autofree char *timed = elapsed ? g_strdup_printf("%s · %s", exec->base_status, gtk_label_get_text(elapsed)) : NULL;
    const char *status = timed ? timed : exec->base_status;
    g_autofree char *queued = exec->queue.length ? g_strdup_printf("%s · %u queued", status, exec->queue.length) : NULL;
    adw_window_title_set_subtitle(self->title, queued ? queued : status);
}

void ioc_execution_update(IocWindow *self, gboolean ready)
{
    IocExecution *exec = self->execution;
    const char *id = ioc_notebook_kernel(self->book);
    const CylleneSpec *spec = lookup(exec, id);
    gboolean offline = self->phase == IOC_OFF;
    gboolean stopping = self->phase == IOC_STOPPING;
    gboolean manage = ready;
    ready = ready && !self->reading;
    gboolean runnable = manage && can_run(self, spec);
    gboolean selected = ready && self->selected < self->rows->len;
    GtkWidget *card = selected ? g_ptr_array_index(self->rows, self->selected) : NULL;
    IocCell *cell = selected ? ioc_notebook_cell(self->book, self->selected) : NULL;
    gboolean code = cell && g_str_equal(ioc_cell_kind(cell), "code");
    GtkWidget *view = selected ? ioc_editor_input(self, self->selected) : NULL;
    gboolean input = GTK_IS_TEXT_VIEW(view);
    gboolean run = runnable && code && input;
    gboolean markdown = input && g_str_equal(ioc_cell_kind(cell), "markdown");
    gboolean raw = input && g_str_equal(ioc_cell_kind(cell), "raw");
    gboolean ranges = runnable && ranges_ready(self);
    gboolean restart_run = ready && can_restart_run(self);
    gboolean updating = ioc_widgets_busy(self->widgets);
    if (exec->runnable != runnable) {
        exec->runnable = runnable;
        for (guint i = 0; i < self->rows->len; i++) {
            Indicator *indicator = g_object_get_data(g_ptr_array_index(self->rows, i), "cell-indicator");
            if (indicator && indicator->button)
                gtk_widget_set_sensitive(indicator->button, runnable);
        }
    }
    ioc_widgets_enable(self->widgets, ready && ioc_execution_idle_session(self));
    ioc_assist_update(self, run && !g_object_get_data(G_OBJECT(card), "show-source") &&
                      gtk_text_view_get_editable(GTK_TEXT_VIEW(view)) &&
                      ioc_execution_idle_session(self) && !updating);
    if (exec->failure_toast)
        show_failure(self);
    ioc_window_enable(self, "go-running", manage && !stopping && running_card(exec));
    ioc_window_enable(self, "go-failed", manage && !stopping && exec->last_failed &&
                      !ioc_execution_pending(self, exec->last_failed));
    ioc_window_enable(self, "clear", code && !ioc_execution_pending(self, card));
    ioc_window_enable(self, "clear-selected", selected && !self->build_source && can_clear_selected(self));
    ioc_window_enable(self, "clear-all", ready && can_clear_all(self));
    ioc_window_enable(self, "kernel", ready && offline && exec->specs);
    ioc_window_enable(self, "start", offline && runnable);
    ioc_window_enable(self, "run", run || markdown);
    ioc_window_enable(self, "run-next", run || (selected && !code));
    ioc_window_enable(self, "run-insert", (run || markdown || raw) &&
                      g_action_group_get_action_enabled(G_ACTION_GROUP(self), "insert"));
    ioc_window_enable(self, "repeat-selected", ranges && last_selection(self, NULL));
    ioc_window_enable(self, "run-all", ranges);
    ioc_window_enable(self, "restart-run-all", restart_run);
    ioc_window_enable(self, "restart-run-through", restart_run && selected);
    ioc_window_enable(self, "run-selected", ranges && selected && has_runnable_selection(self));
    ioc_window_enable(self, "run-above", ranges && selected && self->selected > 0);
    ioc_window_enable(self, "run-below", ranges && selected);
    ioc_window_enable(self, "run-section", ranges && selected && ioc_outline_section(self, self->selected, NULL, NULL));
    gboolean can_interrupt = manage || (self->busy && !self->closing);
    ioc_window_enable(self, "interrupt", can_interrupt && (self->phase == IOC_BUSY || self->phase == IOC_STARTING ||
                      self->phase == IOC_SYNC || exec->after_restart.length || updating));
    ioc_window_enable(self, "restart", ready && !offline && !stopping);
    ioc_window_enable(self, "shutdown", manage && !offline && !stopping);

    GAction *kernel = g_action_map_lookup_action(G_ACTION_MAP(self), "kernel");
    g_simple_action_set_state(G_SIMPLE_ACTION(kernel), g_variant_new_string(id ? id : ""));
    const char *title = spec ? g_hash_table_lookup(exec->titles, spec) : id;
    if (!title)
        title = "Select Kernel";
    if (spec != exec->shown_spec || g_strcmp0(gtk_label_get_text(exec->label), title)) {
        exec->shown_spec = spec;
        gtk_label_set_text(exec->label, title);
        g_autofree char *tip = spec ? g_strdup_printf("%s · %s\n%s", cyllene_spec_display_name(spec), id, kernel_hint) :
                               id ? g_strdup_printf("%s\n%s", id, kernel_hint) : NULL;
        gtk_widget_set_tooltip_text(self->kernel_button, tip ? tip : kernel_hint);
    }
    gtk_widget_set_visible(exec->kernel_spinner, self->phase == IOC_STARTING || (stopping && exec->restart));
    static const char *const phases[] = {
        [IOC_OFF] = "Offline", [IOC_STARTING] = "Starting…", [IOC_IDLE] = "Idle",
        [IOC_BUSY] = "Busy", [IOC_INTERRUPTING] = "Interrupting…", [IOC_STOPPING] = "Stopping…",
        [IOC_SYNC] = "Syncing output…",
    };
    const char *status = updating ? "Updating output…" : phases[self->phase];
    if (!exec->specs)
        status = "Finding kernels…";
    else if (!exec->specs->len)
        status = "No kernels found";
    else if (id && !spec)
        status = "Kernel unavailable";
    exec->base_status = status;
    update_subtitle(self);
}

static void count_name(GHashTable *counts, const char *name)
{
    guint count = GPOINTER_TO_UINT(g_hash_table_lookup(counts, name));
    g_hash_table_insert(counts, g_strdup(name), GUINT_TO_POINTER(count + 1));
}

static void discovered(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    GWeakRef *ref = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(ref);
    g_weak_ref_clear(ref);
    g_free(ref);
    g_autoptr(GError) error = NULL;
    g_autoptr(GPtrArray) specs = cyllene_discover_finish(result, &error);
    if (!self || !self->execution)
        return;
    IocExecution *exec = self->execution;
    exec->specs = specs ? g_steal_pointer(&specs) : g_ptr_array_new();
    exec->titles = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    g_autoptr(GHashTable) full = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GHashTable) compact = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GRegex) suffix = g_regex_new("(?<=\\S) +\\([^()]+\\)\\z", 0, 0, NULL);
    for (guint i = 0; i < exec->specs->len; i++) {
        CylleneSpec *spec = g_ptr_array_index(exec->specs, i);
        const char *id = cyllene_spec_id(spec);
        if (!g_utf8_validate(id, -1, NULL))
            continue;
        const char *name = cyllene_spec_display_name(spec);
        char *title = *name ? g_regex_replace_literal(suffix, name, -1, 0, "", 0, NULL) : g_strdup(id);
        count_name(full, name);
        count_name(compact, title);
        g_hash_table_insert(exec->titles, spec, title);
    }
    for (guint i = 0; i < exec->specs->len; i++) {
        CylleneSpec *spec = g_ptr_array_index(exec->specs, i);
        const char *title = g_hash_table_lookup(exec->titles, spec);
        if (!title)
            continue;
        const char *name = cyllene_spec_display_name(spec);
        const char *id = cyllene_spec_id(spec);
        /* A short name must not collide with another entry's restored full name. */
        if (*name && (GPOINTER_TO_UINT(g_hash_table_lookup(compact, title)) > 1 ||
                      (!g_str_equal(title, name) && g_hash_table_contains(full, title)))) {
            gboolean duplicate = GPOINTER_TO_UINT(g_hash_table_lookup(full, name)) > 1;
            char *unique = duplicate && !g_str_equal(name, id) ? g_strdup_printf("%s · %s", name, id) : g_strdup(name);
            g_hash_table_replace(exec->titles, spec, unique);
            title = unique;
        }
        g_autoptr(GString) label = g_string_new(title);
        g_string_replace(label, "_", "__", 0);  /* Literal text, not GTK mnemonics. */
        g_autoptr(GMenuItem) item = g_menu_item_new(label->str, NULL);
        g_menu_item_set_action_and_target(item, "win.kernel", "s", id);
        g_menu_append_item(exec->choices, item);
    }
    ioc_window_update(self);
    if (error)
        ioc_window_error(self, "Could Not Find Kernels", error->message);
}

static void select_kernel(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    IocWindow *self = data;
    if (self->reading || self->busy || self->phase != IOC_OFF)
        return;
    const char *id = g_variant_get_string(parameter, NULL);
    const CylleneSpec *spec = lookup(self->execution, id);
    if (*id && !spec)
        return;
    g_autoptr(GError) error = NULL;
    if (!ioc_notebook_set_kernel(self->book, spec ? id : NULL,
                                 spec ? cyllene_spec_display_name(spec) : NULL,
                                 spec ? cyllene_spec_language(spec) : NULL, &error)) {
        ioc_window_error(self, "Could Not Select Kernel", error->message);
        return;
    }
    ioc_editor_highlight(self, NULL);
    ioc_window_update(self);
    ioc_editor_refocus(self);
}

static void queue_status(IocExecution *exec, Run *run, gboolean queued)
{
    /* A later snapshot of the running card must not replace its spinner. */
    if (exec->active && exec->active->card == run->card)
        return;
    GtkWidget *elapsed = g_object_get_data(G_OBJECT(run->card), "elapsed");
    if (elapsed)
        gtk_widget_set_visible(elapsed, !queued);
    Indicator *indicator = g_object_get_data(G_OBJECT(run->card), "cell-indicator");
    if (indicator)
        activity(exec, run->card, queued ? CELL_QUEUED : indicator->result);
    ioc_editor_status(run->card, queued ? "Queued" : "");
}

/* Batches are contiguous. An ordinary cell error skips only its own tail;
 * interrupt, shutdown and transport failure discard all outstanding work. */
static guint discard_queued(IocExecution *exec, GQueue *queue, guint64 batch)
{
    guint before = queue->length;
    Run *run;
    while ((run = g_queue_peek_head(queue)) && (!batch || run->batch == batch)) {
        if (batch)
            g_object_set_data(G_OBJECT(run->card), "run-skipped", GINT_TO_POINTER(TRUE));
        queue_status(exec, run, FALSE);
        run_free(g_queue_pop_head(queue));
    }
    for (GList *p = queue->head; p; p = p->next)
        queue_status(exec, p->data, TRUE);
    return before - queue->length;
}

void ioc_execution_interrupt(IocWindow *self, CylleneInput *prompt)
{
    IocExecution *exec = self->execution;
    if (!exec || self->phase != IOC_BUSY || !exec->active || (prompt && exec->active->prompt != prompt))
        return;
    self->phase = IOC_INTERRUPTING;
    discard_queued(exec, &exec->queue, 0);
    ioc_editor_status(exec->active->card, "Interrupting…");
    /* Explicit prompt dismissal already requested the recoverable interrupt. */
    if (!prompt)
        g_cancellable_cancel(exec->active->interrupt);
    ioc_window_update(self);
}

/* A separate, lazy caption keeps the prompt, its tooltips and the announced
 * status unchanged. Never force the transient cell-state row to stay open. */
static void show_elapsed(GtkWidget *card, gint64 us, gboolean live)
{
    GtkWidget *label = g_object_get_data(G_OBJECT(card), "elapsed");
    if (!label) {
        GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
        label = gtk_label_new(NULL);
        gtk_widget_add_css_class(label, "caption");
        gtk_label_set_width_chars(GTK_LABEL(label), 6);
        gtk_label_set_xalign(GTK_LABEL(label), 1);
        gtk_widget_set_valign(label, GTK_ALIGN_START);
        gtk_widget_set_margin_top(label, 9);
        gtk_widget_set_margin_end(label, 10);
        gtk_widget_set_tooltip_text(label, "Elapsed execution time");
        gtk_box_append(GTK_BOX(gtk_widget_get_parent(input)), label);
        g_object_set_data(G_OBJECT(card), "elapsed", label);
    }
    gint64 seconds = us / G_TIME_SPAN_SECOND;
    g_autofree char *text = NULL;
    if (seconds >= 60)
        text = g_strdup_printf("%" G_GINT64_FORMAT "m %02ds", seconds / 60, (int)(seconds % 60));
    else if (live)
        text = g_strdup_printf("%d s", (int)seconds);
    else if (!seconds) {
        int ms = us / G_TIME_SPAN_MILLISECOND;
        text = ms ? g_strdup_printf("%d ms", ms) : g_strdup("<1 ms");
    } else
        text = g_strdup_printf("%.1f s", us / (double)G_TIME_SPAN_SECOND);
    gtk_label_set_text(GTK_LABEL(label), text);
}

static gboolean tick(gpointer data)
{
    Run *run = data;
    IocWindow *self = run->window;
    if (!self->execution || self->execution->active != run || self->phase == IOC_STOPPING) {
        run->timer = 0;
        return G_SOURCE_REMOVE;
    }
    show_elapsed(run->card, g_get_monotonic_time() - run->started_us, TRUE);
    update_subtitle(self);
    return G_SOURCE_CONTINUE;
}

static void detach(IocWindow *self, gboolean committed)
{
    IocExecution *exec = self->execution;
    Run *run = exec->active;
    exec->active = NULL;
    g_clear_handle_id(&run->redraw, g_source_remove);
    g_clear_handle_id(&run->timer, g_source_remove);
    if (!committed) {
        forget_progress(exec, run->card);
    } else {
        g_object_set_data(G_OBJECT(run->card), "run-skipped", NULL);
        ioc_editor_result_source(run->card, run->cell, run->code);
    }
    Indicator *indicator = g_object_get_data(G_OBJECT(run->card), "cell-indicator");
    if (indicator)
        indicator->result = run->failed ? CELL_FAILED : CELL_IDLE;
    queue_status(exec, run, contains_card(&exec->queue, run->card));
    ioc_results_show(run->card, run->cell, committed ? run->output : NULL);
}

static void stopped(IocWindow *self, GError *error)
{
    IocExecution *exec = self->execution;
    gboolean restart = exec->restart;
    exec->restart = FALSE;
    forget_failure(exec);
    if (error || self->closing || !restart)
        discard_queued(exec, &exec->after_restart, 0);
    g_clear_pointer(&exec->displays, ioc_displays_free);
    g_clear_pointer(&self->widgets, ioc_widgets_free);
    g_clear_object(&exec->session);
    self->phase = IOC_OFF;
    if (error) {
        self->closing = IOC_NO_CLOSE;
        ioc_window_error(self, "Could Not Shut Down Kernel Cleanly", error->message);
    } else if (self->closing) {
        ioc_window_finish_close(self);
        return;
    } else if (restart) {
        start(self);
        return;
    }
    ioc_window_update(self);
}

static void shutdown_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(IocWindow) self = data;
    g_autoptr(GError) error = NULL;
    cyllene_session_shutdown_finish(CYLLENE_SESSION(source), result, &error);
    stopped(self, error);
}

static void begin_stop(IocWindow *self, gboolean restart)
{
    IocExecution *exec = self->execution;
    exec->restart = restart;
    if (self->phase != IOC_STOPPING) {
        self->phase = IOC_STOPPING;
        g_clear_pointer(&exec->displays, ioc_displays_free);
        g_clear_pointer(&self->widgets, ioc_widgets_free);
        discard_queued(exec, &exec->queue, 0);
        if (exec->active)
            detach(self, FALSE);
        for (GList *p = exec->after_restart.head; p; p = p->next)
            queue_status(exec, p->data, TRUE);
        if (exec->starting)
            g_cancellable_cancel(exec->starting);
        else
            cyllene_session_shutdown_async(exec->session, shutdown_done, g_object_ref(self));
    }
    ioc_window_update(self);
}

void ioc_execution_stop(IocWindow *self, gboolean restart)
{
    /* Shutdown, close, interrupt and plain restart supersede a confirmed run,
     * including while the old child is still being reaped. */
    discard_queued(self->execution, &self->execution->after_restart, 0);
    begin_stop(self, restart);
}

static void finish_exit(IocWindow *self, const char *message)
{
    gboolean notify = !self->closing;
    stopped(self, NULL);
    if (notify)
        ioc_window_error(self, "Kernel Exited Unexpectedly", message);
}

static void kernel_exited(CylleneSession *session, const GError *error, gpointer data)
{
    IocWindow *self = data;
    IocExecution *exec = self->execution;
    if (!exec || exec->session != session)
        return;

    const char *hint = "Run a cell to start a new kernel.";
    g_autofree char *message = error ? g_strconcat(error->message, "\n\n", hint, NULL) : g_strdup(hint);
    if (self->phase == IOC_IDLE || self->phase == IOC_SYNC) {
        discard_queued(exec, &exec->queue, 0);
        finish_exit(self, message);
    } else if ((self->phase == IOC_BUSY || self->phase == IOC_INTERRUPTING) && exec->active) {
        /* The child is gone, but a completed result or a rejected Run may
         * still be in flight. Let executed() settle it without another shutdown. */
        g_clear_pointer(&exec->displays, ioc_displays_free);
        exec->active->exit_message = g_steal_pointer(&message);
        self->phase = IOC_STOPPING;
        discard_queued(exec, &exec->queue, 0);
        ioc_window_update(self);
    }
}

static void started(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    g_autoptr(IocWindow) self = data;
    IocExecution *exec = self->execution;
    g_clear_object(&exec->starting);
    g_autoptr(GError) error = NULL;
    exec->session = cyllene_session_start_finish(result, &error);
    if (self->phase == IOC_STOPPING) {
        /* Cancellation may race a successful startup. Still reap that child. */
        if (exec->session)
            cyllene_session_shutdown_async(exec->session, shutdown_done, g_object_ref(self));
        else
            stopped(self, NULL);
    } else if (!exec->session) {
        discard_queued(exec, &exec->after_restart, 0);
        discard_queued(exec, &exec->queue, 0);
        self->phase = IOC_OFF;
        ioc_window_update(self);
        ioc_window_error(self, "Could Not Start Kernel", error->message);
    } else {
        g_signal_connect_object(exec->session, "kernel-exited", G_CALLBACK(kernel_exited), self, 0);
        exec->displays = ioc_displays_new();
        ioc_editor_highlight(self, cyllene_session_info(exec->session));
        self->widgets = ioc_widgets_new(self, exec->session);
        if (exec->after_restart.length)
            enqueue_batch(exec, &exec->after_restart);
        self->phase = IOC_IDLE;
        dispatch(self);
    }
}

static void start(IocWindow *self)
{
    IocExecution *exec = self->execution;
    const CylleneSpec *spec = lookup(exec, ioc_notebook_kernel(self->book));
    const char *path = ioc_notebook_path(self->book);
    g_autofree char *cwd = path ? g_path_get_dirname(path) : NULL;
    self->phase = IOC_STARTING;
    exec->starting = g_cancellable_new();
    cyllene_session_start_async(spec, cwd, CYLLENE_TRANSPORT_TCP, 0, exec->starting, started, g_object_ref(self));
    ioc_window_update(self);
}

static gboolean redraw(gpointer data)
{
    Run *run = data;
    run->redraw = 0;
    GtkWidget *output = g_object_get_data(G_OBJECT(run->card), "output");
    gboolean visible = gtk_widget_get_visible(output);
    ioc_results_show(run->card, NULL, run->output);
    if (visible != gtk_widget_get_visible(output))
        ioc_window_update(run->window);
    return G_SOURCE_REMOVE;
}

static gboolean event(const CylleneEvent *message, gpointer data, GError **error)
{
    Run *run = data;
    if (!run->window->execution || run->window->execution->active != run)
        return TRUE;
    if (!ioc_output_push(run->output, message->type, message->content_json, error))
        return FALSE;
    if (!run->redraw)
        run->redraw = g_timeout_add(50, redraw, run);
    return TRUE;
}

static void executed(GObject *source, GAsyncResult *result, gpointer data)
{
    Run *run = data;
    IocWindow *self = run->window;
    IocExecution *exec = self->execution;
    g_autoptr(GError) error = NULL;
    CylleneResult status = cyllene_session_execute_finish(CYLLENE_SESSION(source), result, &error);
    /* Identity is unique until this callback frees the request. A detached
     * callback must not touch a replacement session or its document. */
    if (exec && exec->active == run && exec->session == CYLLENE_SESSION(source)) {
        gint64 elapsed = g_get_monotonic_time() - run->started_us;
        if (status != CYLLENE_FAILED) {
            guint64 count;
            gboolean counted = ioc_output_count(run->output, &count);
            g_autofree char *outputs = ioc_output_json(run->output);
            if (!outputs)
                g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not serialize kernel output");
            else if (ioc_cell_set_execution(run->cell, counted ? &count : NULL, outputs, &error) && exec->displays)
                ioc_displays_commit(exec->displays, self->book, self->rows, G_OBJECT(run->card),
                                    run->output, outputs, ioc_results_patch);
        }
        gboolean failed = status == CYLLENE_FAILED || error;
        run->failed = failed || status == CYLLENE_CELL_ERROR;
        if (!failed)
            show_elapsed(run->card, elapsed, FALSE);
        if (run->exit_message) {
            detach(self, !failed);
            finish_exit(self, run->exit_message);
        } else if (failed) {
            ioc_execution_stop(self, FALSE);
            ioc_window_error(self, "Could Not Run Cell", error ? error->message : "Kernel stopped");
        } else {
            if (status == CYLLENE_CELL_ERROR) {
                exec->skipped = discard_queued(exec, &exec->queue, run->batch);
                forget_failure(exec);
                g_set_weak_pointer(&exec->last_failed, run->card);
                show_failure(self);
            }
            detach(self, TRUE);
            self->phase = IOC_IDLE;
            dispatch(self);
        }
    }
    run_free(run);
}

static void input(CylleneSession *session, CylleneInput *prompt, CylleneInputEvent event, gpointer data)
{
    Run *run = data;
    IocExecution *exec = run->window->execution;
    if (exec && exec->active == run && exec->session == session) {
        if (event == CYLLENE_INPUT_OPEN && !run->prompt)
            run->prompt = cyllene_input_ref(prompt);
        else if (event == CYLLENE_INPUT_CLOSED && run->prompt == prompt)
            g_clear_pointer(&run->prompt, cyllene_input_unref);
        ioc_interaction_input(run->window, run->card, session, prompt, event);
    } else if (event == CYLLENE_INPUT_OPEN) {
        cyllene_session_cancel_input(session, prompt, NULL);
    }
}

static void dispatch(IocWindow *self)
{
    IocExecution *exec = self->execution;
    if (self->phase == IOC_OFF) {
        start(self);
        return;
    }
    /* A following cell can inspect Output.outputs. Flush only the captured
     * records before Run, never the backlog of interactive edits. */
    if (self->phase == IOC_IDLE && exec->queue.length && ioc_widgets_needs_sync(self->widgets))
        self->phase = IOC_SYNC;
    if (self->phase == IOC_IDLE && exec->queue.length) {
        Run *run = exec->active = g_queue_pop_head(&exec->queue);
        self->phase = IOC_BUSY;
        run->window = g_object_ref(self);
        run->interrupt = g_cancellable_new();
        run->output = ioc_displays_begin(exec->displays, self->rows, G_OBJECT(run->card));
        forget_progress(exec, run->card);
        activity(exec, run->card, CELL_RUNNING);
        ioc_editor_status(run->card, "Running…");
        ioc_results_show(run->card, NULL, run->output);
        CylleneExecution options = { .interrupt = run->interrupt, .on_event = event, .user_data = run };
        show_elapsed(run->card, 0, TRUE);
        run->started_us = g_get_monotonic_time();
        run->timer = g_timeout_add(1000, tick, run);
        CylleneRunPolicy policy = ioc_interaction_policy(self, &options, input);
        cyllene_session_execute_full_async(exec->session, run->code, &options, &policy, NULL, executed, run);
    }
    ioc_window_update(self);
}

void ioc_execution_resume(IocWindow *self)
{
    if (self->phase == IOC_SYNC) {
        self->phase = IOC_IDLE;
        dispatch(self);
    }
}

typedef enum { SINGLE_CELL, SELECTED_CELLS, REPEAT_SELECTION, CELL_RANGE } Scope;

static gboolean snapshot(IocWindow *self, GQueue *runs, guint first, guint end, Scope scope)
{
    if (first >= end || end > self->rows->len)
        return FALSE;
    g_autoptr(GtkBitset) repeat = NULL;
    if (scope == REPEAT_SELECTION) {
        repeat = gtk_bitset_new_empty();
        if (!last_selection(self, repeat))
            return FALSE;
    }
    const GtkBitset *members = scope == SELECTED_CELLS ? self->selection : repeat;
    for (guint i = first; i < end; i++) {
        if (members && !gtk_bitset_contains(members, i))
            continue;
        IocCell *cell = runnable_cell(self, i, scope == SINGLE_CELL);
        if (!cell)
            continue;
        Run *run = g_new0(Run, 1);
        run->cell = cell;
        run->card = g_ptr_array_index(self->rows, i);
        run->code = g_strdup(ioc_cell_source(cell)->str);
        g_queue_push_tail(runs, run);
    }
    if (!runs->length)
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new("No code to run"));
    return runs->length != 0;
}

static void enqueue_batch(IocExecution *exec, GQueue *snapshots)
{
    exec->batch++;
    GList *link;
    while ((link = g_queue_pop_head_link(snapshots))) {
        Run *run = link->data;
        run->batch = exec->batch;
        g_queue_push_tail_link(&exec->queue, link);
        queue_status(exec, run, TRUE);
    }
}

static gboolean submit_cells(IocWindow *self, guint first, guint end, Scope scope)
{
    GQueue runs = G_QUEUE_INIT;
    if (!snapshot(self, &runs, first, end, scope))
        return FALSE;
    IocExecution *exec = self->execution;
    if (scope == SELECTED_CELLS) {
        exec->last_selection++;
        exec->selection_size = runs.length;
        for (GList *p = runs.head; p; p = p->next) {
            Run *run = p->data;
            Indicator *indicator = g_object_get_data(G_OBJECT(run->card), "cell-indicator");
            indicator->selection = exec->last_selection;
        }
    }
    enqueue_batch(exec, &runs);
    dispatch(self);
    return TRUE;
}

void ioc_execution_run_range(IocWindow *self, guint first, guint end)
{
    /* Outline refresh precedes execution action updates. Check the window and
     * kernel directly, not the cached sensitivity of a selection action. */
    if (!self->execution || self->busy || self->picker || self->closing || !ranges_ready(self) ||
        adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)) ||
        !can_run(self, lookup(self->execution, ioc_notebook_kernel(self->book))))
        return;
    submit_cells(self, first, end, CELL_RANGE);
}

static void submit(IocWindow *self, const char *name)
{
    guint first = 0, end = self->rows->len;
    gboolean advance = g_str_equal(name, "run-next");
    gboolean insert = g_str_equal(name, "run-insert");
    gboolean single = advance || insert || g_str_equal(name, "run");
    Scope scope = single ? SINGLE_CELL : CELL_RANGE;
    if (single) {
        first = self->selected;
        end = first + 1;
    } else if (g_str_equal(name, "run-selected")) {
        scope = SELECTED_CELLS;
        ioc_editor_selection(self, &first, &end);
    } else if (g_str_equal(name, "run-above")) {
        end = self->selected;
    } else if (g_str_equal(name, "run-below")) {
        first = self->selected;
    } else if (g_str_equal(name, "run-section")) {
        if (!ioc_outline_section(self, self->selected, &first, &end))
            return;
    } else if (!g_str_equal(name, "run-all")) {
        return;
    }

    if (single && !g_str_equal(ioc_cell_kind(ioc_notebook_cell(self->book, first)), "code"))
        ioc_editor_preview(self);
    else if (!submit_cells(self, first, end, scope))
        return;
    if (advance) {
        ioc_editor_advance(self);
    } else if (insert) {
        /* Alt+Enter inserts after the active cell, not the entire selection. */
        ioc_editor_focus(self, first);
        gtk_widget_activate_action(GTK_WIDGET(self), "win.insert", "s", "code");
    } else if (single) {
        /* Preview changes which editor actions are available, not membership. */
        ioc_editor_select_set(self, self->selection, self->anchor, first);
    }
}

static void restart_response(AdwAlertDialog *dialog, const char *response, IocWindow *self)
{
    if (!g_str_equal(response, "restart") || !can_restart_run(self))
        return;
    IocExecution *exec = self->execution;
    if (exec->session != g_object_get_data(G_OBJECT(dialog), "session"))
        return;
    guint end = self->rows->len;
    GtkWidget *target = g_object_get_data(G_OBJECT(dialog), "target");
    if (target) {
        end = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(dialog), "end"));
        if (end > self->rows->len || self->selected != end - 1 || g_ptr_array_index(self->rows, end - 1) != target)
            return;
    }
    /* Protect the confirmed sources and card identities across both async
     * operations. Only started() may turn them into an executable batch. */
    if (snapshot(self, &exec->after_restart, 0, end, CELL_RANGE))
        begin_stop(self, TRUE);
}

static void confirm_restart_run(IocWindow *self, gboolean through)
{
    if (!can_restart_run(self) || (through && self->selected >= self->rows->len))
        return;
    g_autofree char *scope = through ? g_strdup_printf("Nonblank code cells from the start through cell %u (inclusive)",
                                                       self->selected + 1) : NULL;
    g_autofree char *body = g_strdup_printf("The kernel will lose its variables and any unfinished or queued work. "
        "%s, including hidden cells, will run in a fresh kernel. Only run notebooks you trust.",
        through ? scope : "All nonblank code cells");
    AdwDialog *dialog = adw_alert_dialog_new(through ? "Restart Kernel and Run Through This Cell?" :
                                                      "Restart Kernel and Run All?", body);
    if (through) {
        GtkWidget *card = g_ptr_array_index(self->rows, self->selected);
        g_object_set_data_full(G_OBJECT(dialog), "target", g_object_ref(card), g_object_unref);
        g_object_set_data(G_OBJECT(dialog), "end", GUINT_TO_POINTER(self->selected + 1));
    }
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", "restart",
                                   through ? "_Restart and Run Through" : "_Restart and Run All", NULL);
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, "cancel");
    adw_alert_dialog_set_response_appearance(alert, "restart", ADW_RESPONSE_DESTRUCTIVE);
    g_object_set_data_full(G_OBJECT(dialog), "session", g_object_ref(self->execution->session), g_object_unref);
    g_signal_connect_object(dialog, "response", G_CALLBACK(restart_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void clear_cell(IocWindow *self, guint index)
{
    IocCell *cell = ioc_notebook_cell(self->book, index);
    guint64 count;
    if (!g_str_equal(ioc_cell_kind(cell), "code"))
        return;
    GtkWidget *card = g_ptr_array_index(self->rows, index);
    gboolean results = ioc_cell_output_count(cell) || ioc_cell_execution_count(cell, &count);
    if (results && !ioc_cell_set_execution(cell, NULL, "[]", NULL))
        return;
    /* Even a cell without records or a count can have local run status. */
    ioc_execution_forget(self, card);
    ioc_editor_result_source(card, cell, NULL);
    ioc_editor_status(card, "");
    if (results)
        ioc_results_show(card, cell, NULL);
}

static void clear_response(AdwAlertDialog *dialog, const char *response, IocWindow *self)
{
    (void)dialog;
    if (!g_str_equal(response, "clear") || !can_clear_all(self))
        return;
    /* No request is pending here. A full clear also lifts registry saturation. */
    if (self->execution->displays) {
        ioc_displays_free(self->execution->displays);
        self->execution->displays = ioc_displays_new();
    }
    for (guint i = 0; i < self->rows->len; i++)
        clear_cell(self, i);
    ioc_window_update(self);
}

static void confirm_clear_all(IocWindow *self)
{
    AdwDialog *dialog = adw_alert_dialog_new("Clear All Outputs?",
        "Remove outputs and execution counts from all code cells in this notebook.");
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", "clear", "_Clear All", NULL);
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, "cancel");
    adw_alert_dialog_set_response_appearance(alert, "clear", ADW_RESPONSE_DESTRUCTIVE);
    g_signal_connect_object(dialog, "response", G_CALLBACK(clear_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void command(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    IocExecution *exec = self->execution;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "start")) {
        start(self);
    } else if (g_str_equal(name, "interrupt") && (self->phase == IOC_SYNC || ioc_widgets_busy(self->widgets))) {
        /* Cyllene may hold the first Run behind this callback. Interrupt the
         * callback, not that Run, and discard the rest of Iocaste's queue. */
        discard_queued(exec, &exec->queue, 0);
        if (self->phase == IOC_SYNC)
            self->phase = IOC_IDLE;
        ioc_widgets_interrupt(self->widgets);
        ioc_window_update(self);
    } else if (g_str_equal(name, "interrupt") && exec->active) {
        ioc_execution_interrupt(self, NULL);
    } else if (g_str_equal(name, "clear")) {
        clear_cell(self, self->selected);
        ioc_window_update(self);
    } else if (g_str_equal(name, "clear-selected")) {
        if (!can_clear_selected(self))
            return;
        GtkBitsetIter iter;
        guint i;
        for (gboolean valid = gtk_bitset_iter_init_first(&iter, self->selection, &i); valid;
             valid = gtk_bitset_iter_next(&iter, &i))
            clear_cell(self, i);
        ioc_window_update(self);
    } else if (g_str_equal(name, "clear-all")) {
        confirm_clear_all(self);
    } else if (g_str_equal(name, "restart-run-all")) {
        confirm_restart_run(self, FALSE);
    } else if (g_str_equal(name, "restart-run-through")) {
        confirm_restart_run(self, TRUE);
    } else if (g_str_equal(name, "repeat-selected")) {
        submit_cells(self, 0, self->rows->len, REPEAT_SELECTION);
    } else if (g_str_has_prefix(name, "run")) {
        submit(self, name);
    } else if (g_str_equal(name, "restart")) {
        ioc_execution_stop(self, TRUE);
    } else if (g_str_equal(name, "shutdown") ||
               (g_str_equal(name, "interrupt") && (self->phase == IOC_STARTING || exec->after_restart.length))) {
        ioc_execution_stop(self, FALSE);
    }
}

GtkWidget *ioc_execution_setup(IocWindow *self)
{
    IocExecution *exec = self->execution = g_new0(IocExecution, 1);
    const GActionEntry actions[] = {
        { .name = "kernel", .parameter_type = "s", .state = "''", .change_state = select_kernel },
        { .name = "start", .activate = command }, { .name = "interrupt", .activate = command },
        { .name = "restart", .activate = command }, { .name = "shutdown", .activate = command },
        { .name = "run", .activate = command }, { .name = "run-next", .activate = command },
        { .name = "run-insert", .activate = command }, { .name = "run-selected", .activate = command },
        { .name = "run-above", .activate = command }, { .name = "run-below", .activate = command },
        { .name = "run-section", .activate = command }, { .name = "run-all", .activate = command },
        { .name = "repeat-selected", .activate = command },
        { .name = "restart-run-all", .activate = command }, { .name = "restart-run-through", .activate = command },
        { .name = "go-running", .activate = navigate }, { .name = "go-failed", .activate = navigate },
        { .name = "clear", .activate = command }, { .name = "clear-selected", .activate = command },
        { .name = "clear-all", .activate = command },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append(menu, "_Start Kernel", "win.start");
    g_menu_append(menu, "_Interrupt", "win.interrupt");
    g_menu_append(menu, "_Restart", "win.restart");
    g_menu_append(menu, "Shut _Down", "win.shutdown");
    g_menu_append(menu, "Allow _Input Prompts", "win.allow-input");
    g_menu_append(menu, "Kernel _History…", "win.history");
    exec->choices = g_menu_new();
    g_menu_append_section(menu, "Local Kernels", G_MENU_MODEL(exec->choices));
    g_menu_append(menu, "Revert to Saved Selection", "win.kernel('')");
    GtkWidget *button = gtk_menu_button_new();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(button), G_MENU_MODEL(menu));
    exec->label = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_single_line_mode(exec->label, TRUE);
    gtk_label_set_max_width_chars(exec->label, 24);
    gtk_label_set_ellipsize(exec->label, PANGO_ELLIPSIZE_MIDDLE);
    GtkWidget *selector = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *slot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(slot, 16, 16);
    gtk_widget_set_valign(slot, GTK_ALIGN_CENTER);
    exec->kernel_spinner = adw_spinner_new();
    gtk_widget_set_visible(exec->kernel_spinner, FALSE);
    gtk_box_append(GTK_BOX(slot), exec->kernel_spinner);
    gtk_box_append(GTK_BOX(selector), slot);
    gtk_box_append(GTK_BOX(selector), GTK_WIDGET(exec->label));
    gtk_menu_button_set_child(GTK_MENU_BUTTON(button), selector);
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(button), TRUE);
    gtk_widget_set_tooltip_text(button, kernel_hint);
    GWeakRef *ref = g_new(GWeakRef, 1);
    g_weak_ref_init(ref, self);
    cyllene_discover_async(NULL, discovered, ref);
    return button;
}
