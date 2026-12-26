#include "presentation.h"
#include "image.h"
#include "results.h"
#include "storage.h"

#include <string.h>

/* Literal source, never an active document. In particular don't publish
 * notebook Markdown (which can contain HTML), TeX or CSV as executable input. */
typedef struct {
    const char *mime, *name, *suffix;
    gboolean image;
} Format;

static const Format formats[] = {
    { NULL, "Text", "txt", FALSE },
    { "text/plain", "Plain Text", "txt", FALSE },
    { "application/json", "JSON", "json", FALSE },
    { "text/markdown", "Markdown Source", "txt", FALSE },
    { "text/csv", "CSV Source", "txt", FALSE },
    { "text/latex", "LaTeX Source", "txt", FALSE },
    { "image/png", "PNG", "png", TRUE },
    { "image/apng", "Animated PNG", "apng", TRUE },
    { "image/jpeg", "JPEG", "jpg", TRUE },
    { "image/gif", "GIF", "gif", TRUE },
};

static const Format *format_for(const char *mime)
{
    for (guint i = 0; i < G_N_ELEMENTS(formats); i++)
        if (!g_strcmp0(mime, formats[i].mime))
            return &formats[i];
    return NULL;
}


gboolean ioc_presentation_write(GFile *file, const char *mime, GBytes *bytes, GError **error)
{
    const Format *format = format_for(mime);
    g_autofree char *path = g_file_is_native(file) ? g_file_get_path(file) : NULL;
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!format || !dot || (g_ascii_strcasecmp(dot + 1, format->suffix) &&
        !(g_str_equal(format->suffix, "jpg") && !g_ascii_strcasecmp(dot, ".jpeg")) &&
        !(g_str_equal(format->suffix, "apng") && !g_ascii_strcasecmp(dot, ".png")))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a new local file ending in .%s.",
                    format ? format->suffix : "txt");
        return FALSE;
    }
    return ioc_create_bytes(path, bytes, error) == IOC_WRITE_PUBLISHED;
}

typedef struct {
    GtkWidget *card;  /* Weak. No cell, JSON or result widget survives a callback. */
    guint index;
    guint64 revision;
    GtkSpinButton *output;
    GtkLabel *kind, *info;
    GtkDropDown *format;
    GtkWidget *selector, *inline_button, *automatic, *copy, *save, *scroll;
    GtkTextBuffer *buffer;
    AdwStatusPage *notice;
    const Format *choices[G_N_ELEMENTS(formats)];
    const Format *selected;
    GBytes *bytes;
    GCancellable *picker;
    gboolean changing, closed;
} Options;

static void options_free(gpointer data)
{
    Options *o = data;
    if (o->card)
        g_object_remove_weak_pointer(G_OBJECT(o->card), (gpointer *)&o->card);
    if (o->picker)
        g_cancellable_cancel(o->picker);
    g_clear_object(&o->picker);
    g_clear_pointer(&o->bytes, g_bytes_unref);
    g_free(o);
}

static void closed(AdwDialog *dialog, Options *o)
{
    (void)dialog;
    o->closed = TRUE;
    if (o->picker)
        g_cancellable_cancel(o->picker);
}

static GtkWidget *selected_card(IocWindow *self)
{
    if (!self->book || !self->execution || !self->rows || self->selected >= self->rows->len ||
        gtk_bitset_get_size(self->selection) != 1)
        return NULL;
    GtkWidget *card = g_ptr_array_index(self->rows, self->selected);
    IocCell *cell = ioc_notebook_cell(self->book, self->selected);
    return ioc_cell_output_count(cell) && !ioc_execution_pending(self, card) ? card : NULL;
}

static gboolean current(Options *o, IocWindow *self)
{
    return !o->closed && o->card && o->index == self->selected && o->card == selected_card(self) &&
           o->revision == ioc_cell_revision(ioc_notebook_cell(self->book, o->index));
}

static IocWindow *owner(AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    GtkRoot *root = o->card ? gtk_widget_get_root(o->card) : NULL;
    if (!IOC_IS_WINDOW(root) || !current(o, IOC_WINDOW(root)) ||
        adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(root)) != dialog)
        return NULL;
    return IOC_WINDOW(root);
}

static guint ordinal(Options *o)
{
    return gtk_spin_button_get_value_as_int(o->output) - 1;
}

static void copied(GtkButton *button, AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    if (!owner(dialog) || !o->bytes || o->selected->image)
        return;
    gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), g_bytes_get_data(o->bytes, NULL));
    gtk_label_set_text(o->info, "Text copied");
    gtk_accessible_announce(GTK_ACCESSIBLE(dialog), "Text copied", GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

typedef struct {
    GWeakRef dialog;
    GFile *file;
    const Format *format;
    GBytes *bytes;
} Save;

static void save_free(gpointer data)
{
    Save *job = data;
    g_weak_ref_clear(&job->dialog);
    g_clear_object(&job->file);
    g_bytes_unref(job->bytes);
    g_free(job);
}

static void write_output(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Save *job = data;
    GError *error = NULL;
    if (ioc_presentation_write(job->file, job->format->mime, job->bytes, &error))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error);
}

static void written(GObject *app, GAsyncResult *result, gpointer data)
{
    Save *job = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(AdwDialog) dialog = g_weak_ref_get(&job->dialog);
    IocWindow *window = dialog ? owner(dialog) : NULL;
    if (!g_task_propagate_boolean(G_TASK(result), &error)) {
        if (window)
            ioc_window_error(window, "Cannot Save Output", error->message);
        else
            g_printerr("Cannot save output: %s\n", error->message);
    } else if (window) {
        Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
        if (o->bytes == job->bytes)
            gtk_label_set_text(o->info, "Output saved");
    }
    g_application_release(G_APPLICATION(app));
}

static void chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    Save *job = data;
    g_autoptr(AdwDialog) dialog = g_weak_ref_get(&job->dialog);
    g_autoptr(GError) error = NULL;
    job->file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    IocWindow *window = dialog ? owner(dialog) : NULL;
    Options *o = dialog ? g_object_get_data(G_OBJECT(dialog), "output-options") : NULL;
    GtkApplication *app = window ? gtk_window_get_application(GTK_WINDOW(window)) : NULL;
    if (o)
        g_clear_object(&o->picker);
    if (!app || !o || !job->file || job->bytes != o->bytes) {
        if (app && error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            ioc_window_error(window, "Cannot Save Output", error->message);
        save_free(job);
        return;
    }
    /* Only an explicitly confirmed, immutable snapshot may outlive the dialog. */
    g_application_hold(G_APPLICATION(app));
    g_autoptr(GTask) task = g_task_new(app, NULL, written, job);
    g_task_set_task_data(task, job, save_free);
    g_task_run_in_thread(task, write_output);
}

static void save_as(GtkButton *button, AdwDialog *dialog)
{
    (void)button;
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    IocWindow *window = owner(dialog);
    if (!window || !o->bytes || o->picker)
        return;
    Save *job = g_new0(Save, 1);
    g_weak_ref_init(&job->dialog, dialog);
    job->bytes = g_bytes_ref(o->bytes);
    job->format = o->selected;
    g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new();
    gtk_file_dialog_set_title(chooser, "Save Output to a New File");
    g_autofree char *name = g_strdup_printf("Cell-%u-Output-%u.%s", o->index + 1, ordinal(o) + 1, job->format->suffix);
    gtk_file_dialog_set_initial_name(chooser, name);
    o->picker = g_cancellable_new();
    gtk_file_dialog_save(chooser, GTK_WINDOW(window), o->picker, chosen, job);
}

static void apply(GtkWidget *button, AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    IocWindow *window = owner(dialog);
    gboolean automatic = button == o->automatic;
    if (!window || (!automatic && (!o->bytes || !o->selected->mime)))
        return;
    const char *mime = automatic ? NULL : o->selected->mime;
    const char *text = automatic || o->selected->image ? NULL : g_bytes_get_data(o->bytes, NULL);
    IocCell *cell = ioc_notebook_cell(window->book, o->index);
    if (ioc_results_present(o->card, cell, ordinal(o), mime, text)) {
        if (g_object_get_data(G_OBJECT(o->card), "show-outputs"))
            ioc_editor_show_outputs(window, o->index);
        adw_dialog_close(dialog);
    } else {
        gtk_label_set_text(o->info, "This output is no longer available inline.");
    }
}

static void show_format(AdwDialog *dialog, yyjson_val *output)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    guint index = gtk_drop_down_get_selected(o->format);
    const Format *format = index < G_N_ELEMENTS(o->choices) ? o->choices[index] : NULL;
    yyjson_val *data = yyjson_obj_get(output, "data");
    o->selected = format;
    g_clear_pointer(&o->bytes, g_bytes_unref);
    const char *text = NULL;
    if (format && format->image) {
        o->bytes = ioc_image_bytes(data, format->mime);
    } else if (format) {
        char *full = ioc_output_read_text(output, format->mime);
        if (full) {
            text = full;
            o->bytes = g_bytes_new_take(full, strlen(full));
        }
    }
    gtk_text_buffer_set_text(o->buffer, text ? text : "", -1);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(o->scroll)), 0);
    gtk_widget_set_visible(o->scroll, text != NULL);
    gtk_widget_set_visible(GTK_WIDGET(o->notice), !text);
    gtk_widget_set_visible(o->copy, text != NULL);
    gtk_widget_set_sensitive(o->save, o->bytes != NULL);
    gtk_widget_set_tooltip_text(o->save, !o->bytes ? NULL : format->image ? "Save the original image to a new file" :
                                "Save the displayed text without terminal formatting to a new file");
    if (!text) {
        adw_status_page_set_icon_name(o->notice, o->bytes ? "image-x-generic-symbolic" : "dialog-information-symbolic");
        adw_status_page_set_title(o->notice, o->bytes ? format->name : "No Preview Available");
        adw_status_page_set_description(o->notice, o->bytes ? "Save the original image without converting it." :
            !format ? "This output has no supported text or raster image." :
            format->image ? "The image is invalid or exceeds the 16 MiB encoded limit." :
            "The text is invalid or exceeds the reader limit (1 MiB, 64 JSON levels).");
    }
    g_autofree char *size = o->bytes ? g_format_size_full(g_bytes_get_size(o->bytes), G_FORMAT_SIZE_IEC_UNITS) : NULL;
    g_autofree char *info = size ? g_strdup_printf("%s · %s", format->name, size) : NULL;
    gtk_label_set_text(o->info, info ? info : "");
    const char *current_mime = NULL;
    gboolean adjustable = format && format->mime && ioc_results_choice(o->card, ordinal(o), &current_mime);
    gboolean multiple = gtk_widget_get_visible(GTK_WIDGET(o->format));
    gboolean switchable = adjustable && (multiple || current_mime || yyjson_obj_get(data, "image/svg+xml") ||
                                           yyjson_obj_get(data, "text/latex"));
    gtk_widget_set_visible(o->selector, multiple || switchable);
    gtk_widget_set_visible(o->automatic, switchable);
    gtk_widget_set_sensitive(o->automatic, current_mime != NULL);
    gtk_widget_set_visible(o->inline_button, switchable);
    gtk_widget_set_sensitive(o->inline_button, switchable && o->bytes && g_strcmp0(current_mime, format->mime));
}

static void format_changed(GtkDropDown *drop, GParamSpec *spec, AdwDialog *dialog)
{
    (void)drop;
    (void)spec;
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    IocWindow *window = owner(dialog);
    if (window && !o->changing) {
        IocCell *cell = ioc_notebook_cell(window->book, o->index);
        show_format(dialog, yyjson_arr_get(ioc_cell_outputs(cell), ordinal(o)));
    }
}

static void show_output(AdwDialog *dialog, IocCell *cell)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    yyjson_val *output = yyjson_arr_get(ioc_cell_outputs(cell), ordinal(o));
    yyjson_val *type = yyjson_obj_get(output, "output_type");
    gboolean stream = yyjson_equals_str(type, "stream"), error = yyjson_equals_str(type, "error");
    gboolean result = yyjson_equals_str(type, "execute_result");
    const char *kind = stream ? (yyjson_equals_str(yyjson_obj_get(output, "name"), "stderr") ?
                                 "Standard error" : "Standard output") :
                       error ? "Error" : result ? "Result" : "Display";
    g_autofree char *caption = g_strdup_printf("of %u · %s", ioc_cell_output_count(cell), kind);
    gtk_label_set_text(o->kind, ioc_cell_output_count(cell) > 1 ? caption : kind);
    g_autoptr(GtkStringList) list = gtk_string_list_new(NULL);
    guint n = 0, selected = 0;
    if (stream || error) {
        o->choices[n++] = &formats[0];
        gtk_string_list_append(list, formats[0].name);
    } else if (result || yyjson_equals_str(type, "display_data")) {
        const char *choice;
        ioc_results_choice(o->card, ordinal(o), &choice);
        yyjson_val *data = yyjson_obj_get(output, "data");
        for (guint i = 1; i < G_N_ELEMENTS(formats); i++) {
            if (!yyjson_obj_get(data, formats[i].mime))
                continue;
            if (!g_strcmp0(choice, formats[i].mime))
                selected = n;
            gtk_string_list_append(list, formats[i].name);
            o->choices[n++] = &formats[i];
        }
    }
    o->changing = TRUE;
    gtk_drop_down_set_model(o->format, G_LIST_MODEL(list));
    gtk_drop_down_set_selected(o->format, n ? selected : GTK_INVALID_LIST_POSITION);
    gtk_widget_set_visible(GTK_WIDGET(o->format), n > 1);
    o->changing = FALSE;
    show_format(dialog, output);
}

static void output_changed(GtkSpinButton *spin, AdwDialog *dialog)
{
    (void)spin;
    IocWindow *window = owner(dialog);
    if (window)
        show_output(dialog, ioc_notebook_cell(window->book, window->selected));
}

static GtkWidget *button(GtkBox *box, const char *label, GCallback callback, AdwDialog *dialog)
{
    GtkWidget *widget = gtk_button_new_with_label(label);
    g_signal_connect_object(widget, "clicked", callback, dialog, 0);
    gtk_box_append(box, widget);
    return widget;
}

static void open_options(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    GtkWidget *card = selected_card(self);
    if (!card || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)))
        return;
    IocCell *cell = ioc_notebook_cell(self->book, self->selected);
    guint count = ioc_cell_output_count(cell);
    AdwDialog *dialog = adw_dialog_new();
    Options *o = g_new0(Options, 1);
    o->card = card;
    g_object_add_weak_pointer(G_OBJECT(card), (gpointer *)&o->card);
    o->index = self->selected;
    o->revision = ioc_cell_revision(cell);
    g_object_set_data_full(G_OBJECT(dialog), "output-options", o, options_free);
    g_signal_connect(dialog, "closed", G_CALLBACK(closed), o);
    adw_dialog_set_title(dialog, "Output Options");
    adw_dialog_set_content_width(dialog, 600);
    adw_dialog_set_content_height(dialog, 480);
    AdwToolbarView *layout = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    AdwHeaderBar *header = ADW_HEADER_BAR(adw_header_bar_new());
    g_autofree char *subtitle = g_strdup_printf("Cell %u", o->index + 1);
    adw_header_bar_set_title_widget(header, adw_window_title_new("Output Options", subtitle));
    adw_toolbar_view_add_top_bar(layout, GTK_WIDGET(header));
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    g_object_set(body, "margin-start", 18, "margin-end", 18, "margin-bottom", 18, "margin-top", 6, NULL);
    adw_toolbar_view_set_content(layout, body);
    adw_dialog_set_child(dialog, GTK_WIDGET(layout));

    GtkBox *row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(row));
    GtkWidget *label = gtk_label_new("Output");
    gtk_widget_set_visible(label, count > 1);
    gtk_box_append(row, label);
    o->output = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(1, count, 1));
    gtk_widget_set_visible(GTK_WIDGET(o->output), count > 1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(o->output), GTK_ACCESSIBLE_PROPERTY_LABEL, "Output number", -1);
    gtk_box_append(row, GTK_WIDGET(o->output));
    o->kind = GTK_LABEL(gtk_label_new(NULL));
    gtk_box_append(row, GTK_WIDGET(o->kind));
    g_signal_connect_object(o->output, "value-changed", G_CALLBACK(output_changed), dialog, 0);

    row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(row));
    o->selector = GTK_WIDGET(row);
    o->format = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
    gtk_accessible_update_property(GTK_ACCESSIBLE(o->format), GTK_ACCESSIBLE_PROPERTY_LABEL, "Representation", -1);
    gtk_box_append(row, GTK_WIDGET(o->format));
    g_signal_connect_object(o->format, "notify::selected", G_CALLBACK(format_changed), dialog, 0);
    o->inline_button = button(row, "Show Inline", G_CALLBACK(apply), dialog);
    gtk_widget_set_tooltip_text(o->inline_button, "Change the notebook preview without changing the saved output");
    o->automatic = button(row, "Automatic", G_CALLBACK(apply), dialog);
    gtk_widget_set_tooltip_text(o->automatic, "Restore automatic presentation");

    o->scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(o->scroll, "frame");
    gtk_widget_set_vexpand(o->scroll, TRUE);
    GtkWidget *view = gtk_text_view_new();
    /* Word wrapping repeatedly scans the remainder of an unbroken log line. */
    g_object_set(view, "editable", FALSE, "accepts-tab", FALSE, "monospace", TRUE,
                 "im-module", "gtk-im-context-none", "wrap-mode", GTK_WRAP_CHAR,
                 "top-margin", 10, "bottom-margin", 10, "left-margin", 10, "right-margin", 10, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, "Full output text", -1);
    o->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_text_buffer_set_enable_undo(o->buffer, FALSE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(o->scroll), view);
    gtk_box_append(GTK_BOX(body), o->scroll);
    o->notice = ADW_STATUS_PAGE(adw_status_page_new());
    gtk_widget_set_vexpand(GTK_WIDGET(o->notice), TRUE);
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(o->notice));
    row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(row));
    o->info = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(o->info, 0);
    gtk_label_set_wrap(o->info, TRUE);
    gtk_widget_set_hexpand(GTK_WIDGET(o->info), TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(o->info), "dim-label");
    gtk_box_append(row, GTK_WIDGET(o->info));
    o->copy = button(row, "Copy Text", G_CALLBACK(copied), dialog);
    o->save = button(row, "Save As…", G_CALLBACK(save_as), dialog);
    gtk_widget_add_css_class(o->save, "suggested-action");
    show_output(dialog, cell);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

void ioc_presentation_setup(IocWindow *self)
{
    const GActionEntry entries[] = { { .name = "output-options", .activate = open_options } };
    g_action_map_add_action_entries(G_ACTION_MAP(self), entries, G_N_ELEMENTS(entries), self);
}

void ioc_presentation_update(IocWindow *self, gboolean ready)
{
    ioc_window_enable(self, "output-options", ready && selected_card(self));
    AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self));
    Options *o = dialog ? g_object_get_data(G_OBJECT(dialog), "output-options") : NULL;
    if (o && !o->closed && !current(o, self))
        adw_dialog_close(dialog);
}
