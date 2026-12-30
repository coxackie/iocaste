#include "report-ui.h"
#include "outline.h"
#include "report.h"

#include <string.h>

typedef struct {
    IocNotebook *snapshot;
    GFile *destination;
    IocReportOptions options;
    struct stat candidate;
} Export;

typedef enum { WHOLE, SELECTED, SECTION } Scope;

/* The dialog, chooser and completion callback take turns owning the request.
 * Only the independent Export is handed to the worker. */
typedef struct {
    GWeakRef window;
    guint64 structure_epoch;
    guint count, active, first, end;
    GtkBitset *members;
    Scope scope;
    Export job;
} Request;

static void request_free(Request *r)
{
    g_weak_ref_clear(&r->window);

    g_clear_pointer(&r->members, gtk_bitset_unref);
    g_free((gpointer)r->job.options.indices);
    g_free((gpointer)r->job.options.title);
    g_free((gpointer)r->job.options.author);
    g_clear_pointer(&r->job.snapshot, ioc_notebook_free);
    g_clear_object(&r->job.destination);
    g_free(r);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Request, request_free)

static Request *request_new(IocWindow *self)
{
    if (!self->book || self->busy || self->picker || self->closing ||
        adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)) ||
        g_object_get_data(G_OBJECT(self), "ioc-report-export"))
        return NULL;
    Request *r = g_new0(Request, 1);
    g_weak_ref_init(&r->window, self);
    r->structure_epoch = self->structure_epoch;
    r->count = ioc_notebook_count(self->book);
    return r;
}

static gboolean current(IocWindow *self, Request *r)
{
    if (!self->book || self->structure_epoch != r->structure_epoch || self->busy || self->closing ||
        ioc_notebook_count(self->book) != r->count)
        return FALSE;
    if (r->scope == WHOLE)
        return TRUE;
    if (!r->members || r->active != self->selected)
        return FALSE;
    if (r->scope == SELECTED)
        return gtk_bitset_equals(r->members, self->selection);
    guint first, end;
    return r->scope == SECTION && r->first < r->end &&
           ioc_outline_section(self, self->selected, &first, &end) && first == r->first && end == r->end;
}

static void capture(IocWindow *self, Request *r)
{
    IocReportOptions *options = &r->job.options;
    if (r->scope != WHOLE) {
        options->count = r->scope == SELECTED ? gtk_bitset_get_size(r->members) : r->end - r->first;
        guint *indices = g_new(guint, options->count);
        options->indices = indices;
        if (r->scope == SELECTED) {
            GtkBitsetIter iter;
            guint index, n = 0;
            for (gboolean ok = gtk_bitset_iter_init_first(&iter, r->members, &index); ok;
                 ok = gtk_bitset_iter_next(&iter, &index))
                indices[n++] = index;
        } else {
            for (guint i = 0; i < options->count; i++)
                indices[i] = r->first + i;
        }
    }
    /* Freeze the report at chooser acceptance. Keep the members to validate
     * the scope again if the worker needs replacement confirmation. */
    r->job.snapshot = ioc_notebook_snapshot(self->book);
}

static void notify(IocWindow *self, const char *message)
{
    AdwToast *toast = adw_toast_new(message);
    adw_toast_set_use_markup(toast, FALSE);
    adw_toast_overlay_add_toast(self->overlay, toast);
}

enum { EXPORTED, ASK_REPLACE };

static void write_report(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    Export *job = data;
    GError *error = NULL;
    if (g_task_return_error_if_cancelled(task))
        return;
    /* GTK supplies a path, not the identity of an approved replacement. */
    if (job->options.format == IOC_REPORT_PDF && !job->options.confirmed_pdf &&
        ioc_report_pdf_candidate(job->snapshot, job->destination, &job->candidate, &error)) {
        g_task_return_int(task, ASK_REPLACE);
        return;
    }
    IocWriteResult result = error ? IOC_WRITE_FAILED :
        ioc_report_publish(job->snapshot, job->destination, &job->options, cancel, &error);
    g_clear_pointer(&job->snapshot, ioc_notebook_free);
    if (result == IOC_WRITE_PUBLISHED)
        g_task_return_int(task, EXPORTED);
    else
        g_task_return_error(task, error);
}

static void start_export(IocWindow *self, Request *r);

static void replace_response(AdwAlertDialog *alert, const char *response, IocWindow *self)
{
    g_autoptr(Request) r = g_object_steal_data(G_OBJECT(alert), "report-request");
    if (!r || !g_str_equal(response, "replace") || !gtk_window_get_application(GTK_WINDOW(self)) ||
        !gtk_widget_get_visible(GTK_WIDGET(self)))
        return;
    if (!current(self, r) || self->picker || g_object_get_data(G_OBJECT(self), "ioc-report-export")) {
        notify(self, "Notebook or selection changed. Export the report again.");
        return;
    }
    r->job.options.confirmed_pdf = &r->job.candidate;
    start_export(self, g_steal_pointer(&r));
}

static void confirm_replace(IocWindow *self, Request *r)
{
    g_autofree char *name = g_file_get_parse_name(r->job.destination);
    g_autofree char *size = g_format_size(r->job.candidate.st_size);
    g_autofree char *body = g_strdup_printf("The PDF report will replace “%s” (%s). This cannot be undone.", name, size);
    AdwDialog *dialog = adw_alert_dialog_new("Replace Existing File?", body);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", "replace", "_Replace", NULL);
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, "cancel");
    adw_alert_dialog_set_response_appearance(alert, "replace", ADW_RESPONSE_DESTRUCTIVE);
    g_object_set_data_full(G_OBJECT(dialog), "report-request", r, (GDestroyNotify)request_free);
    g_signal_connect_object(alert, "response", G_CALLBACK(replace_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void written(GObject *app, GAsyncResult *result, gpointer data)
{
    g_autoptr(Request) r = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(&r->window);
    g_autoptr(GError) error = NULL;
    int status = g_task_propagate_int(G_TASK(result), &error);
    if (status == ASK_REPLACE)
        g_cancellable_set_error_if_cancelled(g_task_get_cancellable(G_TASK(result)), &error);
    gboolean cancelled = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    if (self) {
        AdwToast *progress = g_object_get_data(G_OBJECT(self), "ioc-report-export");
        if (progress)
            adw_toast_dismiss(progress);
        g_object_set_data(G_OBJECT(self), "ioc-report-export", NULL);
    }
    if (self && gtk_window_get_application(GTK_WINDOW(self)) && gtk_widget_get_visible(GTK_WIDGET(self))) {
        if (status == EXPORTED)
            notify(self, r->job.options.format == IOC_REPORT_PDF ? "PDF report exported" : "HTML report exported");
        else if (cancelled)
            notify(self, "Report export cancelled");
        else if (status == ASK_REPLACE) {
            if (!current(self, r) || self->picker ||
                adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)))
                notify(self, "Notebook or selection changed. Export the report again.");
            else
                confirm_replace(self, g_steal_pointer(&r));
        } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS))
            notify(self, "File already exists. Choose a new name for the report.");
        else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG))
            notify(self, "Report destination changed. Check the file before exporting again.");
        else
            notify(self, error->message);
    } else if (error && !cancelled) {
        g_printerr("Report export: %s\n", error->message);
    }
    if (self && gtk_window_get_application(GTK_WINDOW(self)))
        ioc_window_update(self);
    g_application_release(G_APPLICATION(app));
}

static void chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(Request) r = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(&r->window);
    g_autoptr(GError) error = NULL;
    r->job.destination = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    if (!self || !gtk_window_get_application(GTK_WINDOW(self)) || !self->picker)
        return;
    if (r->job.destination && self->structure_epoch == r->structure_epoch && !self->busy && !self->closing)
        ioc_editor_flush(self);
    self->picker = FALSE;
    if (!r->job.destination) {
        ioc_window_update(self);
        if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            notify(self, error->message);
        return;
    }
    if (!current(self, r)) {
        ioc_window_update(self);
        notify(self, "Notebook or selection changed. Export the report again.");
        return;
    }
    capture(self, r);
    start_export(self, g_steal_pointer(&r));
}

static void start_export(IocWindow *self, Request *r)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(self));
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    AdwToast *progress = adw_toast_new(r->job.options.format == IOC_REPORT_PDF ?
                                       "Exporting PDF report…" : "Exporting HTML report…");
    adw_toast_set_timeout(progress, 0);
    adw_toast_set_priority(progress, ADW_TOAST_PRIORITY_HIGH);
    adw_toast_set_button_label(progress, "Cancel");
    g_signal_connect_object(progress, "button-clicked", G_CALLBACK(g_cancellable_cancel), cancel, G_CONNECT_SWAPPED);
    g_object_set_data_full(G_OBJECT(self), "ioc-report-export", g_object_ref(progress), g_object_unref);
    adw_toast_overlay_add_toast(self->overlay, progress);
    g_application_hold(G_APPLICATION(app));
    g_autoptr(GTask) task = g_task_new(app, cancel, written, r);
    /* Only the publisher knows whether Cancel arrived before publication. */
    g_task_set_check_cancellable(task, FALSE);
    g_task_set_task_data(task, &r->job, NULL);
    ioc_window_update(self);
    g_task_run_in_thread(task, write_report);
}

static void choose(IocWindow *self, Request *r, AdwDialog *options)
{
    self->picker = TRUE;
    if (options)
        adw_dialog_close(options);
    ioc_window_update(self);
    gboolean pdf = r->job.options.format == IOC_REPORT_PDF;
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    if (options)
        gtk_file_dialog_set_title(dialog, pdf ? "Export PDF Report" : "Export HTML Report");
    else
        gtk_file_dialog_set_title(dialog, r->job.options.content == IOC_REPORT_ALL ?
                                   "Export HTML Report with Code" : "Export HTML Report without Code");
    gtk_file_dialog_set_accept_label(dialog, "_Export");
    g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, pdf ? "PDF reports" : "HTML reports");
    gtk_file_filter_add_suffix(filter, pdf ? "pdf" : "html");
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
    g_autofree char *name = g_strconcat(base, pdf ? ".pdf" : ".html", NULL);
    gtk_file_dialog_set_initial_name(dialog, name);
    gtk_file_dialog_save(dialog, GTK_WINDOW(self), NULL, chosen, r);
}

void ioc_report_export(IocWindow *self, gboolean include_code)
{
    Request *r = request_new(self);
    if (!r)
        return;
    r->job.options.format = IOC_REPORT_HTML;
    r->job.options.content = include_code ? IOC_REPORT_ALL : IOC_REPORT_NO_CODE;
    choose(self, r, NULL);
}

typedef struct {
    AdwComboRow *format, *content, *scope, *paper;
    AdwSwitchRow *landscape;
    AdwSpinRow *margin;
    AdwEntryRow *title, *author;
} Form;

static AdwComboRow *combo(AdwPreferencesGroup *group, const char *title, const char *const *labels)
{
    AdwComboRow *row = ADW_COMBO_ROW(adw_combo_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    g_autoptr(GtkStringList) list = gtk_string_list_new(labels);
    adw_combo_row_set_model(row, G_LIST_MODEL(list));
    adw_preferences_group_add(group, GTK_WIDGET(row));
    return row;
}

static AdwComboRow *scope_row(AdwPreferencesGroup *group, IocWindow *self, Request *r)
{
    g_autofree char *whole = g_strdup_printf("Whole notebook · %u %s", r->count, r->count == 1 ? "cell" : "cells");
    g_autofree char *selection = NULL, *section = NULL;
    r->active = self->selected;
    if (gtk_bitset_contains(self->selection, r->active) && gtk_bitset_get_maximum(self->selection) < r->count) {
        r->members = gtk_bitset_copy(self->selection);
        guint n = gtk_bitset_get_size(r->members);
        selection = g_strdup_printf("Selected cells · %u of %u", n, r->count);
        if (ioc_outline_section(self, r->active, &r->first, &r->end))
            section = r->end == r->first + 1 ? g_strdup_printf("Current section · Cell %u", r->end) :
                      g_strdup_printf("Current section · Cells %u–%u", r->first + 1, r->end);
    }
    const char *labels[] = { whole, selection, section, NULL };
    AdwComboRow *row = combo(group, "Scope", labels);
    adw_combo_row_set_use_subtitle(row, TRUE);
    return row;
}

static AdwEntryRow *entry(AdwPreferencesGroup *group, const char *title)
{
    AdwEntryRow *row = ADW_ENTRY_ROW(adw_entry_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_entry_row_set_max_length(row, 128);
    adw_entry_row_set_activates_default(row, TRUE);
    adw_preferences_group_add(group, GTK_WIDGET(row));
    return row;
}

static char *single_line(AdwEntryRow *row)
{
    const char *text = gtk_editable_get_text(GTK_EDITABLE(row));
    g_autoptr(GString) line = g_string_new(NULL);
    gsize end = 0;
    for (const char *p = text; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029)
            c = ' ';
        if (!line->len && g_unichar_isspace(c))
            continue;
        g_string_append_unichar(line, c);
        if (!g_unichar_isspace(c))
            end = line->len;
    }
    return end ? g_strndup(line->str, end) : NULL;
}

static void format_changed(AdwComboRow *row, GParamSpec *spec, GtkWidget *paper)
{
    (void)spec;
    gtk_widget_set_visible(paper, adw_combo_row_get_selected(row) == IOC_REPORT_PDF);
}

static void submit(GtkButton *button, AdwDialog *dialog)
{
    (void)button;
    Form *form = g_object_get_data(G_OBJECT(dialog), "report-form");
    g_autoptr(Request) r = g_object_steal_data(G_OBJECT(dialog), "report-request");
    if (!r)
        return;
    g_autoptr(IocWindow) self = g_weak_ref_get(&r->window);
    if (!self || self->picker || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)) != dialog)
        return;
    r->scope = adw_combo_row_get_selected(form->scope);
    if (!current(self, r)) {
        adw_dialog_close(dialog);
        notify(self, "Notebook or selection changed. Export the report again.");
        return;
    }
    IocReportOptions *options = &r->job.options;
    options->format = adw_combo_row_get_selected(form->format);
    options->content = adw_combo_row_get_selected(form->content);
    options->title = single_line(form->title);
    options->author = single_line(form->author);
    if (options->format == IOC_REPORT_PDF) {
        adw_spin_row_update(form->margin);
        options->paper = adw_combo_row_get_selected(form->paper);
        options->landscape = adw_switch_row_get_active(form->landscape);
        options->margin_mm = adw_spin_row_get_value(form->margin);
    }
    choose(self, g_steal_pointer(&r), dialog);
}

void ioc_report_dialog(IocWindow *self)
{
    Request *r = request_new(self);
    if (!r)
        return;
    AdwDialog *dialog = adw_dialog_new();
    Form *form = g_new0(Form, 1);
    g_object_set_data_full(G_OBJECT(dialog), "report-form", form, g_free);
    g_object_set_data_full(G_OBJECT(dialog), "report-request", r, (GDestroyNotify)request_free);
    adw_dialog_set_title(dialog, "Export Report");
    adw_dialog_set_content_width(dialog, 440);
    adw_dialog_set_content_height(dialog, 640);
    AdwToolbarView *view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_dialog_set_child(dialog, GTK_WIDGET(view));
    AdwHeaderBar *bar = ADW_HEADER_BAR(adw_header_bar_new());
    adw_header_bar_set_show_start_title_buttons(bar, FALSE);
    adw_header_bar_set_show_end_title_buttons(bar, FALSE);
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    g_signal_connect_object(cancel, "clicked", G_CALLBACK(adw_dialog_close), dialog, G_CONNECT_SWAPPED);
    adw_header_bar_pack_start(bar, cancel);
    GtkWidget *next = gtk_button_new_with_mnemonic("_Export…");
    gtk_widget_add_css_class(next, "suggested-action");
    g_signal_connect_object(next, "clicked", G_CALLBACK(submit), dialog, 0);
    adw_header_bar_pack_end(bar, next);
    adw_toolbar_view_add_top_bar(view, GTK_WIDGET(bar));
    adw_dialog_set_default_widget(dialog, next);

    AdwPreferencesPage *page = ADW_PREFERENCES_PAGE(adw_preferences_page_new());
    adw_toolbar_view_set_content(view, GTK_WIDGET(page));
    AdwPreferencesGroup *report = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_page_add(page, report);
    form->format = combo(report, "Format", (const char *[]){ "PDF", "HTML", NULL });
    form->content = combo(report, "Content", (const char *[]){ "With code", "Without code", "Results only", NULL });
    form->scope = scope_row(report, self, r);

    AdwPreferencesGroup *details = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(details, "Report Details");
    adw_preferences_group_set_description(details, "Optional. Leave the title blank to use the notebook name.");
    adw_preferences_page_add(page, details);
    form->title = entry(details, "Title");
    form->author = entry(details, "Author");

    AdwPreferencesGroup *paper = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(paper, "Page Setup");
    adw_preferences_page_add(page, paper);
    form->paper = combo(paper, "Paper size", (const char *[]){ "A4", "Letter", NULL });
    form->landscape = ADW_SWITCH_ROW(adw_switch_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(form->landscape), "Landscape");
    adw_preferences_group_add(paper, GTK_WIDGET(form->landscape));
    form->margin = ADW_SPIN_ROW(adw_spin_row_new_with_range(10, 35, 1));
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(form->margin), "Margins (mm)");
    adw_spin_row_set_snap_to_ticks(form->margin, TRUE);
    adw_spin_row_set_value(form->margin, 20);
    adw_preferences_group_add(paper, GTK_WIDGET(form->margin));
    g_signal_connect_object(form->format, "notify::selected", G_CALLBACK(format_changed), paper, 0);
    adw_dialog_set_focus(dialog, GTK_WIDGET(form->format));
    adw_dialog_present(dialog, GTK_WIDGET(self));
}
