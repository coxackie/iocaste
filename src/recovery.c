#include "recovery.h"

#include <string.h>

#define QUIET_MS 2000
#define MAX_WAIT_MS 15000
#define RETRY_MS 60000

/* Only GTK touches this state. A worker takes exclusive ownership of the lease
 * for one operation. Cleanup cannot overtake a slow write or a newer edit. */
struct IocRecovery {
    IocDraftStore *store;
    IocDraft *lease;
    AdwBanner *warning; /* Owned by the toolbar view. */
    char *origin, *digest; /* A recovered copy has no destination of its own. */
    guint timer;
    gint64 deadline, retry;
    guint64 observed, covered;
    guint64 recorded; /* Reopening a draft starts a new local revision counter. */
    gboolean enabled, active, draining, published, retirement_failed;
};

typedef struct {
    IocDraftStore *store;
    IocDraft *lease;
    IocNotebook *snapshot; /* NULL for retirement */
    char *origin, *digest;
} Checkpoint;

static void notify(IocWindow *self, const char *message)
{
    adw_toast_overlay_add_toast(self->overlay, adw_toast_new(message));
}

void ioc_recovery_free(IocRecovery *r)
{
    g_clear_handle_id(&r->timer, g_source_remove);
    ioc_draft_free(r->lease);
    g_free(r->origin);
    g_free(r->digest);
    ioc_draft_store_free(r->store);
    g_free(r);
}

static void checkpoint_free(gpointer data)
{
    Checkpoint *job = data;
    ioc_draft_free(job->lease);
    ioc_draft_store_free(job->store);
    ioc_notebook_free(job->snapshot);
    g_free(job->origin);
    g_free(job->digest);
    g_free(job);
}

static gboolean publish(Checkpoint *job, GError **error)
{
    IocNotebook *book = job->snapshot;
    g_autofree char *json = ioc_notebook_serialize(book, error);
    if (!json)
        return FALSE;
    const char *path = ioc_notebook_path(book);
    if (path) {
        job->origin = g_filename_display_basename(path);
        job->digest = ioc_notebook_baseline_digest(book);
    }
    if (!job->lease)
        job->lease = ioc_draft_create(job->store, error);
    return job->lease && ioc_draft_write(job->lease, json, strlen(json), ioc_notebook_revision(book),
                                         job->origin, job->digest, error);
}

static void checkpoint_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Checkpoint *job = data;
    GError *error = NULL;
    /* Limit simultaneous serialization across windows, not manual saves. */
    static GMutex writer;
    g_mutex_lock(&writer);
    gboolean ok = job->snapshot ? publish(job, &error) : ioc_draft_discard(job->lease, &error);
    g_mutex_unlock(&writer);
    if (!ok && !job->snapshot && !ioc_draft_record_pending(job->lease))
        g_clear_pointer(&job->lease, ioc_draft_free);
    if (ok)
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error);
}

static void checkpoint_failed(IocWindow *self, const char *reason)
{
    IocRecovery *r = self->recovery;
    r->retry = g_get_monotonic_time() + RETRY_MS * 1000;
    g_autofree char *message = r->published ?
        g_strdup_printf("%s Last confirmed draft is stale (revision %" G_GUINT64_FORMAT "). Save manually.",
                        reason, r->recorded) :
        g_strdup_printf("%s No confirmed recovery draft. Save manually.", reason);
    if (!r->warning) {
        GtkWidget *layout = adw_application_window_get_content(ADW_APPLICATION_WINDOW(self));
        r->warning = ADW_BANNER(adw_banner_new(message));
        adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(layout), GTK_WIDGET(r->warning));
    } else {
        adw_banner_set_title(r->warning, message);
    }
    adw_banner_set_revealed(r->warning, TRUE);
}

static gboolean close_approved(IocWindow *self)
{
    ioc_editor_flush(self);
    return self->phase == IOC_OFF && self->close_revision == ioc_notebook_revision(self->book) &&
           (self->closing == IOC_CLOSE_DISCARD ||
            (self->closing == IOC_CLOSE_CLEAN && !ioc_window_needs_save(self)));
}

static void removal_response(AdwAlertDialog *dialog, const char *response, IocWindow *self)
{
    (void)dialog;
    gboolean leave = g_str_equal(response, "leave");
    /* A pending paste can land while either the worker or dialog is active. */
    if ((leave || g_str_equal(response, "retry")) && close_approved(self)) {
        if (leave)
            g_clear_pointer(&self->recovery->lease, ioc_draft_free); /* Unlock, never unlink. */
        ioc_window_finish_close(self);
        return;
    }
    self->closing = IOC_NO_CLOSE;
    ioc_window_update(self);
}

static void removal_failed(IocWindow *self, const char *reason)
{
    IocRecovery *r = self->recovery;
    gboolean closing = r->draining;
    r->draining = FALSE;
    if (!closing || !close_approved(self)) {
        if (closing)
            self->closing = IOC_NO_CLOSE;
        notify(self, "Could not remove the recovery draft. It may still be recoverable.");
        return;
    }
    if (!r->lease) {
        self->closing = IOC_NO_CLOSE;
        ioc_window_error(self, "Could Not Remove Recovery Draft", reason);
        return;
    }
    g_autofree char *body = g_strdup_printf("%s\n\nIf you close now, the draft may still be recoverable. "
                                           "It may not include your latest changes.", reason);
    AdwDialog *dialog = adw_alert_dialog_new("Could Not Remove Recovery Draft", body);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "stay", "_Keep Open", "retry", "_Retry",
                                   "leave", "Close and _Leave Draft", NULL);
    adw_alert_dialog_set_default_response(alert, "stay");
    adw_alert_dialog_set_close_response(alert, "stay");
    adw_alert_dialog_set_response_appearance(alert, "leave", ADW_RESPONSE_DESTRUCTIVE);
    g_signal_connect_object(dialog, "response", G_CALLBACK(removal_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void checkpoint_done(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    IocWindow *self = IOC_WINDOW(source);
    IocRecovery *r = self->recovery;
    Checkpoint *job = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(result), &error);
    if (!r)
        return;
    r->active = FALSE;
    if (job->snapshot) {
        r->lease = g_steal_pointer(&job->lease);
        if (ok) {
            r->published = TRUE;
            r->recorded = r->covered = ioc_notebook_revision(job->snapshot);
            if (r->warning)
                adw_banner_set_revealed(r->warning, FALSE);
        } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE)) {
            checkpoint_failed(self, "The serialized draft exceeds the 32 MiB record limit.");
        } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE)) {
            checkpoint_failed(self, "Recovery storage or quota is full.");
        } else {
            checkpoint_failed(self, "Could not write a recovery draft.");
        }
    } else {
        if (!ok) {
            r->lease = g_steal_pointer(&job->lease);
            r->retirement_failed = r->lease != NULL;
            removal_failed(self, error->message);
        }
        if (!r->lease)
            r->published = FALSE;
    }
    if (r->draining) {
        r->draining = FALSE;
        ioc_window_finish_close(self);
    } else {
        ioc_window_update(self);
    }
}

static void start_job(IocWindow *self, IocNotebook *snapshot)
{
    IocRecovery *r = self->recovery;
    g_assert(!r->active);
    Checkpoint *job = g_new0(Checkpoint, 1);
    job->lease = g_steal_pointer(&r->lease);
    job->store = ioc_draft_store_ref(r->store);
    job->snapshot = snapshot;
    if (snapshot && self->recovered) {
        job->origin = g_strdup(r->origin);
        job->digest = g_strdup(r->digest);
    }
    r->active = TRUE;
    g_autoptr(GTask) task = g_task_new(self, NULL, checkpoint_done, NULL);
    g_task_set_priority(task, G_PRIORITY_LOW);
    g_task_set_task_data(task, job, checkpoint_free);
    g_task_run_in_thread(task, checkpoint_worker);
}

gboolean ioc_recovery_drain(IocWindow *self)
{
    IocRecovery *r = self->recovery;
    if (!r)
        return TRUE;
    g_clear_handle_id(&r->timer, g_source_remove);
    if (!r->active && r->lease)
        start_job(self, NULL);
    r->draining = r->active;
    return !r->active;
}

static gboolean checkpoint(gpointer data)
{
    IocWindow *self = data;
    IocRecovery *r = self->recovery;
    r->timer = 0;
    if (self->busy || self->closing)
        return G_SOURCE_REMOVE; /* File/close completion rechecks the latest state. */
    r->deadline = r->retry = 0;
    if (!ioc_notebook_snapshot_fits(self->book, IOC_DRAFT_MAX_JSON)) {
        checkpoint_failed(self, "The conservative size estimate exceeds the 32 MiB draft limit.");
        ioc_recovery_update(self, TRUE);
    } else {
        start_job(self, ioc_notebook_snapshot(self->book));
    }
    return G_SOURCE_REMOVE;
}

gboolean ioc_recovery_can_reuse(IocWindow *self)
{
    /* A clean untitled document can still have a write in flight after Undo.
     * Never apply its lease or revision number to a different notebook. */
    IocRecovery *r = self->recovery;
    return !r || (!r->active && !r->lease && !r->timer);
}

void ioc_recovery_update(IocWindow *self, gboolean dirty)
{
    IocRecovery *r = self->recovery;
    if (!r || self->closing || self->busy || r->active)
        return;
    if (!self->recovered) {
        g_clear_pointer(&r->origin, g_free);
        g_clear_pointer(&r->digest, g_free);
    }
    if (!dirty || !r->enabled) {
        if (r->warning)
            adw_banner_set_revealed(r->warning, FALSE);
        g_clear_handle_id(&r->timer, g_source_remove);
        r->deadline = r->retry = 0;
        /* Do not spin on failed cleanup with drafts off or the document clean.
         * Explicit close still drains the lease; new edits resume checkpointing. */
        if (r->lease && !r->retirement_failed)
            start_job(self, NULL);
        return;
    }
    r->retirement_failed = FALSE;
    guint64 revision = ioc_notebook_revision(self->book);
    if ((r->published && r->covered == revision) || (r->timer && r->observed == revision))
        return;
    /* Back off retries of the same snapshot, not a new, possibly smaller one. */
    if (r->retry && r->observed != revision) {
        g_clear_handle_id(&r->timer, g_source_remove);
        r->deadline = r->retry = 0;
    }
    r->observed = revision;
    gint64 now = g_get_monotonic_time();
    if (!r->deadline)
        r->deadline = now + MAX_WAIT_MS * 1000;
    gint64 when = MAX(r->retry, MIN(r->deadline, now + QUIET_MS * 1000));
    if (r->timer && when <= now)
        return;
    g_clear_handle_id(&r->timer, g_source_remove);
    r->timer = g_timeout_add(MAX(1, (when - now) / 1000), checkpoint, self);
}

void ioc_recovery_toggle(GSimpleAction *action, GVariant *state, gpointer data)
{
    IocWindow *self = data;
    if (!self->recovery || self->recovered)
        return;
    self->recovery->enabled = g_variant_get_boolean(state);
    g_simple_action_set_state(action, state);
    notify(self, self->recovery->enabled ? "Recovery drafts on for this login" :
                                         "Recovery drafts off for this window. Save manually.");
    ioc_window_update(self);
}

void ioc_recovery_attach(IocWindow *self)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(self));
    IocDraftStore *store = g_object_get_data(G_OBJECT(app), "draft-store");
    if (!store || self->recovery)
        return;
    IocRecovery *r = self->recovery = g_new0(IocRecovery, 1);
    r->store = ioc_draft_store_ref(store);
    r->enabled = TRUE;
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(self), "drafts");
    g_simple_action_set_state(G_SIMPLE_ACTION(action), g_variant_new_boolean(TRUE));
    ioc_window_update(self);
}

/* Startup scanning leases candidates before presenting them. Load and validate
 * only one notebook at a time. An origin is a display label, never a path. */
typedef struct {
    IocDraftStore *store;
    GPtrArray *leases;
    IocDraftScan summary;
} Scan;

static void scan_free(gpointer data)
{
    Scan *scan = data;
    ioc_draft_store_free(scan->store);
    g_clear_pointer(&scan->leases, g_ptr_array_unref);
    g_free(scan);
}

static void scan_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Scan *scan = data;
    GError *error = NULL;
    if (!scan->store)
        scan->store = ioc_draft_store_open(&error);
    if (scan->store)
        scan->leases = ioc_draft_scan_startup(scan->store, &scan->summary, &error);
    if (!scan->leases)
        g_task_return_error(task, error);
    else
        g_task_return_boolean(task, TRUE);
}

typedef struct {
    GPtrArray *remaining;
    IocDraft *lease;
    IocNotebook *book;
    char *description, *origin, *digest;
    guint64 revision;
    gboolean discard;
} Offer;

static void offer_clear(gpointer data)
{
    Offer *offer = data;
    g_ptr_array_unref(offer->remaining);
    ioc_draft_free(offer->lease);
    ioc_notebook_free(offer->book);
    g_free(offer->description);
    g_free(offer->origin);
    g_free(offer->digest);
}

static void offer_free(gpointer data)
{
    g_atomic_rc_box_release_full(data, offer_clear);
}

static void next_offer(GtkApplication *app, GPtrArray *leases);

static void offer_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Offer *offer = data;
    if (offer->discard) {
        g_task_return_boolean(task, ioc_draft_discard(offer->lease, NULL));
        return;
    }
    g_autoptr(IocDraftRecord) record = ioc_draft_load(offer->lease, NULL);
    if (record)
        offer->book = ioc_notebook_parse(record->json, record->length, NULL);
    if (offer->book) {
        g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(record->timestamp_us / G_USEC_PER_SEC);
        g_autofree char *date = time ? g_date_time_format(time, "%x %H:%M") : g_strdup("Unknown time");
        offer->revision = record->revision;
        offer->origin = g_steal_pointer(&record->origin);
        offer->digest = g_steal_pointer(&record->baseline_sha256);
        g_autofree char *label = g_strdup(offer->origin ? offer->origin : "Untitled Notebook");
        g_strdelimit(label, "\n\r\t", ' ');
        offer->description = g_strdup_printf("%s · %s\n\nThis draft may be older than the original file. "
            "Recover Copy opens an unsaved copy without starting a kernel. Save As requires a new filename. "
            "Later keeps the draft until your next launch this login.",
            label, date);
    }
    g_task_return_boolean(task, offer->book != NULL);
}

static void offer_done(GObject *source, GAsyncResult *result, gpointer data);

static void process_offer(GtkApplication *app, Offer *offer)
{
    g_autoptr(GTask) task = g_task_new(app, NULL, offer_done, NULL);
    g_task_set_task_data(task, offer, offer_free);
    g_task_run_in_thread(task, offer_worker);
}

static void offer_response(AdwAlertDialog *dialog, const char *response, GtkApplication *app)
{
    Offer *offer = g_object_steal_data(G_OBJECT(dialog), "offer");
    if (g_str_equal(response, "discard")) {
        offer->discard = TRUE;
        process_offer(app, offer);
        return;
    }
    if (g_str_equal(response, "recover")) {
        IocWindow *copy = ioc_window_new_for_book(app, g_steal_pointer(&offer->book));
        copy->recovered = TRUE;
        copy->recovery->lease = g_steal_pointer(&offer->lease);
        copy->recovery->origin = g_steal_pointer(&offer->origin);
        copy->recovery->digest = g_steal_pointer(&offer->digest);
        copy->recovery->published = TRUE;
        copy->recovery->recorded = offer->revision;
        copy->recovery->covered = ioc_notebook_revision(copy->book);
        ioc_window_update(copy);
    }
    next_offer(app, offer->remaining);
    offer_free(offer);
}

static void offer_done(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GtkApplication *app = GTK_APPLICATION(source);
    GtkWindow *parent = gtk_application_get_active_window(app);
    if (!IOC_IS_WINDOW(parent))
        return;
    GTask *task = G_TASK(result);
    Offer *offer = g_task_get_task_data(task);
    gboolean ok = g_task_propagate_boolean(task, NULL);
    if (!ok || offer->discard) {
        if (!ok)
            notify(IOC_WINDOW(parent), offer->discard ? "Could not discard recovery draft" :
                                                        "Could not open a recovery draft");
        next_offer(app, offer->remaining);
        return;
    }
    AdwDialog *dialog = adw_alert_dialog_new("Recover Notebook?", offer->description);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "later", "_Later", "discard", "_Discard Draft",
                                   "recover", "_Recover Copy", NULL);
    adw_alert_dialog_set_close_response(alert, "later");
    adw_alert_dialog_set_default_response(alert, "recover");
    adw_alert_dialog_set_response_appearance(alert, "discard", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_response_appearance(alert, "recover", ADW_RESPONSE_SUGGESTED);
    g_object_set_data_full(G_OBJECT(dialog), "offer", g_atomic_rc_box_acquire(offer), offer_free);
    g_signal_connect_object(dialog, "response", G_CALLBACK(offer_response), app, 0);
    adw_dialog_present(dialog, GTK_WIDGET(parent));
}

static void next_offer(GtkApplication *app, GPtrArray *leases)
{
    if (!leases->len)
        return;
    Offer *offer = g_atomic_rc_box_new0(Offer);
    offer->remaining = g_ptr_array_ref(leases);
    offer->lease = g_ptr_array_steal_index(leases, leases->len - 1);
    process_offer(app, offer);
}

static void scan_done(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GtkApplication *app = GTK_APPLICATION(source);
    GTask *task = G_TASK(result);
    Scan *scan = g_task_get_task_data(task);
    GtkWindow *parent = gtk_application_get_active_window(app);
    if (!g_task_propagate_boolean(task, NULL)) {
        if (IOC_IS_WINDOW(parent))
            notify(IOC_WINDOW(parent), "Recovery unavailable. Save manually.");
        return;
    }
    g_object_set_data_full(source, "draft-store", g_steal_pointer(&scan->store), (GDestroyNotify)ioc_draft_store_free);
    for (GList *p = gtk_application_get_windows(app); p; p = p->next)
        if (IOC_IS_WINDOW(p->data))
            ioc_recovery_attach(p->data);
    if (IOC_IS_WINDOW(parent)) {
        if (scan->summary.retained || scan->summary.reclaimed) {
            g_autofree char *message = g_strdup_printf("Unfinished draft files: %u removed, %u kept.%s",
                scan->summary.reclaimed, scan->summary.retained,
                scan->summary.retained ? " Kept files may count toward the recovery quota." : "");
            notify(IOC_WINDOW(parent), message);
        }
        if (scan->summary.skipped)
            notify(IOC_WINDOW(parent), "Some recovery drafts could not be checked");
    }
    next_offer(app, scan->leases);
}

void ioc_recovery_start(GtkApplication *app, IocDraftStore *store)
{
    if (!store && g_strcmp0(g_getenv("IOCASTE_DISABLE_RECOVERY"), "1") == 0)
        return;
    Scan *scan = g_new0(Scan, 1);
    if (store)
        scan->store = ioc_draft_store_ref(store);
    g_autoptr(GTask) task = g_task_new(app, NULL, scan_done, NULL);
    g_task_set_task_data(task, scan, scan_free);
    g_task_run_in_thread(task, scan_worker);
}
