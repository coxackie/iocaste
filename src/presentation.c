#include "presentation.h"
#include "image.h"
#include "html-view.h"
#include "results.h"
#include "storage.h"
#include "table-view.h"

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
    { IOC_TABLE_MIME, "Data Resource JSON", "json", FALSE },
    { "text/markdown", "Markdown Source", "txt", FALSE },
    { "text/csv", "CSV Source", "txt", FALSE },
    { "text/latex", "LaTeX Source", "txt", FALSE },
    { "image/png", "PNG", "png", TRUE },
    { "image/apng", "Animated PNG", "apng", TRUE },
    { "image/jpeg", "JPEG", "jpg", TRUE },
    { "image/gif", "GIF", "gif", TRUE },
};

/* Views aren't file formats: neither CSV nor HTML is exported as active content. */
static const Format rich = { "text/html", "HTML Preview", NULL, FALSE };
static const Format tables[] = {
    [IOC_TABLE_RESOURCE] = { IOC_TABLE_MIME, "Table", NULL, FALSE },
    [IOC_TABLE_CSV] = { "text/csv", "CSV Table", NULL, FALSE },
    [IOC_TABLE_HTML] = { "text/html", "Table Preview (HTML)", NULL, FALSE },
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
    return ioc_write_bytes(path, bytes, NULL, error) == IOC_WRITE_PUBLISHED;
}

typedef struct {
    int start, end;  /* Character offsets in the reader, not UTF-8 byte offsets. */
} Match;

typedef struct {
    GtkWidget *card;  /* Weak. No cell, JSON or result widget survives a callback. */
    guint index;
    guint64 revision;
    GtkSpinButton *output;
    GtkLabel *kind, *info;
    GtkDropDown *format;
    GtkWidget *selector, *inline_button, *automatic, *copy, *save, *scroll;
    GtkTextView *view;
    GtkTextBuffer *buffer;
    GtkEntry *query;
    GtkLabel *count;
    GtkWidget *previous, *next;
    GArray *matches;
    guint match;
    gulong on_map;
    AdwStatusPage *notice;
    GtkWidget *preview, *actions;
    GPtrArray *html;
    const Format *choices[G_N_ELEMENTS(formats) + G_N_ELEMENTS(tables)];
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
    g_array_unref(o->matches);
    g_clear_pointer(&o->bytes, g_bytes_unref);
    g_clear_pointer(&o->html, g_ptr_array_unref);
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

/* Like notebook Find, match whole case expansions only (ß → ss). Search the
 * bounded string once, not the rest of a long GtkTextBuffer line per hit. */
static gboolean search_text(const char *text, const char *query, GArray *matches)
{
    gboolean ascii = g_str_is_ascii(text);
    g_autofree char *needle = g_utf8_casefold(query, -1);
    g_autofree char *folded = ascii ? g_ascii_strdown(text, -1) : g_utf8_casefold(text, -1);
    const char *hit = strstr(folded, needle);
    if (!hit)
        return FALSE;
    g_autofree int *offsets = NULL;
    if (!ascii) {
        offsets = g_new(int, strlen(folded) + 1);
        int offset = 0;
        gsize byte = 0;
        offsets[0] = 0;
        for (const char *p = text; *p; p = g_utf8_next_char(p)) {
            if ((guchar)*p >= 0x80) {
                g_autofree char *part = g_utf8_casefold(p, g_utf8_next_char(p) - p);
                for (gsize i = 1; part[i]; i++)
                    offsets[++byte] = -1;
            }
            offsets[++byte] = ++offset;
        }
    }
    gsize length = strlen(needle);
    while (hit) {
        int start = hit - folded, end = start + length;
        Match m = {offsets ? offsets[start] : start, offsets ? offsets[end] : end};
        if (m.start < 0 || m.end < 0) {
            hit = strstr(hit + 1, needle);
            continue;
        }
        if (!matches)
            return TRUE;
        g_array_append_val(matches, m);
        hit = strstr(hit + length, needle);
    }
    return matches && matches->len;
}

static void search_status(Options *o, const char *status)
{
    gtk_widget_set_sensitive(o->previous, o->matches->len != 0);
    gtk_widget_set_sensitive(o->next, o->matches->len != 0);
    gtk_label_set_text(o->count, status);
    if (*status && gtk_widget_get_mapped(GTK_WIDGET(o->count)))
        gtk_accessible_announce(GTK_ACCESSIBLE(o->count), status, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

static void reveal_match(GtkTextView *view, AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    g_clear_signal_handler(&o->on_map, view);
    if (o->matches->len && owner(dialog))
        gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(o->buffer), 0, TRUE, 0, 0.5);
}

static void show_match(AdwDialog *dialog, guint index)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    o->match = index;
    Match m = g_array_index(o->matches, Match, index);
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_offset(o->buffer, &start, m.start);
    gtk_text_buffer_get_iter_at_offset(o->buffer, &end, m.end);
    gtk_text_buffer_select_range(o->buffer, &start, &end);
    /* The initial search can run before the reader has a viewport. */
    if (gtk_widget_get_mapped(GTK_WIDGET(o->view)))
        reveal_match(o->view, dialog);
    else if (!o->on_map)
        o->on_map = g_signal_connect_object(o->view, "map", G_CALLBACK(reveal_match), dialog, 0);
    g_autofree char *status = g_strdup_printf("%u of %u", index + 1, o->matches->len);
    search_status(o, status);
}

static void query_changed(GtkEditable *entry, AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    if (o->changing || !owner(dialog) || !gtk_widget_get_sensitive(GTK_WIDGET(entry)))
        return;
    const char *query = gtk_editable_get_text(entry);
    g_array_set_size(o->matches, 0);
    if (*query && search_text(g_bytes_get_data(o->bytes, NULL), query, o->matches)) {
        show_match(dialog, 0);
    } else {
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark(o->buffer, &cursor, gtk_text_buffer_get_insert(o->buffer));
        gtk_text_buffer_place_cursor(o->buffer, &cursor);
        search_status(o, *query ? "No matches" : "");
    }
}

static void step_match(GtkWidget *widget, AdwDialog *dialog)
{
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    guint n = o->matches->len;
    if (owner(dialog) && n)
        show_match(dialog, (o->match + (widget == o->previous ? n - 1 : 1)) % n);
}

static gboolean search_key(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, AdwDialog *dialog)
{
    (void)keys;
    (void)code;
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    if (!owner(dialog) || !gtk_widget_get_sensitive(GTK_WIDGET(o->query)))
        return FALSE;
    state &= gtk_accelerator_get_default_mod_mask();
    if (key == GDK_KEY_f && state == GDK_CONTROL_MASK) {
        gtk_widget_grab_focus(GTK_WIDGET(o->query));
        gtk_editable_select_region(GTK_EDITABLE(o->query), 0, -1);
        return TRUE;
    }
    GtkWidget *focus = adw_dialog_get_focus(dialog);
    gboolean reverse = state == GDK_SHIFT_MASK && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter) &&
                       focus && (focus == GTK_WIDGET(o->query) || gtk_widget_is_ancestor(focus, GTK_WIDGET(o->query)));
    if (reverse || (key == GDK_KEY_F3 && (!state || state == GDK_SHIFT_MASK))) {
        step_match(state ? o->previous : o->next, dialog);
        return TRUE;
    }
    return FALSE;
}

static void show_format(AdwDialog *dialog, yyjson_val *output, IocTable *initial)
{
    /* A search can select a literal alternative instead of the proposed grid. */
    g_autoptr(IocTable) table = initial;
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    guint index = gtk_drop_down_get_selected(o->format);
    const Format *format = index < G_N_ELEMENTS(o->choices) ? o->choices[index] : NULL;
    yyjson_val *data = yyjson_obj_get(output, "data");
    o->selected = format;
    g_clear_pointer(&o->bytes, g_bytes_unref);
    if (o->preview) {
        gtk_box_remove(GTK_BOX(gtk_widget_get_parent(o->preview)), o->preview);
        o->preview = NULL;
    }
    gboolean view = format && !format->suffix;
    const char *text = NULL;
    if (view) {
        if (format == &rich) {
            o->preview = ioc_html_view_new(o->html);
        } else {
            if (!table)
                table = format == &tables[IOC_TABLE_HTML] ? ioc_html_table(o->html) :
                        ioc_table_parse(ioc_table_data(output), format - tables);
            if (table)
                o->preview = ioc_table_view_new(g_steal_pointer(&table));
        }
        if (o->preview)
            gtk_box_insert_child_after(GTK_BOX(gtk_widget_get_parent(o->scroll)), o->preview, o->scroll);
    } else if (format && format->image) {
        o->bytes = ioc_image_bytes(data, format->mime);
    } else if (format) {
        char *full = ioc_output_read_text(output, format->mime);
        if (full) {
            text = full;
            o->bytes = g_bytes_new_take(full, strlen(full));
        }
    }
    o->changing = TRUE;
    gtk_editable_set_text(GTK_EDITABLE(o->query), "");
    o->changing = FALSE;
    g_array_set_size(o->matches, 0);
    gtk_widget_set_sensitive(GTK_WIDGET(o->query), text != NULL);
    gtk_widget_set_visible(gtk_widget_get_parent(GTK_WIDGET(o->query)), !o->preview && !(format && format->image));
    search_status(o, text ? "" : "Find unavailable");
    gtk_text_buffer_set_text(o->buffer, text ? text : "", -1);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(o->buffer, &start);
    gtk_text_buffer_place_cursor(o->buffer, &start);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(o->scroll)), 0);
    gtk_widget_set_visible(o->scroll, text != NULL);
    gtk_widget_set_visible(GTK_WIDGET(o->notice), !text && !o->preview);
    gtk_widget_set_visible(o->actions, !view);
    gtk_widget_set_visible(o->copy, text != NULL);
    gtk_widget_set_sensitive(o->save, o->bytes != NULL);
    gtk_widget_set_tooltip_text(o->save, !o->bytes ? NULL : format->image ? "Save the original image to a new file" :
                                "Save the displayed text without terminal formatting to a new file");
    if (!text && !o->preview) {
        adw_status_page_set_icon_name(o->notice, o->bytes ? "image-x-generic-symbolic" : "dialog-information-symbolic");
        adw_status_page_set_title(o->notice, o->bytes ? format->name : "No Preview Available");
        adw_status_page_set_description(o->notice, o->bytes ? "Save the original image without converting it." :
            !format ? "This output has no supported representation." :
            view ? "This table is invalid or exceeds the preview limits." :
            format->image ? "The image is invalid or exceeds the 16 MiB encoded limit." :
            "The text is invalid or exceeds the reader limit (1 MiB, 64 JSON levels).");
    }
    g_autofree char *size = o->bytes ? g_format_size_full(g_bytes_get_size(o->bytes), G_FORMAT_SIZE_IEC_UNITS) : NULL;
    g_autofree char *info = size ? g_strdup_printf("%s · %s", format->name, size) : NULL;
    gtk_label_set_text(o->info, info ? info : "");
    const char *current_mime = NULL;
    gboolean adjustable = !view && format && format->mime && ioc_results_choice(o->card, ordinal(o), &current_mime);
    gboolean multiple = gtk_widget_get_visible(GTK_WIDGET(o->format));
    gboolean switchable = adjustable && (multiple || current_mime || yyjson_obj_get(data, "image/svg+xml") ||
                                           yyjson_obj_get(data, "text/latex"));
    gtk_widget_set_visible(o->selector, multiple || switchable);
    gtk_widget_set_visible(o->automatic, switchable);
    gtk_widget_set_sensitive(o->automatic, current_mime != NULL);
    gtk_widget_set_visible(o->inline_button, switchable);
    gtk_widget_set_sensitive(o->inline_button, switchable && o->bytes && g_strcmp0(current_mime, format->mime));
    /* The grid's natural height settles after GTK binds the visible rows. */
    adw_dialog_set_follows_content_size(dialog, o->preview && format != &rich);
}

static void format_changed(GtkDropDown *drop, GParamSpec *spec, AdwDialog *dialog)
{
    (void)drop;
    (void)spec;
    Options *o = g_object_get_data(G_OBJECT(dialog), "output-options");
    IocWindow *window = owner(dialog);
    if (window && !o->changing) {
        IocCell *cell = ioc_notebook_cell(window->book, o->index);
        show_format(dialog, yyjson_arr_get(ioc_cell_outputs(cell), ordinal(o)), NULL);
    }
}

/* Use reader order, independent of the saved key order or the inline choice.
 * Only literal formats participate, never rendered tables, HTML or images. */
static guint search_format(Options *o, yyjson_val *output, guint n, const char *query)
{
    guint first = GTK_INVALID_LIST_POSITION;
    for (guint i = 0; i < n; i++) {
        const Format *format = o->choices[i];
        if (format->image || !format->suffix)
            continue;
        g_autofree char *text = ioc_output_read_text(output, format->mime);
        if (!text)
            continue;
        if (search_text(text, query, NULL))
            return i;
        if (first == GTK_INVALID_LIST_POSITION)
            first = i;
    }
    return first == GTK_INVALID_LIST_POSITION ? 0 : first;
}

static void show_output(AdwDialog *dialog, IocCell *cell, gboolean prefer_table, const char *query)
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
    IocTable *initial = NULL;
    g_clear_pointer(&o->html, g_ptr_array_unref);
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
        if (!n || (!choice && n == 1 && g_str_equal(o->choices[0]->mime, IOC_TABLE_MIME)))
            prefer_table = TRUE;
        yyjson_val *bundle = ioc_table_data(output);
        o->html = ioc_html_parse(ioc_table_value(bundle, IOC_TABLE_HTML));
        for (guint i = 0; i < G_N_ELEMENTS(tables); i++) {
            g_autoptr(IocTable) table = i == IOC_TABLE_HTML ? ioc_html_table(o->html) : ioc_table_parse(bundle, i);
            if (!table) {
                if (i == IOC_TABLE_HTML && o->html) {
                    gtk_string_list_append(list, rich.name);
                    o->choices[n++] = &rich;
                }
                continue;
            }
            if (prefer_table && !initial) {
                selected = n;
                initial = g_steal_pointer(&table);
            }
            gtk_string_list_append(list, tables[i].name);
            o->choices[n++] = &tables[i];
        }
    }
    if (query && *query && n > 1)
        selected = search_format(o, output, n, query);
    o->changing = TRUE;
    gtk_drop_down_set_model(o->format, G_LIST_MODEL(list));
    gtk_drop_down_set_selected(o->format, n ? selected : GTK_INVALID_LIST_POSITION);
    gtk_widget_set_visible(GTK_WIDGET(o->format), n > 1);
    o->changing = FALSE;
    show_format(dialog, output, initial);
}

static void output_changed(GtkSpinButton *spin, AdwDialog *dialog)
{
    (void)spin;
    IocWindow *window = owner(dialog);
    if (window)
        show_output(dialog, ioc_notebook_cell(window->book, window->selected), FALSE, NULL);
}

static GtkWidget *button(GtkBox *box, const char *label, GCallback callback, AdwDialog *dialog)
{
    GtkWidget *widget = gtk_button_new_with_label(label);
    g_signal_connect_object(widget, "clicked", callback, dialog, 0);
    gtk_box_append(box, widget);
    return widget;
}

static void present_options(IocWindow *self, guint output, gboolean prefer_table, const char *query)
{
    GtkWidget *card = selected_card(self);
    if (!card || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)))
        return;
    IocCell *cell = ioc_notebook_cell(self->book, self->selected);
    guint count = ioc_cell_output_count(cell);
    if (output >= count)
        return;
    AdwDialog *dialog = adw_dialog_new();
    Options *o = g_new0(Options, 1);
    o->card = card;
    g_object_add_weak_pointer(G_OBJECT(card), (gpointer *)&o->card);
    o->index = self->selected;
    o->revision = ioc_cell_revision(cell);
    g_object_set_data_full(G_OBJECT(dialog), "output-options", o, options_free);
    g_signal_connect(dialog, "closed", G_CALLBACK(closed), o);
    adw_dialog_set_title(dialog, "Output Options");
    adw_dialog_set_content_width(dialog, 720);
    adw_dialog_set_content_height(dialog, 560);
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
    gtk_spin_button_set_value(o->output, output + 1);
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

    GtkBox *search = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(search));
    o->matches = g_array_new(FALSE, FALSE, sizeof(Match));
    o->query = GTK_ENTRY(gtk_entry_new());
    gtk_widget_set_hexpand(GTK_WIDGET(o->query), TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(o->query), 6);
    gtk_entry_set_placeholder_text(o->query, "Find in output");
    gtk_entry_set_icon_from_icon_name(o->query, GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    gtk_widget_set_tooltip_text(GTK_WIDGET(o->query), "Find literal text in this representation, ignoring case (Ctrl+F)");
    gtk_accessible_update_property(GTK_ACCESSIBLE(o->query), GTK_ACCESSIBLE_PROPERTY_LABEL, "Find in output",
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Control+f", -1);
    gtk_box_append(search, GTK_WIDGET(o->query));
    o->count = GTK_LABEL(gtk_label_new(NULL));
    gtk_box_append(search, GTK_WIDGET(o->count));
    o->previous = button(search, "Previous", G_CALLBACK(step_match), dialog);
    o->next = button(search, "Next", G_CALLBACK(step_match), dialog);
    gtk_widget_set_focus_on_click(o->previous, FALSE);
    gtk_widget_set_focus_on_click(o->next, FALSE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(o->previous), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous match",
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Shift+Enter Shift+F3", -1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(o->next), GTK_ACCESSIBLE_PROPERTY_LABEL, "Next match",
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Enter F3", -1);
    gtk_widget_set_tooltip_text(o->previous, "Previous match (Shift+Enter or Shift+F3)");
    gtk_widget_set_tooltip_text(o->next, "Next match (Enter or F3)");
    g_signal_connect_object(o->query, "changed", G_CALLBACK(query_changed), dialog, 0);
    g_signal_connect_object(o->query, "activate", G_CALLBACK(step_match), dialog, 0);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_object(keys, "key-pressed", G_CALLBACK(search_key), dialog, 0);
    gtk_widget_add_controller(GTK_WIDGET(dialog), keys);

    o->scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(o->scroll, "frame");
    gtk_widget_set_vexpand(o->scroll, TRUE);
    GtkWidget *view = gtk_text_view_new();
    /* Word wrapping repeatedly scans the remainder of an unbroken log line. */
    g_object_set(view, "editable", FALSE, "accepts-tab", FALSE, "monospace", TRUE,
                 "im-module", "gtk-im-context-none", "wrap-mode", GTK_WRAP_CHAR,
                 "top-margin", 10, "bottom-margin", 10, "left-margin", 10, "right-margin", 10, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, "Full output text", -1);
    o->view = GTK_TEXT_VIEW(view);
    o->buffer = gtk_text_view_get_buffer(o->view);
    gtk_text_buffer_set_enable_undo(o->buffer, FALSE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(o->scroll), view);
    gtk_box_append(GTK_BOX(body), o->scroll);
    o->notice = ADW_STATUS_PAGE(adw_status_page_new());
    gtk_widget_set_vexpand(GTK_WIDGET(o->notice), TRUE);
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(o->notice));
    row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(row));
    o->actions = GTK_WIDGET(row);
    o->info = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(o->info, 0);
    gtk_label_set_wrap(o->info, TRUE);
    gtk_widget_set_hexpand(GTK_WIDGET(o->info), TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(o->info), "dim-label");
    gtk_box_append(row, GTK_WIDGET(o->info));
    o->copy = button(row, "Copy Text", G_CALLBACK(copied), dialog);
    o->save = button(row, "Save As…", G_CALLBACK(save_as), dialog);
    gtk_widget_add_css_class(o->save, "suggested-action");
    show_output(dialog, cell, prefer_table, query);
    if (query) {
        gtk_widget_set_visible(GTK_WIDGET(search), TRUE);
        if (gtk_widget_get_sensitive(GTK_WIDGET(o->query)))
            adw_dialog_set_focus(dialog, GTK_WIDGET(o->query));
    }
    adw_dialog_present(dialog, GTK_WIDGET(self));
    if (query && *query)
        gtk_editable_set_text(GTK_EDITABLE(o->query), query);
}

void ioc_presentation_search(IocWindow *self, guint ordinal, const char *query)
{
    if (self->busy || self->picker || self->closing)
        return;
    /* Presenting a modal dialog can invalidate the notebook Find results. */
    g_autofree char *seed = g_strdup(query);
    present_options(self, ordinal, FALSE, seed);
}

static void open_options(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    present_options(data, 0, FALSE, NULL);
}

static void view_record(GtkWidget *button, GtkWidget *card)
{
    GtkRoot *root = gtk_widget_get_root(button);
    if (!IOC_IS_WINDOW(root) || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(root)))
        return;
    IocWindow *self = IOC_WINDOW(root);
    guint index;
    if (!self->book || !self->execution || !self->rows || !g_ptr_array_find(self->rows, card, &index))
        return;
    /* The previous fallback stays mounted while a same-ordinal replacement
     * decodes. The notebook already contains the next table, not this one. */
    GtkWidget *slot = button;
    while (slot && slot != card && !ioc_result_pending(slot))
        slot = gtk_widget_get_parent(slot);
    gboolean error = g_object_get_data(G_OBJECT(button), "error-output") != NULL;
    if (slot != card || ioc_execution_pending(self, card)) {
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new(error ?
            "Wait for this cell to finish before viewing the error" : "Wait for this cell to finish before viewing the table"));
        return;
    }
    guint ordinal = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "output-ordinal"));
    if (card != selected_card(self))
        ioc_editor_focus(self, index);
    if (card != selected_card(self) || gtk_widget_get_root(button) != root)
        return;
    if (error) {
        IocCell *cell = ioc_notebook_cell(self->book, self->selected);
        yyjson_val *record = yyjson_arr_get(ioc_cell_outputs(cell), ordinal);
        if (!yyjson_equals_str(yyjson_obj_get(record, "output_type"), "error"))
            return;
    }
    present_options(self, ordinal, !error, NULL);
}

/* OutputModel rows have no saved ordinal. The button shares the immutable
 * payload until replacement; only an open dialog owns a decoded snapshot. */
static void view_snapshot(GtkWidget *button, IocPayload *payload)
{
    GtkRoot *root = gtk_widget_get_root(button);
    if (!IOC_IS_WINDOW(root) || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(root)))
        return;
    IocTable *table = ioc_payload_table(payload);
    if (!table)
        return;
    AdwDialog *dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, "Table Snapshot");
    adw_dialog_set_follows_content_size(dialog, TRUE);
    AdwToolbarView *layout = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(layout, adw_header_bar_new());
    GtkWidget *view = ioc_table_view_new(table);
    g_object_set(view, "margin-start", 16, "margin-end", 16, "margin-bottom", 16, NULL);
    adw_toolbar_view_set_content(layout, view);
    adw_dialog_set_child(dialog, GTK_WIDGET(layout));
    adw_dialog_present(dialog, GTK_WIDGET(root));
}

static GtkWidget *record_button(GtkWidget *card, guint ordinal, const char *label, const char *tooltip)
{
    GtkWidget *link = gtk_button_new_with_label(label);
    gtk_widget_set_halign(link, GTK_ALIGN_START);
    gtk_widget_add_css_class(link, "flat");
    gtk_widget_set_tooltip_text(link, tooltip);
    if (card) {
        g_object_set_data(G_OBJECT(link), "output-ordinal", GUINT_TO_POINTER(ordinal));
        g_signal_connect_object(link, "clicked", G_CALLBACK(view_record), card, 0);
    }
    return link;
}

GtkWidget *ioc_presentation_error_button(GtkWidget *card, guint ordinal)
{
    g_autofree char *tooltip = g_strdup_printf("Open output %u in Output Options", ordinal + 1);
    GtkWidget *link = record_button(card, ordinal, "View Error", tooltip);
    g_object_set_data(G_OBJECT(link), "error-output", GINT_TO_POINTER(1));
    return link;
}

GtkWidget *ioc_presentation_table_button(const IocBlock *block, GtkWidget *card)
{
    IocTableKind kind = ioc_block_table_kind(block);
    if (kind == IOC_TABLE_NONE || (!card && !block->payload))
        return NULL;
    GtkWidget *link = record_button(card, block->ordinal, "View Table", tables[kind].name);
    if (!card) {
        g_signal_connect(link, "clicked", G_CALLBACK(view_snapshot), block->payload);
        g_object_set_data_full(G_OBJECT(link), "table-payload", ioc_payload_ref(block->payload), (GDestroyNotify)ioc_payload_unref);
    }
    return link;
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
