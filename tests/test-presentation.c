#include "presentation.h"
#include "image.h"
#include "results.h"

#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#define WAIT(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 8 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static GtkApplication *app;

static IocWindow *open_book(const char *outputs)
{
    g_autofree char *json = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{\"editable\":false},\"source\":\"x\",\"execution_count\":3,\"outputs\":%s},"
        "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"execution_count\":null,\"outputs\":[]}]}", outputs);
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    return w;
}

static GtkWidget *box(IocWindow *w)
{
    return g_object_get_data(g_ptr_array_index(w->rows, 0), "output");
}

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static GtkWidget *find(GtkWidget *widget, GType type, const char *label)
{
    if (G_TYPE_CHECK_INSTANCE_TYPE(widget, type) && (!label || !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label)))
        return widget;
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *match = find(child, type, label);
        if (match)
            return match;
    }
    return NULL;
}

static GtkWidget *control(IocWindow *w, GType type, const char *label)
{
    GtkWidget *match = find(GTK_WIDGET(dialog(w)), type, label);
    g_assert_nonnull(match);
    return match;
}

static GtkWidget *button(IocWindow *w, const char *name)
{
    return control(w, GTK_TYPE_BUTTON, name);
}

static void click(IocWindow *w, const char *name)
{
    GtkWidget *b = button(w, name);
    g_assert_true(gtk_widget_is_visible(b));
    g_assert_true(gtk_widget_is_sensitive(b));
    g_signal_emit_by_name(b, "clicked");
}

static gboolean enabled(IocWindow *w)
{
    return g_action_group_get_action_enabled(G_ACTION_GROUP(w), "output-options");
}

static void choose_output(IocWindow *w, guint number)
{
    GtkWidget *spin = control(w, GTK_TYPE_SPIN_BUTTON, NULL);
    if (number > 1)
        g_assert_true(gtk_widget_is_visible(spin));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), number);
}

static GtkDropDown *options(IocWindow *w, guint number)
{
    g_assert_true(enabled(w));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.output-options", NULL));
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_false(enabled(w));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Output Options");
    choose_output(w, number);
    return GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
}

static void select_format(GtkDropDown *drop, const char *format)
{
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(drop)));
    GtkStringList *names = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
    for (guint i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(names)); i++) {
        if (g_str_equal(gtk_string_list_get_string(names, i), format)) {
            gtk_drop_down_set_selected(drop, i);
            return;
        }
    }
    g_error("Missing format: %s", format);
}

static void check_text(IocWindow *w, const char *expected)
{
    GtkTextView *view = GTK_TEXT_VIEW(control(w, GTK_TYPE_TEXT_VIEW, NULL));
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(view)));
    g_assert_false(gtk_text_view_get_editable(view));
    g_assert_false(gtk_text_view_get_accepts_tab(view));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *actual = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    g_assert_cmpuint(strlen(actual), ==, strlen(expected));
    g_assert_cmpstr(actual, ==, expected);
}

static void reader(void)
{
    g_autofree char *large = g_strnfill(70000, 'a');
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":[\"%s\",\"λ end\"]},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"old\\rnew\\u001b[31m!\\u001b[0m\"},"
        "{\"output_type\":\"error\",\"traceback\":[\"line one\",\"line two\"]},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"after preview limit\",\"application/json\":false}}]", large);
    IocWindow *w = open_book(outputs);
    ioc_editor_focus(w, 1);
    g_assert_false(enabled(w));
    ioc_editor_focus(w, 0);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(w->reading);
    GtkWidget *log = gtk_widget_get_first_child(box(w));
    g_assert_true(GTK_IS_SCROLLED_WINDOW(log));
    GtkDropDown *drop = options(w, 1);
    g_assert_false(gtk_widget_is_visible(GTK_WIDGET(drop)));
    g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    g_autofree char *expected = g_strconcat(large, "λ end", NULL);
    check_text(w, expected);
    click(w, "Copy Text");
    GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(w));
    g_auto(GValue) copy = G_VALUE_INIT;
    g_value_init(&copy, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(gdk_clipboard_get_content(clipboard), &copy, NULL));
    g_assert_cmpstr(g_value_get_string(&copy), ==, expected);
    choose_output(w, 2);
    check_text(w, "new!");
    choose_output(w, 3);
    check_text(w, "line one\nline two");
    choose_output(w, 4);
    select_format(drop, "Plain Text");
    check_text(w, "after preview limit");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(log == gtk_widget_get_first_child(box(w)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_next_sibling(log))), ==, "after preview limit");
    g_assert_true(w->reading);
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static const char mixed[] = "[{\"output_type\":\"display_data\",\"metadata\":{\"keep\":5},\"data\":{"
    "\"text/html\":\"<script>unsafe</script>\",\"text/plain\":[\"plain\",\" β\"],\"application/json\":{\"x\":1e400},"
    "\"text/markdown\":\"**raw** <a href='file:///x'>link</a>\"}},"
    "{\"output_type\":\"execute_result\",\"data\":{\"text/plain\":\"neighbour\"}}]";

static void switching(void)
{
    IocWindow *w = open_book(mixed);
    GtkWidget *other = gtk_widget_get_last_child(box(w));
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    guint64 revision = ioc_cell_revision(cell);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.toggle-outputs", NULL));
    g_assert_false(gtk_widget_is_visible(box(w)));
    GtkDropDown *drop = options(w, 1);
    g_assert_cmpuint(g_list_model_get_n_items(gtk_drop_down_get_model(drop)), ==, 3);
    select_format(drop, "JSON");
    check_text(w, "{\n  \"x\": 1e400\n}");
    select_format(drop, "Plain Text");
    check_text(w, "plain β");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(gtk_widget_is_visible(box(w)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==, "plain β");
    drop = options(w, 1);
    g_assert_false(gtk_widget_get_sensitive(button(w, "Show Inline")));
    /* Rebase destroys the borrowed yyjson storage while the dialog is open. */
    g_autofree char *dir = g_dir_make_tmp("iocaste-options-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    g_assert_true(ioc_notebook_save_as(w->book, path, NULL));
    select_format(drop, "Markdown Source");
    check_text(w, "**raw** <a href='file:///x'>link</a>");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==,
                    "**raw** <a href='file:///x'>link</a>");
    options(w, 1);
    click(w, "Automatic");
    WAIT(!dialog(w));
    GtkWidget *first = gtk_widget_get_first_child(box(w));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(first)), ==, "{\n  \"x\": 1e400\n}");
    g_assert_true(gtk_widget_get_next_sibling(first) == other && gtk_widget_get_last_child(box(w)) == other);
    g_assert_cmpuint(ioc_cell_revision(cell), ==, revision);
    g_assert_false(ioc_window_needs_save(w));
    g_autoptr(IocNotebook) reopened = ioc_notebook_open(path, NULL);
    g_autofree char *same = ioc_cell_outputs_json(ioc_notebook_cell(reopened, 0));
    g_assert_cmpstr(same, ==, mixed);
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void large_bundle(void)
{
    g_autofree char *prefix = g_strnfill(IOC_OUTPUT_PREVIEW_LIMIT - 1, 'a');
    for (guint i = 79; i < IOC_OUTPUT_PREVIEW_LIMIT - 1; i += 80)
        prefix[i] = ' ';
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"text/plain\":[\"%s\",\"λ\",\"%s\",\"done\"],\"application/json\":{\"large\":\"%s\"}}}]", prefix, prefix, prefix);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "JSON");
    g_autofree char *json = g_strdup_printf("{\n  \"large\": \"%s\"\n}", prefix);
    check_text(w, json);
    select_format(drop, "Plain Text");
    g_autofree char *plain = g_strconcat(prefix, "λ", prefix, "done", NULL);
    check_text(w, plain);
    click(w, "Show Inline");
    WAIT(!dialog(w));
    GtkWidget *log = gtk_widget_get_first_child(box(w));
    GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(log));
    g_autofree char *expected = g_strconcat(prefix, "\n[… output truncated …]", NULL);
    g_assert_cmpstr(g_object_get_data(G_OBJECT(view), "log-text"), ==, expected);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void plot(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"application/vnd.plotly.v1+json\":{"
        "\"data\":[{\"type\":\"surface\",\"z\":[[0,1,2],[3,4,5]]}]},\"text/plain\":\"plot\",\"text/markdown\":\"plot source\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"value\",\"application/json\":true}}]");
    GtkWidget *panel = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(panel));
    GtkWidget *area = find(panel, GTK_TYPE_GL_AREA, NULL);
    if (gdk_display_prepare_gl(gdk_display_get_default(), NULL))
        g_assert_nonnull(area);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "Markdown Source");
    check_text(w, "plot source");
    if (area)
        g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    choose_output(w, 2);
    select_format(drop, "Plain Text");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(panel == gtk_widget_get_first_child(box(w)));
    g_assert_true(area == find(panel, GTK_TYPE_GL_AREA, NULL));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void replacements(void)
{
    IocWindow *w = open_book(mixed);
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    GtkWidget *first = gtk_widget_get_first_child(box(w));
    /* A registered control panel is available for reading, never swapped. */
    g_object_set_data(G_OBJECT(first), "widget-panel", first);
    options(w, 1);
    g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    g_assert_false(ioc_results_present(card, cell, 0, "text/plain", "hidden"));
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_object_set_data(G_OBJECT(first), "widget-panel", NULL);
    select_format(options(w, 1), "Plain Text");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    first = gtk_widget_get_first_child(box(w));
    g_autoptr(GArray) changes = g_array_new(FALSE, FALSE, sizeof(guint));
    guint changed = 1;
    g_array_append_val(changes, changed);
    ioc_results_patch(G_OBJECT(card), cell, changes);
    g_assert_true(first == gtk_widget_get_first_child(box(w)));
    const char *choice;
    g_assert_true(ioc_results_choice(card, 0, &choice));
    g_assert_cmpstr(choice, ==, "text/plain");
    select_format(options(w, 1), "Markdown Source");
    g_autoptr(GtkWidget) stale = g_object_ref(button(w, "Show Inline"));
    g_assert_true(ioc_cell_set_execution(cell, NULL,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"new value\"}}]", NULL));
    g_array_index(changes, guint, 0) = 0;
    ioc_results_patch(G_OBJECT(card), cell, changes);
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w));
    g_signal_emit_by_name(stale, "clicked");
    g_assert_true(ioc_results_choice(card, 0, &choice));
    g_assert_null(choice);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==, "new value");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void limits(void)
{
    g_autofree char *large = g_strnfill(IOC_OUTPUT_READER_LIMIT + 1, 'a');
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%s\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"<script/>\",\"image/svg+xml\":\"<svg/>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgo=\",\"text/plain\":[\"bad\",0]}},"
        "{\"output_type\":\"display_data\",\"data\":{\"application/json\":\"%s\",\"text/markdown\":\"ok\"}}]", large, large);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    for (guint i = 1; i <= 4; i++) {
        choose_output(w, i);
        if (i == 3)
            select_format(drop, "PNG");
        if (i == 4)
            select_format(drop, "JSON");
        g_assert_false(gtk_widget_get_sensitive(button(w, "Save As…")));
        g_assert_false(gtk_widget_is_visible(button(w, "Copy Text")));
        g_assert_false(gtk_widget_get_sensitive(button(w, "Show Inline")));
    }
    select_format(drop, "Markdown Source");
    check_text(w, "ok");
    g_assert_true(gtk_widget_get_sensitive(button(w, "Save As…")));
    gtk_window_destroy(GTK_WINDOW(w));
}

/* Exercise the real in-process chooser on the private GTK display. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS
static GtkWindow *picker(IocWindow *w)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) p = g_list_model_get_item(windows, i);
        if (GTK_IS_FILE_CHOOSER(p) && gtk_window_get_transient_for(p) == GTK_WINDOW(w) &&
            gtk_widget_get_mapped(GTK_WIDGET(p)))
            return g_steal_pointer(&p);
    }
    return NULL;
}

static gboolean target(GtkWindow *p, GFile *file)
{
    g_autoptr(GFile) actual = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(p));
    return actual && g_file_equal(actual, file);
}

static gboolean has_breadcrumb(GtkWidget *widget, const char *name)
{
    if (GTK_IS_TOGGLE_BUTTON(widget) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget))) {
        GtkWidget *label = find(widget, GTK_TYPE_LABEL, NULL);
        if (label && g_str_equal(gtk_label_get_text(GTK_LABEL(label)), name))
            return TRUE;
    }
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
        if (has_breadcrumb(child, name))
            return TRUE;
    return FALSE;
}

static void choose_destination(IocWindow *w, GFile *file)
{
    g_autoptr(GtkWindow) p = NULL;
    WAIT((p = picker(w)));
    /* On GTK 4.24 an absolute name can enable Save before the chooser's
     * initial folder has finished building its breadcrumbs. Closing it then
     * can leave a cancelled path lookup touching a destroyed path bar. */
    g_autoptr(GFile) folder = NULL;
    WAIT((folder = gtk_file_chooser_get_current_folder(GTK_FILE_CHOOSER(p))));
    g_autofree char *name = g_file_get_basename(folder);
    WAIT(has_breadcrumb(GTK_WIDGET(p), name));
    g_autofree char *path = g_file_get_path(file);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(p), path);
    WAIT(target(p, file));
    GtkWidget *save = gtk_window_get_default_widget(p);
    WAIT(gtk_widget_is_sensitive(save));
    g_signal_emit_by_name(save, "clicked");
    WAIT(!gtk_widget_get_mapped(GTK_WIDGET(p)));
}
G_GNUC_END_IGNORE_DEPRECATIONS

static void save_as(IocWindow *w, const char *path, const void *data, gsize len)
{
    click(w, "Save As…");
    g_autoptr(GFile) file = g_file_new_for_path(path);
    choose_destination(w, file);
    WAIT(g_file_query_exists(file, NULL) || ADW_IS_ALERT_DIALOG(dialog(w)));
    g_assert_false(ADW_IS_ALERT_DIALOG(dialog(w)));
    g_autofree char *saved = NULL;
    gsize size;
    g_assert_true(g_file_get_contents(path, &saved, &size, NULL));
    g_assert_cmpmem(saved, size, data, len);
    g_assert_cmpint(g_remove(path), ==, 0);
}

static void report_picker(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Confirming a chooser needs compositor frame timing on GTK 4.24");
        return;
    }
    IocNotebook *book = ioc_notebook_open("tests/fixtures/wave-6.ipynb", NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-html", NULL));
    g_autoptr(GtkWindow) cancel = NULL;
    WAIT((cancel = picker(w)));
    gtk_window_close(cancel);
    WAIT(!w->picker);
    g_assert_null(dialog(w));
    g_autofree char *dir = g_dir_make_tmp("iocaste-reports-XXXXXX", NULL);
    for (int show = 0; show <= 1; show++) {
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
        g_assert_cmpint(w->reading, ==, !show);
        const char *action = show ? "win.export-html" : "win.export-html-no-code";
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), action, NULL));
        g_autofree char *path = g_build_filename(dir, show ? "with.html" : "without.html", NULL);
        g_autoptr(GFile) file = g_file_new_for_path(path);
        choose_destination(w, file);
        WAIT(!w->picker);
        g_assert_false(ioc_window_needs_save(w));
        g_assert_cmpint(w->phase, ==, IOC_OFF);
        if (show) {
            gtk_window_destroy(GTK_WINDOW(w));
        } else {
            WAIT(!g_object_get_data(G_OBJECT(w), "ioc-report-export"));
            g_assert_null(dialog(w));
        }
        WAIT(g_file_query_exists(file, NULL));
        g_autofree char *html = NULL;
        g_assert_true(g_file_get_contents(path, &html, NULL, NULL));
        g_assert_cmpint(strstr(html, "from IPython.display import display") != NULL, ==, show);
        g_assert_nonnull(strstr(html, "data:image/png;base64,"));
        g_assert_nonnull(strstr(html, "Weekly total: 21 mm"));
        g_assert_nonnull(strstr(html, "script-src 'none'"));
        g_assert_cmpint(g_remove(path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void save_picker(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Confirming a chooser needs compositor frame timing on GTK 4.24");
        return;
    }
    g_autoptr(IocNotebook) fixture = ioc_notebook_open("tests/fixtures/three-results.ipynb", NULL);
    yyjson_val *first = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(fixture, 0)));
    const char *png = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(first, "data"), "image/png"));
    const char *gif = "R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==";
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"image/png\":[\"%.17s\",\"\\n%s\"],\"image/gif\":\"%s\",\"text/plain\":\"a plot\"}}]", png, png + 17, gif);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    g_autofree char *dir = g_dir_make_tmp("iocaste-output-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "result.png", NULL);
    g_autofree char *txt = g_build_filename(dir, "result.txt", NULL);
    select_format(drop, "PNG");
    gsize len;
    g_autofree guint8 *bytes = g_base64_decode(png, &len);
    save_as(w, path, bytes, len);
    select_format(drop, "Plain Text");
    save_as(w, txt, "a plot", 6);
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void images(void)
{
    const char *jpeg = "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgICAgMCAgIDAwMDBAYEBAQEBAgGBgUGCQgKCgkICQkKDA8M"
        "CgsOCwkJDRENDg8QEBEQCgwSExIQEw8QEBD/2wBDAQMDAwQDBAgEBAgQCwkLEBAQEBAQEBAQEBAQEBAQEBAQE"
        "BAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBD/wAARCAAFAAcDAREAAhEBAxEB/8QAFAABAAAAAAAA"
        "AAAAAAAAAAAACP/EABQQAQAAAAAAAAAAAAAAAAAAAAD/xAAVAQEBAAAAAAAAAAAAAAAAAAAHCP/EABQRAQAA"
        "AAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/ABucFIP/2Q==";
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"image/gif\":\"R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==\",\"text/plain\":\"plot\","
        "\"image/jpeg\":[\"%.15s\",\"\\n%s\"]}}]", jpeg, jpeg + 15);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "JPEG");
    g_assert_true(gtk_widget_get_sensitive(button(w, "Save As…")));
    yyjson_val *output = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(w->book, 0)));
    yyjson_val *data = yyjson_obj_get(output, "data");
    g_assert_null(ioc_image_bytes(data, "image/svg+xml"));
    g_autoptr(GBytes) bytes = ioc_image_bytes(data, "image/jpeg");
    g_assert_nonnull(bytes);
    g_autofree char *dir = g_dir_make_tmp("iocaste-images-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "result.jpeg", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(ioc_presentation_write(file, "image/jpeg", bytes, NULL));
    g_autofree char *saved = NULL;
    gsize len;
    g_assert_true(g_file_get_contents(path, &saved, &len, NULL));
    g_autofree char *same = g_base64_encode((guint8 *)saved, len);
    g_assert_cmpstr(same, ==, jpeg);
    g_assert_cmpint(g_remove(path), ==, 0);
    click(w, "Show Inline");
    WAIT(!dialog(w));
    GtkWidget *slot = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(slot));
    GtkWidget *child = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_true(GTK_IS_PICTURE(child));
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(gtk_picture_get_paintable(GTK_PICTURE(child))), ==, 7);
    select_format(options(w, 1), "GIF");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    slot = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(slot));
    child = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_true(GTK_IS_PICTURE(child));
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(gtk_picture_get_paintable(GTK_PICTURE(child))), ==, 1);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void create_only(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-create-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "output.txt", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GBytes) bytes = g_bytes_new_static("saved", 5);
    g_autoptr(GBytes) more = g_bytes_new_static("changed", 7);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_presentation_write(file, "image/jpeg", bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(ioc_presentation_write(file, "text/html", bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_true(ioc_presentation_write(file, NULL, bytes, NULL));
    g_assert_false(ioc_presentation_write(file, "text/plain", more, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "saved");
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(symlink("missing.txt", path), ==, 0);
    g_assert_false(ioc_presentation_write(file, NULL, bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_assert_true(g_file_test(path, G_FILE_TEST_IS_SYMLINK));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void stale_picker(void)
{
    IocWindow *w = open_book(mixed);
    options(w, 1);
    click(w, "Save As…");
    g_autoptr(GtkWindow) p = NULL;
    WAIT((p = picker(w)));
    ioc_editor_reset(w, ioc_notebook_new());
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w) && !gtk_widget_get_mapped(GTK_WIDGET(p)));
    g_assert_false(enabled(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/presentation/reader", reader);
    g_test_add_func("/presentation/switching", switching);
    g_test_add_func("/presentation/large-bundle", large_bundle);
    g_test_add_func("/presentation/plot", plot);
    g_test_add_func("/presentation/replacements", replacements);
    g_test_add_func("/presentation/limits", limits);
    g_test_add_func("/presentation/images", images);
    g_test_add_func("/presentation/save-picker", save_picker);
    g_test_add_func("/presentation/report-picker", report_picker);
    g_test_add_func("/presentation/create-only", create_only);
    g_test_add_func("/presentation/stale-picker", stale_picker);
    return g_test_run();
}
