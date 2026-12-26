#include "report-ui.h"
#include "report.h"

#include <string.h>

typedef struct {
    GWeakRef window;
    gboolean include_code;
    IocNotebook *snapshot;
    GFile *destination;
} Export;

static void export_free(gpointer data)
{
    Export *job = data;
    g_weak_ref_clear(&job->window);
    g_clear_pointer(&job->snapshot, ioc_notebook_free);
    g_clear_object(&job->destination);
    g_free(job);
}

static void write_report(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Export *job = data;
    GError *error = NULL;
    IocWriteResult result = ioc_report_write(job->snapshot, job->destination, job->include_code, &error);
    g_clear_pointer(&job->snapshot, ioc_notebook_free);
    if (result == IOC_WRITE_PUBLISHED)
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error);
}

static void written(GObject *app, GAsyncResult *result, gpointer data)
{
    Export *job = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(&job->window);
    g_autoptr(GError) error = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(result), &error);
    if (self) {
        AdwToast *progress = g_object_get_data(G_OBJECT(self), "ioc-report-export");
        if (progress)
            adw_toast_dismiss(progress);
        g_object_set_data(G_OBJECT(self), "ioc-report-export", NULL);
    }
    if (self && gtk_widget_get_visible(GTK_WIDGET(self))) {
        if (ok)
            adw_toast_overlay_add_toast(self->overlay, adw_toast_new("HTML report exported"));
        else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS))
            ioc_window_error(self, "File Already Exists", "Choose a new name. Reports never replace existing files.");
        else
            ioc_window_error(self, "HTML Report Export", error->message);
    } else if (!ok) {
        g_printerr("HTML report export: %s\n", error->message);
    }
    g_application_release(G_APPLICATION(app));
}

static void chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    Export *job = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(&job->window);
    g_autoptr(GError) error = NULL;
    job->destination = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    GtkApplication *app = self ? gtk_window_get_application(GTK_WINDOW(self)) : NULL;
    if (!app) {
        export_free(job);
        return;
    }
    self->picker = FALSE;
    ioc_window_update(self);
    if (!job->destination) {
        if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            ioc_window_error(self, "Cannot Export Report", error->message);
        export_free(job);
        return;
    }

    /* Capture only committed results. A confirmed export can finish after
     * further edits, a document switch, or the last window closing. */
    ioc_editor_flush(self);
    job->snapshot = ioc_notebook_snapshot(self->book);
    AdwToast *progress = adw_toast_new("Exporting HTML report…");
    adw_toast_set_timeout(progress, 0);
    g_object_set_data_full(G_OBJECT(self), "ioc-report-export", g_object_ref(progress), g_object_unref);
    adw_toast_overlay_add_toast(self->overlay, progress);
    g_application_hold(G_APPLICATION(app));
    g_autoptr(GTask) task = g_task_new(app, NULL, written, job);
    g_task_set_task_data(task, job, export_free);
    g_task_run_in_thread(task, write_report);
}

void ioc_report_export(IocWindow *self, gboolean include_code)
{
    if (!self->book || self->busy || self->picker || self->closing ||
        adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)))
        return;
    if (g_object_get_data(G_OBJECT(self), "ioc-report-export")) {
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new("A report is already being exported"));
        return;
    }
    self->picker = TRUE;
    ioc_window_update(self);
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, include_code ? "Export HTML Report with Code" :
                                                     "Export HTML Report without Code");
    gtk_file_dialog_set_accept_label(dialog, "_Export");
    g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "HTML reports");
    gtk_file_filter_add_suffix(filter, "html");
    g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    const char *path = ioc_notebook_path(self->book);
    g_autofree char *dir = path ? g_path_get_dirname(path) : g_get_current_dir();
    g_autoptr(GFile) folder = g_file_new_for_path(dir);
    gtk_file_dialog_set_initial_folder(dialog, folder);
    g_autofree char *base = path ? g_filename_display_basename(path) : g_strdup("Untitled");
    if (g_str_has_suffix(base, ".ipynb"))
        base[strlen(base) - strlen(".ipynb")] = 0;
    g_autofree char *name = g_strconcat(base, ".html", NULL);
    gtk_file_dialog_set_initial_name(dialog, name);

    Export *job = g_new0(Export, 1);
    job->include_code = include_code;
    g_weak_ref_init(&job->window, self);
    gtk_file_dialog_save(dialog, GTK_WINDOW(self), NULL, chosen, job);
}
