#include "window.h"
#include "broadway.h"
#include "gui-wait.h"
#include "guides.h"
#include "viewer.h"
#include "widgets.h"
#include "results.h"
#include "recovery.h"
#include "report.h"
#include "tex.h"
#include "test-tools.h"

#include <epoxy/gl.h>

#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/file.h>
#include <time.h>
#include <gtksourceview/gtksource.h>

static GtkApplication *app;
static const char *kernel;

#define WAIT_FOR(condition, seconds) GUI_WAIT(condition, seconds, #condition)
#define WAIT_UNTIL(condition) WAIT_FOR(condition, 8)

static IocWindow *open_window(const char *path)
{
    g_autoptr(GFile) file = path ? g_file_new_for_path(path) : NULL;
    IocWindow *window = ioc_window_new(app, file);
    WAIT_UNTIL(!window->busy && !window->build_source && gtk_widget_get_mapped(GTK_WIDGET(window)));
    return window;
}

static GtkTextBuffer *buffer(IocWindow *window, guint index)
{
    GtkWidget *input = ioc_editor_input(window, index);
    g_assert_true(GTK_SOURCE_IS_VIEW(input));
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
}

static const char *syntax(IocWindow *window, guint index)
{
    GtkSourceBuffer *text = GTK_SOURCE_BUFFER(buffer(window, index));
    GtkSourceLanguage *language = gtk_source_buffer_get_language(text);
    return language ? gtk_source_language_get_id(language) : NULL;
}

static void action(IocWindow *window, const char *name)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), name, NULL));
}

static gboolean enabled(IocWindow *window, const char *name)
{
    return g_action_group_get_action_enabled(G_ACTION_GROUP(window), name);
}

static GtkWidget *output_box(IocWindow *window, guint index)
{
    GtkWidget *card = g_ptr_array_index(window->rows, index);
    return g_object_get_data(G_OBJECT(card), "output");
}

static GtkWidget *output_at(IocWindow *window, guint index, guint position)
{
    GtkWidget *box = output_box(window, index);
    GtkWidget *slot = box ? gtk_widget_get_first_child(box) : NULL;
    while (slot && position--)
        slot = gtk_widget_get_next_sibling(slot);
    return slot;
}

static const char *preview(IocWindow *window, guint index)
{
    GString *text = g_string_new(NULL);
    for (GtkWidget *slot = output_at(window, index, 0); slot; slot = gtk_widget_get_next_sibling(slot)) {
        if (!GTK_IS_LABEL(slot))
            continue;
        if (text->len && text->str[text->len - 1] != '\n')
            g_string_append_c(text, '\n');
        g_string_append(text, gtk_label_get_text(GTK_LABEL(slot)));
    }
    GtkWidget *card = g_ptr_array_index(window->rows, index);
    char *joined = g_string_free(text, FALSE);
    g_object_set_data_full(G_OBJECT(card), "test-preview", joined, g_free);
    return joined;
}

static const char *cell_status(IocWindow *window, guint index)
{
    GtkWidget *card = g_ptr_array_index(window->rows, index);
    return gtk_label_get_text(g_object_get_data(G_OBJECT(card), "status"));
}

static AdwDialog *dialog(IocWindow *window)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(window));
}

static GtkWidget *find_button(GtkWidget *parent, const char *label)
{
    if (GTK_IS_BUTTON(parent) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(parent)), label) == 0)
        return parent;
    for (GtkWidget *w = gtk_widget_get_first_child(parent); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *button = find_button(w, label);
        if (button)
            return button;
    }
    return NULL;
}

static void respond(IocWindow *window, const char *response)
{
    WAIT_UNTIL(dialog(window) != NULL);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(window));
    const char *label = adw_alert_dialog_get_response_label(alert, response);
    g_assert_nonnull(label);
    GtkWidget *button = find_button(GTK_WIDGET(alert), label);
    g_assert_nonnull(button);
    g_signal_emit_by_name(button, "clicked");
}

static void about(void)
{
    IocWindow *window = open_window(NULL);
    IocNotebook *book = window->book;
    g_assert_true(enabled(window, "about"));
    action(window, "win.about");
    WAIT_UNTIL(ADW_IS_ABOUT_DIALOG(dialog(window)));
    g_assert_false(enabled(window, "about"));
    AdwAboutDialog *info = ADW_ABOUT_DIALOG(dialog(window));
    g_assert_cmpstr(adw_about_dialog_get_application_name(info), ==, "Iocaste");
    g_assert_cmpstr(adw_about_dialog_get_application_icon(info), ==, IOC_APP_ID);
    g_assert_cmpstr(adw_about_dialog_get_developer_name(info), ==, "Iocaste contributors");
    g_assert_cmpstr(adw_about_dialog_get_version(info), ==, IOC_VERSION);
    g_assert_cmpint(adw_about_dialog_get_license_type(info), ==, GTK_LICENSE_GPL_3_0_ONLY);
    g_assert_cmpstr(adw_about_dialog_get_website(info), ==, "https://github.com/coxackie/iocaste");
    g_assert_cmpstr(adw_about_dialog_get_issue_url(info), ==, "https://github.com/coxackie/iocaste/issues");
    g_assert_true(gtk_icon_theme_has_icon(gtk_icon_theme_get_for_display(gdk_display_get_default()), IOC_APP_ID));
    adw_dialog_close(dialog(window));
    WAIT_UNTIL(!dialog(window) && enabled(window, "about"));
    g_assert_true(window->book == book);
    g_assert_false(ioc_window_needs_save(window));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void editing(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_cmpuint(window->rows->len, ==, 1);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    GtkTextBuffer *code = buffer(window, 0);
    gtk_text_buffer_insert_at_cursor(code, "α = 2", -1);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_true(g_str_has_prefix(gtk_window_get_title(GTK_WINDOW(window)), "• "));
    gtk_text_buffer_undo(code);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_text_buffer_redo(code);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    g_assert_cmpstr(syntax(window, 1), ==, "markdown");
    g_assert_cmpuint(window->selected, ==, 1);
    GtkTextBuffer *markdown = buffer(window, 1);
    gtk_text_buffer_set_text(markdown, "# Heading", -1);
    action(window, "win.move-up");
    g_assert_true(buffer(window, 0) == markdown);
    g_assert_true(buffer(window, 1) == code);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(window)) == ioc_editor_input(window, 0));
    gtk_text_buffer_set_text(markdown, "# Moved", -1);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "# Moved");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 1))->str, ==, "α = 2");
    action(window, "win.move-down");
    action(window, "win.previous");
    g_assert_cmpuint(window->selected, ==, 0);
    action(window, "win.next");
    g_assert_cmpuint(window->selected, ==, 1);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "raw"));
    g_assert_null(syntax(window, 2));
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(window->book, 2)), ==, "raw");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void delete_and_close(void)
{
    IocWindow *window = open_window(NULL);
    action(window, "win.delete");
    respond(window, "cancel");
    WAIT_UNTIL(!dialog(window));
    g_assert_cmpuint(ioc_notebook_count(window->book), ==, 1);
    g_autoptr(GtkTextBuffer) detached = g_object_ref(buffer(window, 0));
    action(window, "win.delete");
    respond(window, "delete");
    WAIT_UNTIL(!dialog(window) && window->rows->len == 0);
    g_assert_true(gtk_widget_get_visible(window->empty));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(window), "delete"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "code"));
    gtk_text_buffer_set_text(detached, "stale", -1);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "");
    action(window, "win.close");
    respond(window, "cancel");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
}

static void save_and_reopen(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-gui-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "edited.ipynb", NULL);
    IocWindow *window = open_window("tests/fixtures/mixed.ipynb");
    g_assert_cmpuint(window->rows->len, ==, 4);
    g_assert_cmpstr(syntax(window, 1), ==, "python3");
    g_assert_cmpstr(syntax(window, 0), ==, "markdown");
    g_assert_null(syntax(window, 2));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_false(gtk_text_buffer_get_can_undo(buffer(window, 1)));
    ioc_editor_focus(window, 1);
    gtk_text_buffer_set_text(buffer(window, 1), "print('first')", -1);
    ioc_window_save(window, path);
    g_assert_true(window->busy);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(window), "insert"));
    g_assert_false(gtk_widget_get_sensitive(window->scroll));
    gtk_window_close(GTK_WINDOW(window));
    g_assert_nonnull(gtk_application_get_windows(app));
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
    gtk_text_buffer_set_text(buffer(window, 1), "print('second')", -1);
    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_text_buffer_set_text(buffer(window, 1), "print('final')", -1);
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    window = open_window(path);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 1))->str, ==, "print('final')");
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 1)), ==, 5);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void check_execution(IocCell *cell, guint64 expected, const char *outputs)
{
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, expected);
    g_autofree char *actual = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(actual, ==, outputs);
}

static void save_race(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-gui-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "race.ipynb", NULL);
    IocWindow *window = open_window(NULL);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    const char *before = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"before\"}]";
    const char *after = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"after\"}]";
    guint64 count = 1;
    g_assert_true(ioc_cell_set_execution(cell, &count, before, NULL));
    ioc_window_save(window, path);
    g_assert_true(window->busy);
    /* Complete another execution before the main loop can deliver the save callback. */
    count = 2;
    g_assert_true(ioc_cell_set_execution(cell, &count, after, NULL));
    ioc_results_show(g_ptr_array_index(window->rows, 0), cell, NULL);
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
    g_assert_true(cell == ioc_notebook_cell(window->book, 0));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    check_execution(cell, 2, after);
    g_assert_cmpstr(preview(window, 0), ==, "after");
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    g_assert_nonnull(disk);
    check_execution(ioc_notebook_cell(disk, 0), 1, before);

    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_autoptr(IocNotebook) saved = ioc_notebook_open(path, NULL);
    g_assert_nonnull(saved);
    check_execution(ioc_notebook_cell(saved, 0), 2, after);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void failed_save(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-gui-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "external.ipynb", NULL);
    IocWindow *window = open_window(NULL);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    gtk_text_buffer_set_text(buffer(window, 0), "keep me", -1);
    g_assert_true(g_file_set_contents(path, "external", -1, NULL));
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(!window->busy && dialog(window));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_false(window->close_after_save);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "keep me");
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "external");
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void clean_save_conflict(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-gui-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *copy = g_build_filename(dir, "copy.ipynb", NULL);
    IocWindow *window = open_window(NULL);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_autofree char *original = ioc_notebook_serialize(window->book, NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    for (guint i = 0; i < 2; i++) {
        if (i)
            g_assert_true(g_file_set_contents(path, "external", -1, NULL));
        action(window, "win.save");
        WAIT_UNTIL(!window->busy);
        g_assert_true(ADW_IS_ALERT_DIALOG(dialog(window)));
        AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(window));
        g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Could Not Save Notebook");
        g_assert_nonnull(strstr(adw_alert_dialog_get_body(alert), "Save As"));
        respond(window, "close");
        WAIT_UNTIL(!dialog(window));
        g_assert_false(ioc_notebook_is_dirty(window->book));
        g_assert_true(ioc_window_needs_save(window));
        g_assert_nonnull(strstr(adw_window_title_get_title(window->title), "Original changed or missing"));
        g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
        g_assert_cmpint(g_file_test(path, G_FILE_TEST_EXISTS), ==, i);
        action(window, "win.close");
        respond(window, "cancel");
        WAIT_UNTIL(!dialog(window));
        if (!i) {
            g_assert_true(g_file_set_contents(path, original, -1, NULL));
            action(window, "win.save");
            WAIT_UNTIL(!window->busy);
            g_assert_null(dialog(window));
            g_assert_false(ioc_window_needs_save(window));
        }
    }
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(ioc_window_needs_save(window));
    ioc_window_save(window, copy);
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, copy);
    g_assert_false(ioc_window_needs_save(window));
    g_autofree char *saved = NULL, *external = NULL;
    g_assert_true(g_file_get_contents(copy, &saved, NULL, NULL));
    g_assert_true(g_file_get_contents(path, &external, NULL, NULL));
    g_assert_cmpstr(saved, ==, original);
    g_assert_cmpstr(external, ==, "external");
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(copy), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void delayed_edit(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-gui-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "async.ipynb", NULL);
    IocWindow *window = open_window(NULL);
    GtkTextBuffer *text = buffer(window, 0);
    gtk_text_buffer_set_text(text, "before", -1);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    gtk_text_buffer_set_text(text, "saved", -1);
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(window->busy);
    gtk_text_buffer_set_text(text, "late paste", -1);
    WAIT_UNTIL(!window->busy);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "late paste");
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(disk, 0))->str, ==, "saved");
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static GtkWindow *file_picker(IocWindow *window);

G_GNUC_BEGIN_IGNORE_DEPRECATIONS
static gboolean dismiss_picker(IocWindow *window)
{
    /* Activate the chooser's own Cancel button. Closing an arbitrary modal
     * during folder discovery can instead destroy GTK's message dialog. */
    g_autoptr(GtkWindow) picker = file_picker(window);
    if (!picker)
        return FALSE;
    GtkWidget *button = gtk_dialog_get_widget_for_response(GTK_DIALOG(picker), GTK_RESPONSE_CANCEL);
    g_assert_true(GTK_IS_BUTTON(button));
    g_signal_emit_by_name(button, "clicked");
    return TRUE;
}
G_GNUC_END_IGNORE_DEPRECATIONS

static gboolean separate_display_client(void);

static void cancel_picker(void)
{
    if (separate_display_client())
        return;
    IocWindow *window = open_window(NULL);
    gtk_text_buffer_set_text(buffer(window, 0), "unsaved", -1);
    action(window, "win.open");
    g_assert_true(window->picker);
    gtk_window_close(GTK_WINDOW(window));
    g_assert_true(window->picker);
    g_assert_false(enabled(window, "save"));
    WAIT_UNTIL(!window->picker || dismiss_picker(window));
    WAIT_UNTIL(!window->picker);
    g_assert_null(dialog(window));
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(window->picker);
    gtk_window_close(GTK_WINDOW(window));
    g_assert_true(window->picker);
    g_assert_true(window->close_after_save);
    WAIT_UNTIL(!window->picker || dismiss_picker(window));
    WAIT_UNTIL(!window->picker);
    g_assert_null(dialog(window));
    g_assert_false(window->close_after_save);
    g_assert_null(ioc_notebook_path(window->book));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "unsaved");
    gtk_window_destroy(GTK_WINDOW(window));
}

static IocWindow *other_window(IocWindow *first)
{
    for (GList *p = gtk_application_get_windows(app); p; p = p->next)
        if (p->data != first && IOC_IS_WINDOW(p->data))
            return p->data;
    return NULL;
}

static void delayed_open(void)
{
    const char *paths[] = { "tests/fixtures/mixed.ipynb", "tests/fixtures" };
    for (guint i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autoptr(GFile) file = g_file_new_for_path(paths[i]);
        IocWindow *window = ioc_window_new(app, file);
        g_assert_true(window->busy);
        g_assert_false(gtk_widget_is_focus(ioc_editor_input(window, 0)));
        gtk_text_buffer_set_text(buffer(window, 0), "paste during Open", -1);
        WAIT_UNTIL(!window->busy);
        g_assert_true(ioc_window_needs_save(window));
        g_assert_null(ioc_notebook_path(window->book));
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "paste during Open");
        IocWindow *loaded = other_window(window);
        if (i == 0) {
            g_assert_nonnull(loaded);
            WAIT_UNTIL(!loaded->build_source);
            g_assert_cmpstr(ioc_notebook_path(loaded->book), ==, g_file_peek_path(file));
            g_assert_false(ioc_window_needs_save(loaded));
            gtk_window_destroy(GTK_WINDOW(loaded));
        } else {
            g_assert_null(loaded);
            respond(window, "close");
            WAIT_UNTIL(!dialog(window));
        }
        gtk_window_destroy(GTK_WINDOW(window));
    }
}

static char *draft_record(const char *root)
{
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    g_assert_nonnull(dir);
    const char *id = g_dir_read_name(dir);
    if (!id)
        return NULL;
    g_autofree char *path = g_build_filename(root, id, "record", NULL);
    return g_file_test(path, G_FILE_TEST_IS_REGULAR) ? g_steal_pointer(&path) : NULL;
}

static IocWindow *draft_window(IocDraftStore *store, const char *path)
{
    g_assert_nonnull(store);
    g_autoptr(IocNotebook) original = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(original, path, NULL));
    IocWindow *window = open_window(path);
    g_assert_null(dialog(window));
    ioc_recovery_start(app, store);
    WAIT_UNTIL(enabled(window, "drafts"));
    return window;
}

/* Isolate long checkpoint waits and picker teardown from other windows' late
 * frame timings on viewerless Broadway. Keep child diagnostics visible. */
static gboolean separate_display_client(void)
{
    if (g_test_subprocess() || g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        return FALSE;
    g_test_trap_subprocess(NULL, 25 * G_TIME_SPAN_SECOND, G_TEST_SUBPROCESS_INHERIT_STDERR);
    g_test_trap_assert_passed();
    return TRUE;
}

static void lost_original(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-lost-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *window = draft_window(store, path);
    g_assert_cmpint(g_unlink(path), ==, 0);
    action(window, "win.save");
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(ioc_window_needs_save(window));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(window->picker);
    WAIT_UNTIL(!window->picker || dismiss_picker(window));
    WAIT_UNTIL(!window->picker);
    g_assert_false(window->close_after_save);
    g_assert_true(ioc_window_needs_save(window));
    g_assert_true(g_file_test(record, G_FILE_TEST_IS_REGULAR));
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void unverifiable_original(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-unverified-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *other = g_build_filename(dir, "other.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    IocWindow *w = open_window(path);
    g_assert_cmpint(g_chmod(path, 0400), ==, 0);
    action(w, "win.save");
    respond(w, "close");
    WAIT_UNTIL(!dialog(w));
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(g_chmod(path, 0600), ==, 0);
    g_assert_cmpint(g_rename(path, other), ==, 0);
    for (guint i = 0; i < 2; i++) {
        if (i) {
            g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
            gtk_text_buffer_insert_at_cursor(buffer(w, 0), "pending", -1);
        } else {
            /* Even identical bytes through a link are unverified. */
            g_assert_cmpint(symlink(other, path), ==, 0);
        }
        action(w, "win.save");
        respond(w, "close");
        WAIT_UNTIL(!dialog(w));
        if (i)
            gtk_text_buffer_undo(buffer(w, 0));
        g_assert_false(ioc_notebook_is_dirty(w->book));
        g_assert_true(ioc_window_needs_save(w));
        g_assert_nonnull(strstr(adw_window_title_get_title(w->title), "Original not verified"));
        action(w, "win.close");
        g_assert_cmpstr(adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog(w)), "save"), ==, "_Save As…");
        respond(w, "cancel");
        WAIT_UNTIL(!dialog(w));
        if (i)
            g_assert_cmpint(g_rmdir(path), ==, 0);
        else
            g_assert_cmpint(g_unlink(path), ==, 0);
        g_assert_cmpint(g_rename(other, path), ==, 0);
        action(w, "win.save");
        WAIT_UNTIL(!w->busy);
        g_assert_null(dialog(w));
        g_assert_false(ioc_window_needs_save(w));
        g_assert_cmpint(g_rename(path, other), ==, 0);
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_unlink(other), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void read_only_conflict(gconstpointer data)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-undo-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *copy = g_build_filename(dir, "copy.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *w = draft_window(store, path);
    g_autofree char *original = ioc_notebook_serialize(w->book, NULL);
    gtk_text_buffer_insert_at_cursor(buffer(w, 0), "pending", -1);
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    GStatBuf before, after;
    g_assert_cmpint(g_stat(record, &before), ==, 0);
    g_assert_true(g_file_set_contents(path, "external", -1, NULL));
    g_assert_cmpint(g_chmod(path, 0400), ==, 0);
    g_autofd int lock = -1;
    if (data) {
        lock = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        g_assert_cmpint(flock(lock, LOCK_EX), ==, 0);
    }
    action(w, "win.save");
    respond(w, "close");
    WAIT_UNTIL(!dialog(w));
    if (data)
        g_assert_cmpint(flock(lock, LOCK_UN), ==, 0);
    gtk_text_buffer_undo(buffer(w, 0));
    g_assert_false(ioc_notebook_is_dirty(w->book));
    WAIT_UNTIL(ioc_recovery_can_reuse(w) || (g_stat(record, &after) == 0 && after.st_ino != before.st_ino));
    g_assert_true(g_file_test(record, G_FILE_TEST_IS_REGULAR));
    g_assert_true(ioc_window_needs_save(w));
    g_assert_cmpint(w->backing_conflict, ==, data ? IOC_BACKING_UNVERIFIED : IOC_BACKING_CHANGED);
    action(w, "win.close");
    g_assert_cmpstr(adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog(w)), "save"), ==, "_Save As…");
    respond(w, "cancel");
    WAIT_UNTIL(!dialog(w));
    g_autofree char *draft = NULL;
    gsize length;
    g_assert_true(g_file_get_contents(record, &draft, &length, NULL));
    g_assert_cmpuint(length, >=, strlen(original));
    g_assert_cmpstr(draft + length - strlen(original), ==, original);
    ioc_window_save(w, copy);
    WAIT_UNTIL(!w->busy && ioc_recovery_can_reuse(w));
    g_assert_false(ioc_window_needs_save(w));
    g_autofree char *saved = NULL, *outside = NULL;
    g_assert_true(g_file_get_contents(copy, &saved, NULL, NULL));
    g_assert_true(g_file_get_contents(path, &outside, NULL, NULL));
    g_assert_cmpstr(saved, ==, original);
    g_assert_cmpstr(outside, ==, "external");
    gtk_window_destroy(GTK_WINDOW(w));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(copy), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static GtkWidget *widget_part(GtkWidget *root, GType type, const char *name);

static void discard_retry(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-retry-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *w = draft_window(store, path);
    gtk_text_buffer_insert_at_cursor(buffer(w, 0), "discard me", -1);
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    /* A temporary mode change fails retirement before unlink, even as root.
     * Neither an explicit failure nor an automatic one may release the lease. */
    g_autofree char *folder = g_path_get_dirname(record);
    g_autofree char *id = g_path_get_basename(folder);
    g_assert_cmpint(g_chmod(record, 0400), ==, 0);
    action(w, "win.drafts");
    WAIT_UNTIL(widget_part(GTK_WIDGET(w->overlay), GTK_TYPE_LABEL,
                           "Could not remove the recovery draft. It may still be recoverable."));
    g_assert_null(dialog(w));
    g_assert_false(w->closing);
    for (guint i = 0; i < 2; i++) {
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_draft_claim(store, id, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY);
        g_assert_true(ioc_window_needs_save(w));
        action(w, "win.close");
        respond(w, "discard");
        WAIT_UNTIL(dialog(w));
        g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog(w))), ==, "Could Not Remove Recovery Draft");
        if (!i) {
            gtk_text_buffer_insert_at_cursor(buffer(w, 0), " late", -1);
            respond(w, "leave");
            WAIT_UNTIL(!dialog(w) && enabled(w, "close"));
            g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 0))->str, ==, "discard me late");
        }
    }
    g_assert_cmpint(g_chmod(record, 0600), ==, 0);
    respond(w, "retry");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
    IocDraftScan summary;
    g_autoptr(GPtrArray) offers = ioc_draft_scan_startup(store, &summary, NULL);
    g_assert_nonnull(offers);
    g_assert_cmpuint(offers->len, ==, 0);
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void leave_draft(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-leave-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *w = draft_window(store, path);
    gtk_text_buffer_insert_at_cursor(buffer(w, 0), "saved", -1);
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    /* An unsafe stage prevents cleanup but leaves a recoverable publication. */
    g_autofree char *folder = g_path_get_dirname(record);
    g_autofree char *stage = g_build_filename(folder, ".stage", NULL);
    g_assert_cmpint(symlink("record", stage), ==, 0);
    action(w, "win.close");
    respond(w, "save");
    WAIT_UNTIL(!w->busy && dialog(w));
    g_assert_false(ioc_window_needs_save(w));
    g_autoptr(IocNotebook) saved = ioc_notebook_open(path, NULL);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(saved, 0))->str, ==, "saved");
    g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog(w))), ==, "Could Not Remove Recovery Draft");
    adw_dialog_close(dialog(w));
    WAIT_UNTIL(!dialog(w) && enabled(w, "close"));
    action(w, "win.close");
    WAIT_UNTIL(dialog(w));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Could Not Remove Recovery Draft");
    g_assert_true(adw_alert_dialog_has_response(alert, "leave"));
    g_assert_cmpstr(adw_alert_dialog_get_default_response(alert), ==, "stay");
    g_assert_cmpstr(adw_alert_dialog_get_close_response(alert), ==, "stay");
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(alert), "may still be recoverable"));
    respond(w, "leave");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    g_assert_true(g_file_test(stage, G_FILE_TEST_IS_SYMLINK));
    g_assert_cmpint(g_unlink(stage), ==, 0);
    IocDraftScan summary;
    g_autoptr(GPtrArray) offers = ioc_draft_scan_startup(store, &summary, NULL);
    g_assert_nonnull(offers);
    g_assert_cmpuint(offers->len, ==, 1);
    g_autoptr(IocDraftRecord) draft = ioc_draft_load(offers->pdata[0], NULL);
    g_assert_nonnull(draft);
    g_autofree char *json = ioc_notebook_serialize(saved, NULL);
    g_assert_cmpstr(draft->json, ==, json);
    g_assert_true(ioc_draft_discard(offers->pdata[0], NULL));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void blocked_save(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-busy-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *window = draft_window(store, path);
    g_autofd int lock = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    g_assert_cmpint(flock(lock, LOCK_EX), ==, 0);
    action(window, "win.save");
    WAIT_UNTIL(!window->busy && dialog(window));
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window))), "busy"));
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_false(ioc_window_needs_save(window));

    IocCell *cell = ioc_notebook_cell(window->book, 0);
    guint64 count = 1;
    g_assert_true(ioc_cell_set_execution(cell, &count, "[]", NULL));
    ioc_window_update(window);
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    GStatBuf before, after;
    g_assert_cmpint(g_stat(record, &before), ==, 0);
    count = 2;
    g_assert_true(ioc_cell_set_execution(cell, &count, "[]", NULL));
    action(window, "win.save");
    g_assert_true(window->busy);
    gtk_window_close(GTK_WINDOW(window));
    count = 3;
    const char *outputs = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"late\"}]";
    g_assert_true(ioc_cell_set_execution(cell, &count, outputs, NULL));
    ioc_window_update(window);
    WAIT_UNTIL(!window->busy && dialog(window));
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window))), "busy"));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    respond(window, "close");
    WAIT_UNTIL(enabled(window, "save-as") && enabled(window, "close"));
    WAIT_UNTIL(g_stat(record, &after) == 0 && after.st_ino != before.st_ino);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(flock(lock, LOCK_UN), ==, 0);
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    g_assert_nonnull(disk);
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(disk, 0), &count));
    g_autofree char *folder = g_path_get_dirname(record);
    g_autofree char *id = g_path_get_basename(folder);
    g_autoptr(IocDraft) lease = NULL;
    WAIT_UNTIL((lease = ioc_draft_claim(store, id, NULL)) != NULL);
    g_autoptr(IocDraftRecord) saved = ioc_draft_load(lease, NULL);
    g_assert_nonnull(saved);
    g_autoptr(IocNotebook) draft = ioc_notebook_parse(saved->json, saved->length, NULL);
    g_assert_nonnull(draft);
    check_execution(ioc_notebook_cell(draft, 0), 3, outputs);
    g_assert_true(ioc_draft_discard(lease, NULL));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static guint draft_count(const char *root)
{
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    g_assert_nonnull(dir);
    const char *id;
    guint count = 0;
    while ((id = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(root, id, "record", NULL);
        count += g_file_test(path, G_FILE_TEST_IS_REGULAR);
    }
    return count;
}

static void competing_windows(void)
{
    if (separate_display_client())
        return;
    if (g_test_subprocess() && !g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_log_set_writer_func(broadway_log, NULL, NULL);
    g_autofree char *dir = g_dir_make_tmp("iocaste-windows-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *copy = g_build_filename(dir, "copy.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *a = draft_window(store, path);
    IocWindow *b = open_window(path);
    gtk_text_buffer_insert_at_cursor(buffer(a, 0), "one", -1);
    gtk_text_buffer_insert_at_cursor(buffer(b, 0), "two", -1);
    WAIT_UNTIL(draft_count(root) == 2);
    action(a, "win.save");
    action(b, "win.save");
    WAIT_UNTIL(!a->busy && !b->busy);
    IocWindow *loser = dialog(a) ? a : b;
    IocWindow *winner = loser == a ? b : a;
    g_assert_null(dialog(winner));
    g_assert_false(ioc_window_needs_save(winner));
    g_assert_true(ioc_notebook_is_dirty(loser->book));
    respond(loser, "close");
    WAIT_UNTIL(!dialog(loser) && ioc_recovery_can_reuse(winner));
    g_assert_cmpuint(draft_count(root), ==, 1);
    gtk_text_buffer_undo(buffer(loser, 0));
    g_assert_false(ioc_notebook_is_dirty(loser->book));
    g_assert_true(ioc_window_needs_save(loser));
    gtk_text_buffer_redo(buffer(loser, 0));
    ioc_window_save(loser, copy);
    WAIT_UNTIL(!loser->busy && ioc_recovery_can_reuse(loser));
    g_assert_false(ioc_window_needs_save(loser));
    g_autoptr(IocNotebook) first = ioc_notebook_open(path, NULL);
    g_autoptr(IocNotebook) second = ioc_notebook_open(copy, NULL);
    g_assert_nonnull(first);
    g_assert_nonnull(second);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(first, 0))->str, ==, winner == a ? "one" : "two");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(second, 0))->str, ==, loser == a ? "one" : "two");
    gtk_window_destroy(GTK_WINDOW(a));
    gtk_window_destroy(GTK_WINDOW(b));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(copy), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void recovery_checkpoint(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-drafts-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    g_assert_nonnull(store);
    g_autoptr(IocNotebook) original = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(original, path, NULL));
    IocWindow *window = open_window(path);
    ioc_recovery_start(app, store);
    WAIT_UNTIL(enabled(window, "drafts"));
    GtkTextBuffer *text = buffer(window, 0);
    for (guint pass = 0; pass < 3; pass++) {
        gtk_text_buffer_insert_at_cursor(text, "draft only", -1);
        g_autofree char *record = NULL;
        WAIT_UNTIL((record = draft_record(root)) != NULL);
        g_autoptr(GPtrArray) offers = ioc_draft_scan(store, NULL, NULL);
        g_assert_nonnull(offers);
        g_assert_cmpuint(offers->len, ==, 0); /* A live draft belongs to its window. */
        g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(disk, 0))->str, ==, "");
        if (pass == 0) {
            gtk_text_buffer_undo(text);
        } else if (pass == 1) {
            action(window, "win.drafts");
            WAIT_UNTIL(ioc_recovery_can_reuse(window));
            g_assert_true(ioc_window_needs_save(window));
            gtk_text_buffer_undo(text);
            action(window, "win.drafts");
        } else {
            action(window, "win.save");
        }
        WAIT_UNTIL(!window->busy && ioc_recovery_can_reuse(window));
        g_assert_false(ioc_window_needs_save(window));
        g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
    }
    g_autoptr(IocNotebook) saved = ioc_notebook_open(path, NULL);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(saved, 0))->str, ==, "draft only");
    gtk_window_destroy(GTK_WINDOW(window));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void recovery_warning(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-coverage-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "large.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_autofree char *text = g_strnfill(17 * 1024 * 1024, 'a');
    g_autofree char *out = g_strdup_printf("[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"%s\"}]", text);
    g_clear_pointer(&text, g_free);
    guint64 count = 1;
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), &count, out, NULL));
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    IocWindow *w = open_window(path);
    ioc_recovery_start(app, store);
    WAIT_UNTIL(enabled(w, "drafts"));
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    for (guint pass = 0; pass < 2; pass++) {
        count++;
        out[strlen(out) - 4] = 'b';
        g_assert_true(ioc_cell_set_execution(cell, &count, out, NULL));
        ioc_window_update(w);
        AdwBanner *banner = NULL;
        WAIT_UNTIL((banner = ADW_BANNER(widget_part(GTK_WIDGET(w), ADW_TYPE_BANNER, NULL))) && adw_banner_get_revealed(banner));
        g_assert_nonnull(strstr(adw_banner_get_title(banner), "conservative size estimate"));
        g_assert_nonnull(strstr(adw_banner_get_title(banner), pass ? "draft is stale" : "No confirmed recovery draft"));
        if (!pass) {
            count++;
            g_assert_true(ioc_cell_set_execution(cell, &count, "[]", NULL));
            ioc_window_update(w);
            WAIT_UNTIL(!adw_banner_get_revealed(banner));
            g_assert_cmpuint(draft_count(root), ==, 1);
        } else {
            action(w, "win.save");
            WAIT_UNTIL(!w->busy && !adw_banner_get_revealed(banner) && ioc_recovery_can_reuse(w));
            g_assert_false(ioc_window_needs_save(w));
        }
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void recovery_quota(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-quota-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    IocWindow *w = draft_window(store, path);
    g_autoptr(GPtrArray) active = g_ptr_array_new_with_free_func((GDestroyNotify)ioc_draft_free);
    for (guint i = 0; i < IOC_DRAFT_MAX_RECORDS; i++) {
        IocDraft *draft = ioc_draft_create(store, NULL);
        g_assert_nonnull(draft);
        g_assert_true(ioc_draft_write(draft, "{}", 2, 1, NULL, NULL, NULL));
        g_ptr_array_add(active, draft);
    }
    gtk_text_buffer_set_text(buffer(w, 0), "unsaved", -1);
    AdwBanner *banner = NULL;
    WAIT_UNTIL((banner = ADW_BANNER(widget_part(GTK_WIDGET(w), ADW_TYPE_BANNER, NULL))) && adw_banner_get_revealed(banner));
    g_assert_nonnull(strstr(adw_banner_get_title(banner), "quota is full"));
    g_assert_nonnull(strstr(adw_banner_get_title(banner), "No confirmed recovery draft"));
    action(w, "win.drafts");
    WAIT_UNTIL(ioc_recovery_can_reuse(w));
    g_assert_false(adw_banner_get_revealed(banner));
    g_assert_true(ioc_window_needs_save(w));
    for (guint i = 0; i < active->len; i++)
        g_assert_true(ioc_draft_discard(active->pdata[i], NULL));
    gtk_window_destroy(GTK_WINDOW(w));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void recovery_copy(void)
{
    if (separate_display_client())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-copy-XXXXXX", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autofree char *path = g_build_filename(dir, "copy.ipynb", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    g_assert_nonnull(store);
    g_autoptr(IocNotebook) original = ioc_notebook_new();
    g_autofree char *digest = ioc_notebook_baseline_digest(original);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(original, 0), "initial", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(original, NULL);
    g_autoptr(IocDraft) lease = ioc_draft_create(store, NULL);
    g_assert_nonnull(lease);
    g_autofree char *id = g_strdup(ioc_draft_id(lease));
    g_assert_true(ioc_draft_write(lease, json, strlen(json), 1, "work.ipynb", digest, NULL));
    g_clear_pointer(&lease, ioc_draft_free);
    g_autofree char *record = draft_record(root);
    GStatBuf before, after;
    g_assert_cmpint(g_stat(record, &before), ==, 0);
    for (guint pass = 0; pass < 3; pass++) {
        IocWindow *window = open_window(NULL);
        ioc_recovery_start(app, store);
        WAIT_UNTIL(dialog(window));
        const char *body = adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window)));
        g_assert_nonnull(strstr(body, "work.ipynb"));
        g_assert_nonnull(strstr(body, "older than the original"));
        respond(window, pass ? "recover" : "later");
        WAIT_UNTIL(!dialog(window));
        if (!pass) {
            g_assert_null(other_window(window));
            g_assert_true(g_file_test(record, G_FILE_TEST_IS_REGULAR));
        } else {
            WAIT_UNTIL(other_window(window));
            IocWindow *copy = other_window(window);
            WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(copy)) && enabled(copy, "save"));
            gtk_window_destroy(GTK_WINDOW(window));
            g_assert_cmpint(copy->phase, ==, IOC_OFF);
            g_assert_null(ioc_notebook_path(copy->book));
            g_assert_true(ioc_window_needs_save(copy));
            g_assert_false(enabled(copy, "drafts"));
            g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy->book, 0))->str, ==,
                            pass == 1 ? "initial" : "second edit");
            if (pass == 1) {
                gtk_text_buffer_set_text(buffer(copy, 0), "second edit", -1);
                WAIT_UNTIL(g_stat(record, &after) == 0 && after.st_ino != before.st_ino);
                /* Generic disposal releases the lease, not the draft. */
                gtk_window_destroy(GTK_WINDOW(copy));
                WAIT_UNTIL((lease = ioc_draft_claim(store, id, NULL)) != NULL);
                g_autoptr(IocDraftRecord) saved = ioc_draft_load(lease, NULL);
                g_assert_nonnull(saved);
                g_assert_cmpstr(saved->origin, ==, "work.ipynb");
                g_assert_cmpstr(saved->baseline_sha256, ==, digest);
                g_clear_pointer(&lease, ioc_draft_free);
            } else {
                action(copy, "win.save");
                g_assert_true(copy->picker);
                WAIT_UNTIL(!copy->picker || dismiss_picker(copy));
                WAIT_UNTIL(!copy->picker);
                g_assert_true(ioc_window_needs_save(copy));
                g_assert_true(g_file_test(record, G_FILE_TEST_IS_REGULAR));
                g_assert_true(g_file_set_contents(path, "outside", -1, NULL));
                ioc_window_save(copy, path);
                WAIT_UNTIL(!copy->busy && dialog(copy));
                g_assert_null(ioc_notebook_path(copy->book));
                g_assert_true(ioc_window_needs_save(copy));
                g_autofree char *external = NULL;
                g_assert_true(g_file_get_contents(path, &external, NULL, NULL));
                g_assert_cmpstr(external, ==, "outside");
                respond(copy, "close");
                WAIT_UNTIL(!dialog(copy));
                g_assert_cmpint(g_unlink(path), ==, 0);
                ioc_window_save(copy, path);
                WAIT_UNTIL(!copy->busy && ioc_recovery_can_reuse(copy));
                g_assert_false(ioc_window_needs_save(copy));
                g_assert_cmpstr(ioc_notebook_path(copy->book), ==, path);
                g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
                gtk_window_destroy(GTK_WINDOW(copy));
            }
        }
        if (!pass)
            gtk_window_destroy(GTK_WINDOW(window));
        g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void failed_open(void)
{
    IocWindow *window = open_window("tests/fixtures");
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog(window)));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(window), "insert"));
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_null(ioc_notebook_path(window->book));
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(window), "insert"));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void read_only(void)
{
    IocWindow *window = open_window("tests/fixtures/extensions.ipynb");
    g_assert_true(GTK_IS_LABEL(ioc_editor_input(window, 1)));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    const char *json = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
                       "{\"id\":\"x\",\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"a\\u0000b\"},"
                       "{\"id\":\"y\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"a\\u0000b\"}]}";
    ioc_editor_reset(window, ioc_notebook_parse(json, strlen(json), NULL));
    WAIT_UNTIL(!window->build_source);
    g_assert_true(GTK_IS_LABEL(ioc_editor_input(window, 0)));
    g_assert_true(GTK_IS_LABEL(ioc_editor_input(window, 1)));
    g_assert_true(gtk_widget_get_visible(ioc_editor_input(window, 1)));
    g_autofree char *same = ioc_notebook_serialize(window->book, NULL);
    g_assert_cmpstr(same, ==, json);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void progressive(void)
{
    IocWindow *window = open_window(NULL);
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 1; i < 100; i++)
        ioc_notebook_insert(book, i, "code");
    ioc_editor_reset(window, book);
    g_assert_cmpuint(window->rows->len, ==, 1);
    g_assert_cmpuint(window->build_source, !=, 0);
    g_assert_false(enabled(window, "clear-all"));
    WAIT_UNTIL(window->rows->len > 1);
    g_assert_cmpuint(window->rows->len, <, 100);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    gtk_text_buffer_set_text(buffer(window, 1), "# Early edit", -1);
    WAIT_UNTIL(!window->build_source);
    g_assert_cmpuint(window->rows->len, ==, 101);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(book, 1))->str, ==, "# Early edit");
    g_assert_cmpstr(syntax(window, 1), ==, "markdown");
    g_assert_null(syntax(window, 2));
    ioc_editor_reset(window, ioc_notebook_open("tests/fixtures/mixed.ipynb", NULL));
    g_assert_cmpuint(window->build_source, !=, 0);
    gtk_window_destroy(GTK_WINDOW(window));
    WAIT_UNTIL(!gtk_application_get_windows(app));
}

static void offline_outputs(void)
{
    IocWindow *window = open_window("tests/fixtures/mixed.ipynb");
    WAIT_UNTIL(enabled(window, "kernel"));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(preview(window, 1), ==, "one\ntwo\n[stderr] warning\n42\nline 1\nline 2");
    g_assert_true(enabled(window, "run")); /* The selected Markdown cell previews locally. */
    action(window, "win.run-next");
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_cmpuint(window->selected, ==, 1);
    GtkTextBuffer *code = buffer(window, 1);
    gtk_text_buffer_insert_at_cursor(code, "# edit", -1);
    g_assert_cmpstr(cell_status(window, 1), ==, "Output from earlier source");
    gtk_text_buffer_undo(code);
    g_assert_cmpstr(cell_status(window, 1), ==, "");
    gtk_text_buffer_redo(code);
    action(window, "win.clear");
    g_assert_cmpstr(cell_status(window, 1), ==, "");
    guint64 count;
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(window->book, 1), &count));
    g_assert_cmpstr(preview(window, 1), ==, "");
    g_assert_true(ioc_notebook_is_dirty(window->book));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void check_output_marker(GtkWidget *card, const char *number, gboolean stacked, const char *tooltip)
{
    GtkLabel *in = g_object_get_data(G_OBJECT(card), "input-rail");
    GtkLabel *out = g_object_get_data(G_OBJECT(card), "output-rail");
    GtkLabel *prompt = g_object_get_data(G_OBJECT(card), "prompt");
    g_assert_cmpint(gtk_widget_get_visible(GTK_WIDGET(in)), ==, !stacked);
    g_assert_cmpint(gtk_widget_is_visible(GTK_WIDGET(prompt)), ==, stacked);
    g_assert_cmpstr(gtk_label_get_text(stacked ? prompt : in), ==, number);
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(out)));
    g_assert_cmpstr(gtk_label_get_text(out), ==, "↳");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(out)), ==, tooltip);
}

static void output_marker(void)
{
    IocWindow *window = open_window("tests/fixtures/mixed.ipynb");
    GtkWidget *card = g_ptr_array_index(window->rows, 1);
    IocCell *cell = ioc_notebook_cell(window->book, 1);
    check_output_marker(card, "[27]", FALSE, "5 outputs");

    /* The tooltip must refresh even when the prompt text does not change. */
    const char *stream = "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"ok\"}";
    g_autofree char *one = g_strdup_printf("[%s]", stream);
    guint64 count = 27;
    g_assert_true(ioc_cell_set_execution(cell, &count, one, NULL));
    ioc_results_show(card, cell, NULL);
    check_output_marker(card, "[27]", FALSE, "1 output");

    count = 1000;
    g_assert_true(ioc_cell_set_execution(cell, &count, one, NULL));
    ioc_results_show(card, cell, NULL);
    check_output_marker(card, "[1000]", TRUE, "1 output");

    g_autoptr(GString) many = g_string_new("[");
    for (guint i = 0; i < 100; i++) {
        if (i)
            g_string_append_c(many, ',');
        g_string_append(many, stream);
    }
    g_string_append_c(many, ']');
    count = 999;
    g_assert_true(ioc_cell_set_execution(cell, &count, many->str, NULL));
    ioc_results_show(card, cell, NULL);
    check_output_marker(card, "[999]", FALSE, "100 outputs");

    g_assert_true(ioc_cell_set_execution(cell, &count, "[]", NULL));
    ioc_results_show(card, cell, NULL);
    GtkLabel *out = g_object_get_data(G_OBJECT(card), "output-rail");
    g_assert_cmpstr(gtk_label_get_text(out), ==, "↳");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(out)), ==, "0 outputs");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void clear_all(void)
{
    IocWindow *window = open_window("tests/fixtures/mixed.ipynb");
    action(window, "win.clear-all");
    respond(window, "cancel");
    WAIT_UNTIL(!dialog(window));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 1)), ==, 5);
    guint64 count = 8;
    IocCell *last = ioc_notebook_cell(window->book, 3);
    g_assert_true(ioc_cell_set_execution(last, &count, "[]", NULL));
    action(window, "win.clear-all");
    respond(window, "clear");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_false(ioc_cell_execution_count(last, &count));
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(window->book, 1), &count));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 1)), ==, 0);
    g_assert_null(output_at(window, 1, 0));
    g_autofree char *saved = ioc_notebook_serialize(window->book, NULL);
    g_assert_nonnull(strstr(saved, "attachments"));
    g_assert_nonnull(strstr(saved, "text/latex"));
    g_assert_nonnull(strstr(saved, "6 * 7"));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *display_child(GtkWidget *slot)
{
    GtkWidget *child = adw_clamp_get_child(ADW_CLAMP(slot));
    if (GTK_IS_SCROLLED_WINDOW(child)) {
        GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
        if (GTK_IS_VIEWPORT(view))
            return gtk_viewport_get_child(GTK_VIEWPORT(view));
    }
    return child;
}

static GtkWidget *image_child(IocWindow *window, guint index, guint position)
{
    GtkWidget *slot = output_at(window, index, position);
    return ADW_IS_CLAMP(slot) ? display_child(slot) : NULL;
}

static GdkTexture *texture_at(IocWindow *window, guint index, guint position)
{
    GtkWidget *picture = image_child(window, index, position);
    if (!GTK_IS_PICTURE(picture))
        return NULL;
    return GDK_TEXTURE(gtk_picture_get_paintable(GTK_PICTURE(picture)));
}

static void check_three(IocWindow *window)
{
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 0)), ==, 3);
    for (guint i = 0; i < 3; i++) {
        WAIT_UNTIL(image_child(window, 0, i));
        GdkTexture *texture = texture_at(window, 0, i);
        g_assert_nonnull(texture);
        g_assert_cmpint(gdk_texture_get_width(texture), ==, 48);
        g_assert_cmpint(gdk_texture_get_height(texture), ==, 32);
        GtkPicture *picture = GTK_PICTURE(image_child(window, 0, i));
        g_assert_cmpstr(gtk_picture_get_alternative_text(picture), ==, "fallback");
        g_assert_cmpint(gtk_picture_get_content_fit(picture), ==, GTK_CONTENT_FIT_SCALE_DOWN);
        g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(output_at(window, 0, i))), ==, 24);
    }
    g_assert_null(output_at(window, 0, 3));
}

static void saved_graphics(void)
{
    IocWindow *window = open_window("tests/fixtures/three-results.ipynb");
    check_three(window);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gpointer texture = texture_at(window, 0, 0);
    g_object_add_weak_pointer(texture, &texture);
    action(window, "win.clear");
    g_assert_null(output_at(window, 0, 0));
    WAIT_UNTIL(!texture);
    gtk_window_destroy(GTK_WINDOW(window));
    window = open_window("tests/fixtures/opaque-output.ipynb");
    g_assert_cmpstr(preview(window, 0), ==, "before\nfallback\n[stderr] after");
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_window_destroy(GTK_WINDOW(window));
}

static const char sample_svg[] = "<svg xmlns='http://www.w3.org/2000/svg' width='30' height='20'><circle r='8'/></svg>";

static void image_fallbacks(void)
{
    IocWindow *window = open_window(NULL);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    /* A 7 x 5 solid purple JPEG, independent of any optional kernel packages. */
    const char *jpeg = "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgICAgMCAgIDAwMDBAYEBAQEBAgGBgUGCQgKCgkICQkKDA8M"
        "CgsOCwkJDRENDg8QEBEQCgwSExIQEw8QEBD/2wBDAQMDAwQDBAgEBAgQCwkLEBAQEBAQEBAQEBAQEBAQEBAQ"
        "EBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBD/wAARCAAFAAcDAREAAhEBAxEB/8QAFAABAAAAAAAA"
        "AAAAAAAAAAAACP/EABQQAQAAAAAAAAAAAAAAAAAAAAD/xAAVAQEBAAAAAAAAAAAAAAAAAAAHCP/EABQRAQAA"
        "AAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/ABucFIP/2Q==";
    g_autoptr(IocNotebook) fixture = ioc_notebook_open("tests/fixtures/three-results.ipynb", NULL);
    yyjson_val *first = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(fixture, 0)));
    const char *png = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(first, "data"), "image/png"));
    g_autofree char *outputs = g_strdup_printf(
        "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"first\"},"
        "{\"output_type\":\"display_data\",\"metadata\":{\"image/png\":{\"height\":8}},"
        "\"data\":{\"image/png\":[\"%.15s\",\"\\n\",\"%s\"],\"image/svg+xml\":\"<svg broken>\",\"text/plain\":\"png\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"%s\",\"image/svg+xml\":\"%s\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":[42],\"image/jpeg\":\"%s\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgo=\",\"text/plain\":\"<bad>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='9000' height='2'/>\",\"text/plain\":\"too wide\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"<b>unsafe</b>\",\"application/x-test+json\":1e400}},"
        "{\"output_type\":\"error\",\"ename\":\"Error\",\"evalue\":\"last\",\"traceback\":[]}]",
        png, png + 15, png, sample_svg, jpeg);
    g_assert_true(ioc_cell_set_execution(cell, NULL, outputs, NULL));
    ioc_results_show(g_ptr_array_index(window->rows, 0), cell, NULL);
    for (guint i = 1; i <= 5; i++)
        WAIT_UNTIL(image_child(window, 0, i));
    g_assert_nonnull(texture_at(window, 0, 1));
    g_assert_cmpint(gdk_texture_get_width(texture_at(window, 0, 1)), ==, 48);
    g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(output_at(window, 0, 1))), ==, 12);
    g_assert_nonnull(texture_at(window, 0, 2));
    g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(output_at(window, 0, 2))), ==, 30);
    g_assert_nonnull(texture_at(window, 0, 3));
    g_assert_cmpint(gdk_texture_get_width(texture_at(window, 0, 3)), ==, 7);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 4))), ==, "<bad>");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 5))), ==, "too wide");
    g_assert_cmpstr(preview(window, 0), ==, "first\n[Unsupported output: text/html, application/x-test+json]\nError: last");
    g_autofree char *same = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(same, ==, outputs);
    gtk_window_destroy(GTK_WINDOW(window));
}

/* Stand-ins for two independent decoders. Complete them in a chosen order
 * without relying on a race between a GTK frame and the sandbox. */
static GPtrArray *group_slots(const char *text)
{
    GPtrArray *slots = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(slots, g_object_ref_sink(gtk_label_new(text)));
    for (guint i = 0; i < 2; i++) {
        GtkWidget *slot = gtk_picture_new();
        ioc_result_loading(slot);
        g_ptr_array_add(slots, g_object_ref_sink(slot));
    }
    return slots;
}

static void grouped_graphics(void)
{
    g_autoptr(GtkWidget) parent = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    GtkWidget *one = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *two = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(parent), one);
    gtk_box_append(GTK_BOX(parent), two);
    gtk_box_append(GTK_BOX(one), gtk_label_new("old"));
    gtk_box_append(GTK_BOX(two), gtk_label_new("old"));
    GtkWidget *old = gtk_widget_get_first_child(one);
    g_autoptr(GPtrArray) stale = group_slots("stale");
    IocResultGroup *group = ioc_result_group_new();
    ioc_result_group_stage(group, one, stale);
    ioc_result_ready(stale->pdata[2]);
    g_assert_true(gtk_widget_get_first_child(one) == old);
    g_assert_null(gtk_widget_get_parent(stale->pdata[0]));
    ioc_result_group_free(group);

    group = ioc_result_group_new();
    g_autoptr(GPtrArray) a = group_slots("current");
    g_autoptr(GPtrArray) b = group_slots("current");
    ioc_result_group_stage(group, one, a);
    ioc_result_group_stage(group, two, b);
    ioc_result_ready(b->pdata[2]);
    ioc_result_ready(a->pdata[1]);
    ioc_result_ready(a->pdata[2]);
    g_assert_true(gtk_widget_get_first_child(one) == old);
    g_assert_null(gtk_widget_get_parent(b->pdata[0]));
    ioc_result_ready(b->pdata[1]);
    ioc_result_ready(stale->pdata[1]);
    g_assert_true(gtk_widget_get_first_child(one) == a->pdata[0]);
    g_assert_true(gtk_widget_get_last_child(one) == a->pdata[2]);
    g_assert_true(gtk_widget_get_first_child(two) == b->pdata[0]);
    g_assert_null(gtk_widget_get_parent(stale->pdata[1]));
    ioc_result_group_free(group);

    /* Removing one view must not strand its peer or revive a detached box. */
    group = ioc_result_group_new();
    g_autoptr(GPtrArray) gone = group_slots("removed");
    g_autoptr(GPtrArray) empty = g_ptr_array_new();
    ioc_result_group_stage(group, two, gone);
    ioc_result_group_stage(group, one, empty);
    g_assert_nonnull(gtk_widget_get_first_child(one));
    gtk_box_remove(GTK_BOX(parent), two);
    g_assert_null(gtk_widget_get_first_child(one));
    ioc_result_ready(gone->pdata[1]);
    ioc_result_ready(gone->pdata[2]);
    g_assert_null(gtk_widget_get_parent(gone->pdata[0]));
    ioc_result_group_free(group);
}

static void grouped_refresh(void)
{
    g_autoptr(GtkWidget) box = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    gtk_box_append(GTK_BOX(box), gtk_label_new("old"));
    IocResultGroup *group = ioc_result_group_new();
    g_autoptr(GPtrArray) slots = group_slots("superseded");
    g_object_set_data(G_OBJECT(slots->pdata[1]), "revision", GUINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(slots->pdata[1]), "ioc-preview", "same");
    ioc_result_group_stage(group, box, slots);
    ioc_result_group_hold(group);
    ioc_result_ready(slots->pdata[2]);
    IocBlock label = { .text = "new" }, image = { .text = "same", .revision = 1 };
    g_autoptr(GPtrArray) blocks = g_ptr_array_new();
    g_ptr_array_add(blocks, &label);
    g_ptr_array_add(blocks, &image);
    ioc_result_group_render(group, box, blocks);
    ioc_result_group_commit(group);
    g_assert_true(ioc_result_group_pending(group));
    /* Finish the shared job between accepting an update and its redraw. */
    ioc_result_group_hold(group);
    ioc_result_ready(slots->pdata[1]);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box))), ==, "old");
    label.text = "latest";
    ioc_result_group_render(group, box, blocks);
    ioc_result_group_commit(group);
    g_assert_true(gtk_widget_get_last_child(box) == slots->pdata[1]);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box))), ==, "latest");
    g_assert_null(gtk_widget_get_parent(slots->pdata[2]));

    /* A preceding record may have consumed the preview budget, even when
     * the following bundle itself is byte-identical. */
    image.truncated = TRUE;
    image.text = "truncated";
    ioc_result_group_render(group, box, blocks);
    image.truncated = FALSE;
    image.text = "complete";
    ioc_result_group_render(group, box, blocks);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_last_child(box))), ==, "complete");
    ioc_result_group_free(group);
}

static void preview_budget(gconstpointer data)
{
    gboolean shorten = GPOINTER_TO_INT(data);
    IocWindow *window = open_window(NULL);
    for (guint i = 0; i < 2; i++)
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "code"));
    GtkWidget *live = window->rows->pdata[0], *patched = window->rows->pdata[1];
    IocCell *cell = ioc_notebook_cell(window->book, 1);
    g_autoptr(GtkWidget) box = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    IocResultGroup *group = ioc_result_group_new();
    g_autoptr(IocOutput) out = ioc_output_new();
    /* Eight bytes fit P but not the ten-byte quoted JSON. Neither is truncated. */
    g_autofree char *fill = g_strnfill(IOC_OUTPUT_PREVIEW_LIMIT - 8, 'x');
    static const char format[] = "{\"transient\":{\"display_id\":\"first\"},\"data\":{\"text/plain\":\"%s\"}}";
    g_autofree char *large = g_strdup_printf(format, fill);
    g_autofree char *small = g_strdup_printf(format, "x");
    g_assert_true(ioc_output_push(out, "display_data", shorten ? large : small, NULL));
    const char *bundle = "{\"data\":{\"application/json\":\"abcdefgh\",\"text/plain\":\"P\"}}";
    for (guint i = 0; i < 3; i++)
        g_assert_true(ioc_output_push(out, "display_data", bundle, NULL));
    g_autofree char *svg = g_strdup_printf("{\"data\":{\"image/svg+xml\":\"%s\",\"text/plain\":\"alt\"}}", sample_svg);
    g_assert_true(ioc_output_push(out, "display_data", svg, NULL));

    g_autofree char *before = ioc_output_json(out);
    g_assert_true(ioc_cell_set_execution(cell, NULL, before, NULL));
    ioc_results_show(live, NULL, out);
    ioc_results_show(patched, cell, NULL);
    g_autoptr(GPtrArray) initial = ioc_output_blocks(out, TRUE);
    g_assert_false(((IocBlock *)initial->pdata[1])->truncated);
    ioc_result_group_render(group, box, initial);
    g_assert_true(ioc_result_group_pending(group));
    const char *start = shorten ? "P" : "\"abcdefgh\"";
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 0, 1))), ==, start);
    g_assert_true(ioc_results_present(patched, cell, 2, "text/plain", "P"));
    GtkWidget *chosen = output_at(window, 1, 2), *panel = output_at(window, 1, 3);
    g_object_set_data(G_OBJECT(panel), "widget-panel", panel);
    g_autoptr(GtkWidget) loading = g_object_ref(output_at(window, 1, 4));
    g_assert_true(ioc_result_pending(loading));

    g_assert_true(ioc_output_push(out, "update_display_data", shorten ? small : large, NULL));
    g_autofree char *after = ioc_output_json(out);
    g_assert_true(ioc_cell_set_execution(cell, NULL, after, NULL));
    g_autoptr(GArray) changes = g_array_new(FALSE, FALSE, sizeof(guint));
    guint first = 0;
    g_array_append_val(changes, first);
    ioc_results_show(live, NULL, out);
    ioc_results_patch(G_OBJECT(patched), cell, changes);
    g_assert_true(output_at(window, 1, 4) == loading);
    g_assert_true(ioc_result_pending(loading));
    g_autoptr(GPtrArray) updated = ioc_output_blocks(out, TRUE);
    g_assert_false(((IocBlock *)updated->pdata[1])->truncated);
    ioc_result_group_render(group, box, updated);
    IocCell *other = ioc_notebook_cell(window->book, 2);
    g_assert_true(ioc_cell_set_execution(other, NULL, after, NULL));
    ioc_results_show(window->rows->pdata[2], other, NULL);
    WAIT_UNTIL(!ioc_result_group_pending(group));
    const char *fresh = gtk_label_get_text(GTK_LABEL(output_at(window, 2, 1)));
    const char *running = gtk_label_get_text(GTK_LABEL(output_at(window, 0, 1)));
    const char *saved = gtk_label_get_text(GTK_LABEL(output_at(window, 1, 1)));
    const char *grouped = gtk_label_get_text(GTK_LABEL(gtk_widget_get_next_sibling(gtk_widget_get_first_child(box))));
    g_test_message("fresh=%s, live=%s, patched=%s, grouped=%s", fresh, running, saved, grouped);
    g_assert_cmpstr(fresh, ==, shorten ? "\"abcdefgh\"" : "P");
    g_assert_cmpstr(running, ==, fresh);
    g_assert_cmpstr(saved, ==, fresh);
    g_assert_cmpstr(grouped, ==, fresh);
    const char *mime;
    g_assert_true(ioc_results_choice(patched, 2, &mime));
    g_assert_cmpstr(mime, ==, "text/plain");
    g_assert_true(output_at(window, 1, 2) == chosen);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(chosen)), ==, "P");
    g_assert_true(output_at(window, 1, 3) == panel);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(panel)), ==, start);
    ioc_result_group_free(group);
    gtk_window_destroy(GTK_WINDOW(window));
}

/* An invalid surface can be declined synchronously (no GL) or by the mesh
 * worker. Neither case can rely on map to start the selected alternative. */
static void grouped_fallback(void)
{
    g_autoptr(GtkWidget) box = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    GtkWidget *old = gtk_label_new("previous");
    gtk_box_append(GTK_BOX(box), old);
    g_autoptr(IocOutput) out = ioc_output_new();
    g_assert_true(ioc_output_push(out, "display_data", "{\"data\":{\"" IOC_MESH_MIME "\":{\"data\":["
        "{\"type\":\"surface\",\"z\":[[1,null],[3,4]]}]},\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='12' height='12'><rect width='12' height='12'/></svg>\"}}", NULL));
    g_assert_true(ioc_output_push(out, "display_data", "{\"data\":{\"image/png\":\"bad!\",\"text/plain\":\"literal\"}}", NULL));
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(out, TRUE);
    g_autoptr(GPtrArray) slots = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < blocks->len; i++)
        g_ptr_array_add(slots, g_object_ref_sink(ioc_result_render(blocks->pdata[i], NULL)));
    IocResultGroup *group = ioc_result_group_new();
    ioc_result_group_stage(group, box, slots);
    g_assert_true(gtk_widget_get_first_child(box) == old);
    WAIT_UNTIL(!ioc_result_group_pending(group));
    GtkWidget *image = gtk_widget_get_first_child(box);
    if (GTK_IS_BOX(image))
        image = gtk_widget_get_first_child(image);
    g_assert_true(GTK_IS_PICTURE(adw_clamp_get_child(ADW_CLAMP(image))));
    GtkWidget *text = adw_clamp_get_child(ADW_CLAMP(gtk_widget_get_last_child(box)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(text)), ==, "literal");
    ioc_result_group_free(group);
}

static void replacing_graphics(void)
{
    IocWindow *window = open_window(NULL);
    GtkWidget *card = g_ptr_array_index(window->rows, 0);
    g_autoptr(IocOutput) out = ioc_output_new();
    const char *image = "{\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
                        "width='10' height='12'><rect width='10' height='12'/></svg>\"}}";
    const char *changing = "{\"transient\":{\"display_id\":\"id\"},\"data\":{\"image/svg+xml\":"
                           "\"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='12'/>\"}}";
    g_assert_true(ioc_output_push(out, "display_data", changing, NULL));
    g_assert_true(ioc_output_push(out, "display_data", image, NULL));
    ioc_results_show(card, NULL, out);
    g_autoptr(GtkWidget) removed = g_object_ref(output_at(window, 0, 0));
    GtkWidget *unchanged = output_at(window, 0, 1);
    g_assert_true(ioc_output_push(out, "update_display_data",
        "{\"transient\":{\"display_id\":\"id\"},\"data\":{\"text/plain\":\"replacement\"}}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_null(gtk_widget_get_parent(removed));
    g_assert_true(unchanged == output_at(window, 0, 1));
    WAIT_UNTIL(image_child(window, 0, 1));
    GdkTexture *kept = texture_at(window, 0, 1);
    g_assert_nonnull(kept);
    g_assert_null(adw_clamp_get_child(ADW_CLAMP(removed)));
    g_assert_cmpstr(preview(window, 0), ==, "replacement");
    g_assert_true(ioc_output_push(out, "update_display_data", changing, NULL));
    ioc_results_show(card, NULL, out);
    WAIT_UNTIL(texture_at(window, 0, 0));
    g_assert_true(unchanged == output_at(window, 0, 1));
    g_assert_true(kept == texture_at(window, 0, 1));
    /* The previous graphic must still occupy its slot before the main loop
     * gets a chance to finish either asynchronous replacement. */
    g_autoptr(GdkTexture) prior = g_object_ref(texture_at(window, 0, 0));
    g_assert_true(ioc_output_push(out, "update_display_data", changing, NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(texture_at(window, 0, 0) == prior);
    g_assert_true(ioc_output_push(out, "update_display_data",
        "{\"transient\":{\"display_id\":\"id\"},\"data\":{\"image/svg+xml\":"
        "\"<svg xmlns='http://www.w3.org/2000/svg' width='23' height='12'/>\"}}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(texture_at(window, 0, 0) == prior);
    WAIT_UNTIL(texture_at(window, 0, 0) != prior);
    g_assert_nonnull(texture_at(window, 0, 0));
    g_assert_cmpint(gdk_texture_get_width(texture_at(window, 0, 0)), ==, 23);
    g_assert_true(ioc_output_push(out, "update_display_data",
        "{\"transient\":{\"display_id\":\"id\"},\"data\":{\"image/png\":\"bad\",\"text/plain\":\"failed\"}}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_nonnull(texture_at(window, 0, 0));
    WAIT_UNTIL(GTK_IS_LABEL(image_child(window, 0, 0)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 0))), ==, "failed");
    g_autoptr(GtkWidget) held = g_object_ref(output_at(window, 0, 0));
    g_assert_true(ioc_output_push(out, "update_display_data", changing, NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(ioc_result_pending(held));
    g_assert_true(ioc_output_push(out, "clear_output", "{\"wait\":true}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(unchanged == output_at(window, 0, 1));
    g_assert_true(ioc_output_push(out, "stream", "{\"text\":\"after\"}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_null(output_at(window, 0, 1));
    g_assert_false(ioc_result_pending(held));
    g_assert_cmpstr(preview(window, 0), ==, "after");
    for (guint i = 0; i < 20; i++)
        g_assert_true(ioc_output_push(out, "display_data", image, NULL));
    ioc_results_show(card, NULL, out);
    gtk_window_destroy(GTK_WINDOW(window));
    /* Drain any late completions while rendering a different notebook. */
    window = open_window("tests/fixtures/three-results.ipynb");
    check_three(window);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void long_output(void)
{
    IocWindow *window = open_window(NULL);
    GtkWidget *card = g_ptr_array_index(window->rows, 0);
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autofree char *payload = g_strnfill(5000, 'x');
    g_autofree char *json = g_strdup_printf("{\"text\":\"%s\"}", payload);
    g_assert_true(ioc_output_push(out, "stream", json, NULL));
    ioc_results_show(card, NULL, out);
    GtkWidget *scroll = output_at(window, 0, 0);
    g_assert_true(GTK_IS_SCROLLED_WINDOW(scroll));
    GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(view)));
    GtkTextBuffer *log = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    g_assert_cmpint(gtk_text_buffer_get_char_count(log), ==, 5000);
    g_assert_true(ioc_output_push(out, "stream", "{\"text\":\"λ\"}", NULL));
    ioc_results_show(card, NULL, out);
    ioc_results_show(card, NULL, out);
    g_assert_true(scroll == output_at(window, 0, 0));
    g_assert_cmpint(gtk_text_buffer_get_char_count(log), ==, 5001);
    g_assert_true(ioc_output_push(out, "clear_output", "{}", NULL));
    g_assert_true(ioc_output_push(out, "stream", "{\"text\":\"replaced\"}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_cmpstr(preview(window, 0), ==, "replaced");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void offline_driver(void)
{
    /* Even if the driver regresses, only inspect environment and registration.
     * Never run a selected test or open a notebook with these inputs. */
    const char *selectors[] = {
        "IOC_LIVE_KERNEL", "IOC_LOAD_FIXTURES", "M1_DIR", "M1_MODE", "M1_SUITE",
        "M25_NOTEBOOK", "M25_SAVE", "M3_NOTEBOOK", "M3_LIVE", "M4_NOTEBOOK",
        "M4_LIVE", "M4_SNAPSHOTS", "M5_REPLACE", "M6_PICKER", "M6_EXECUTE",
        "IOC_M7", "IOC_M7_PROFILE", "IOC_M8_NOTEBOOK", "IOC_M9_NOTEBOOK",
        "IOC_M10_NOTEBOOK", "IOC_M10_CHOICES", "IOC_M10_SCIENCE",
    };
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE);
    g_autofree char *broadway = test_tool("broadway");
    const char *args[3 + G_N_ELEMENTS(selectors) + 1] = {
        broadway, "printenv", "IOC_CELL_POINTER",
    };
    g_subprocess_launcher_setenv(launcher, "IOC_CELL_POINTER", "pointer", TRUE);
    for (guint i = 0; i < G_N_ELEMENTS(selectors); i++) {
        g_subprocess_launcher_setenv(launcher, selectors[i], "1", TRUE);
        args[3 + i] = selectors[i];
    }
    g_autoptr(GSubprocess) flags = g_subprocess_launcher_spawnv(launcher, args, NULL);
    g_assert_nonnull(flags);
    g_autofree char *output = NULL;
    g_assert_true(g_subprocess_communicate_utf8(flags, NULL, NULL, &output, NULL, NULL));
    g_assert_cmpint(g_subprocess_get_exit_status(flags), ==, 1); /* Some names absent. */
    g_assert_true(g_str_has_suffix(output, "pointer\n"));

    g_autofree char *binary = test_tool("test-gui");
    g_autoptr(GSubprocess) suite = g_subprocess_launcher_spawn(launcher, NULL, broadway, binary, "-l", NULL);
    g_assert_nonnull(suite);
    g_autofree char *listing = NULL;
    g_assert_true(g_subprocess_communicate_utf8(suite, NULL, NULL, &listing, NULL, NULL));
    g_assert_true(g_subprocess_get_successful(suite));
    g_assert_nonnull(strstr(listing, "/gui/offline-outputs"));
    g_assert_null(strstr(listing, "/live/"));
}

static void language_hints(void)
{
    static const char json[] = "{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{"
        "\"kernelspec\":{\"name\":\"example\",\"display_name\":\"Example\",\"language\":\"unknown-dialect\"},"
        "\"language_info\":{\"name\":\"python\",\"mimetype\":\"text/x-sh\"}},\"cells\":["
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"42\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Title\"}]}";
    IocWindow *window = open_window(NULL);
    IocNotebook *book = ioc_notebook_parse(json, sizeof json - 1, NULL);
    g_assert_nonnull(book);
    ioc_editor_reset(window, book);
    WAIT_UNTIL(!window->build_source);
    g_assert_cmpstr(syntax(window, 0), ==, "python3");
    g_assert_cmpstr(ioc_notebook_language(book), ==, "unknown-dialect");
    CylleneKernelInfo shell = { .language_name = "unknown-shell", .mimetype = "text/x-sh" };
    ioc_editor_highlight(window, &shell);
    g_assert_cmpstr(syntax(window, 0), ==, "sh");
    g_assert_cmpstr(syntax(window, 1), ==, "markdown");
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_set_kernel(book, "other", "Other", "unknown-other", NULL));
    ioc_editor_highlight(window, NULL);
    g_assert_null(syntax(window, 0));
    ioc_editor_highlight(window, &(CylleneKernelInfo){ .language_name = "Python" });
    g_assert_cmpstr(syntax(window, 0), ==, "python3");
    g_assert_true(ioc_notebook_set_kernel(book, "known", "Known", "python", NULL));
    ioc_editor_highlight(window, &shell);
    g_assert_cmpstr(syntax(window, 0), ==, "python3");
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    ioc_editor_highlight(window, NULL);
    g_assert_cmpstr(syntax(window, 0), ==, "python3");
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(book));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void missing_kernel(void)
{
    IocWindow *window = open_window(NULL);
    WAIT_UNTIL(enabled(window, "kernel"));
    IocNotebook *book = ioc_notebook_new();
    g_autofree char *missing = g_uuid_string_random();
    g_assert_true(ioc_notebook_set_kernel(book, missing, "Not installed", "example", NULL));
    ioc_editor_reset(window, book);
    GtkWidget *selector = gtk_menu_button_get_child(GTK_MENU_BUTTON(window->kernel_button));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_last_child(selector))), ==, missing);
    g_assert_false(enabled(window, "start"));
    g_assert_false(enabled(window, "run-all"));
    g_assert_false(enabled(window, "run"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.kernel", "s", ""));
    g_assert_null(ioc_notebook_kernel(window->book));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static IocWindow *with_kernel(void)
{
    IocWindow *window = open_window(NULL);
    WAIT_UNTIL(enabled(window, "kernel"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.kernel", "s", kernel));
    g_assert_cmpstr(ioc_notebook_kernel(window->book), ==, kernel);
    g_assert_true(enabled(window, "start"));
    g_assert_true(enabled(window, "run"));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    return window;
}

static void wait_idle(IocWindow *window)
{
    gint64 deadline = g_get_monotonic_time() + 70 * G_TIME_SPAN_SECOND;
    while (window->phase != IOC_IDLE) {
        if (dialog(window))
            g_error("Kernel: %s", adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window))));
        if (g_get_monotonic_time() >= deadline)
            g_error("Timed out in phase %d", window->phase);
        if (!g_main_context_iteration(NULL, FALSE))
            g_usleep(500);
    }
    g_assert_null(dialog(window));
    g_assert_true(enabled(window, "save"));
}

static void run_text(IocWindow *window, guint index, const char *code)
{
    ioc_editor_focus(window, index);
    gtk_text_buffer_set_text(buffer(window, index), code, -1);
    g_assert_true(enabled(window, "run"));
    action(window, "win.run");
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
}

static GdkTexture *first_image(IocWindow *window, guint index)
{
    for (guint i = 0; output_at(window, index, i); i++) {
        GdkTexture *texture = texture_at(window, index, i);
        if (texture)
            return texture;
    }
    return NULL;
}

static void check_smoke_scalar(IocWindow *window, guint index)
{
    IocCell *cell = ioc_notebook_cell(window->book, index);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell, &count));
    if (g_ascii_strcasecmp(ioc_notebook_language(window->book), "r") == 0) {
        /* IRkernel also supplies TeX. Its picture or literal fallback is inside a clamp. */
        yyjson_val *item = yyjson_arr_get_first(ioc_cell_outputs(cell));
        g_autofree char *plain = ioc_output_copy_plain(yyjson_obj_get(item, "data"));
        g_assert_cmpstr(plain, ==, "[1] 42");
        WAIT_UNTIL(texture_at(window, index, 0) || GTK_IS_LABEL(image_child(window, index, 0)));
        GtkWidget *child = image_child(window, index, 0);
        if (GTK_IS_LABEL(child))
            g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(child)), ==, plain);
        g_test_message("%s [count %" G_GUINT64_FORMAT "]: %s", kernel, count, plain);
    } else {
        const char *text = preview(window, index);
        g_assert_nonnull(strstr(text, "42"));
        g_test_message("%s [count %" G_GUINT64_FORMAT "]: %s", kernel, count, text);
    }
}

static void smoke(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "6 * 7", -1);
    action(window, "win.run-next");
    g_assert_cmpuint(window->selected, ==, 1);
    g_assert_cmpint(window->phase, ==, IOC_STARTING);
    g_assert_true(enabled(window, "save"));
    g_assert_true(enabled(window, "save-as"));
    g_assert_false(enabled(window, "kernel"));
    wait_idle(window);
    check_smoke_scalar(window, 0);
    const char *language = ioc_notebook_language(window->book);
    const char *failure = NULL, *graphic = NULL;
    if (g_ascii_strcasecmp(language, "julia") == 0) {
        failure = "error(\"test failure\")";
        graphic = "struct IocastePlot end\n"
                  "Base.show(io::IO, ::MIME\"image/svg+xml\", ::IocastePlot) = print(io, "
                  "\"<svg xmlns='http://www.w3.org/2000/svg' width='120' height='80'>"
                  "<circle cx='60' cy='40' r='36' fill='purple'/></svg>\")\nIocastePlot()";
    } else if (g_ascii_strcasecmp(language, "r") == 0) {
        failure = "stop('test failure')";
        graphic = "plot(1:5, (1:5)^2)";
    } else if (g_ascii_strcasecmp(language, "Wolfram Language") == 0) {
        graphic = "Image[{{0.,1.},{1.,0.}}]";
    }
    if (failure) {
        run_text(window, 1, failure);
        wait_idle(window);
        g_assert_nonnull(strstr(preview(window, 1), "test failure"));
        run_text(window, 1, "40 + 2");
        wait_idle(window);
        check_smoke_scalar(window, 1);
    }
    if (graphic) {
        run_text(window, 1, graphic);
        wait_idle(window);
        g_test_message("%s: %u output(s) · %.200s", language,
                       ioc_cell_output_count(ioc_notebook_cell(window->book, 1)), preview(window, 1));
        WAIT_UNTIL(first_image(window, 1));
        GdkTexture *texture = first_image(window, 1);
        g_test_message("%s: decoded %d × %d", language, gdk_texture_get_width(texture),
                       gdk_texture_get_height(texture));
    }
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_null(dialog(window));
    g_assert_true(enabled(window, "kernel"));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void add_code(IocWindow *window, const char *code)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "code"));
    gtk_text_buffer_set_text(buffer(window, window->selected), code, -1);
}

/* Exercise the actual capture handler without injecting input into a desktop. */
static gboolean press_on(GtkWidget *view, guint key, GdkModifierType modifiers)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(view);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(controllers, i);
        if (g_strcmp0(gtk_event_controller_get_name(controller), "iocaste-editor") == 0) {
            gboolean handled = FALSE;
            g_signal_emit_by_name(controller, "key-pressed", key, 0u, modifiers, &handled);
            return handled;
        }
    }
    g_error("No editor key controller");
}

static gboolean press(IocWindow *window, guint key, GdkModifierType modifiers)
{
    return press_on(ioc_editor_input(window, window->selected), key, modifiers);
}

static void cell_keys(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "raw"));
    gtk_text_buffer_set_text(buffer(window, 1), "one\ntwo", -1);
    g_assert_true(press(window, GDK_KEY_Return, GDK_ALT_MASK));
    g_assert_cmpuint(window->selected, ==, 2);
    g_assert_true(press(window, GDK_KEY_Up, GDK_ALT_MASK | GDK_SHIFT_MASK));
    g_assert_cmpuint(window->anchor, ==, 2);
    g_assert_cmpuint(window->selected, ==, 1);
    g_assert_true(press(window, GDK_KEY_Up, GDK_ALT_MASK | GDK_CONTROL_MASK));
    g_assert_cmpuint(window->anchor, ==, 1);
    g_assert_cmpuint(window->selected, ==, 0);
    g_assert_true(press(window, GDK_KEY_Escape, 0));
    g_assert_cmpuint(window->anchor, ==, 0);
    g_assert_true(press(window, GDK_KEY_Up, GDK_ALT_MASK));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "one\ntwo");
    g_assert_true(press(window, GDK_KEY_Down, GDK_ALT_MASK));
    g_assert_cmpuint(window->selected, ==, 1);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void click_preview(GtkWidget *box, int presses)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(box);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_CLICK(controller)) {
            g_signal_emit_by_name(controller, "pressed", presses, 1.0, 1.0);
            return;
        }
    }
    g_error("No Markdown click gesture");
}

static GtkWidget *check_markdown(IocWindow *window, guint index, gboolean rendered)
{
    g_assert_cmpuint(window->selected, ==, index);
    GtkWidget *card = g_ptr_array_index(window->rows, index);
    GtkWidget *box = g_object_get_data(G_OBJECT(card), "markdown-preview");
    GtkWidget *toggle = g_object_get_data(G_OBJECT(card), "markdown-toggle");
    GtkWidget *input = ioc_editor_input(window, index);
    g_assert_true(GTK_IS_BOX(box));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(box)), ==, GTK_ORIENTATION_VERTICAL);
    g_assert_true(gtk_widget_get_focusable(box));
    g_assert_true(GTK_IS_BUTTON(toggle));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(toggle)), ==, rendered ? "Edit" : "Preview");
    g_assert_true(gtk_widget_is_visible(toggle));
    g_assert_true(gtk_widget_is_sensitive(toggle));
    g_assert_true(GTK_SOURCE_IS_VIEW(input));
    g_assert_cmpint(gtk_widget_get_visible(input), ==, !rendered);
    g_assert_cmpint(gtk_widget_get_visible(box), ==, rendered);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(window)) == (rendered ? box : input));
    if (rendered) {
        g_assert_nonnull(gtk_widget_get_first_child(box));
    } else {
        g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
        g_assert_null(gtk_widget_get_first_child(box));
    }
    return box;
}

static void markdown_preview(void)
{
    IocWindow *window = open_window("tests/fixtures/mixed.ipynb");
    WAIT_UNTIL(enabled(window, "kernel"));
    GtkWidget *box = check_markdown(window, 0, TRUE);
    GtkWidget *card = g_ptr_array_index(window->rows, 0);
    GtkWidget *toggle = g_object_get_data(G_OBJECT(card), "markdown-toggle");
    GtkTextBuffer *text = buffer(window, 0);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *original = g_strdup(ioc_cell_source(cell)->str);
    g_assert_false(gtk_text_buffer_get_can_undo(text));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);

    g_assert_false(enabled(window, "split"));
    g_assert_true(press_on(box, GDK_KEY_Return, 0));
    check_markdown(window, 0, FALSE);
    g_assert_true(enabled(window, "split"));
    g_assert_false(press(window, GDK_KEY_Return, 0));
    gtk_text_buffer_insert_at_cursor(text, "Note\n\n", -1);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 0, TRUE);
    g_assert_false(enabled(window, "split"));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    click_preview(box, 1);
    check_markdown(window, 0, TRUE);
    click_preview(box, 2);
    check_markdown(window, 0, FALSE);
    g_assert_true(buffer(window, 0) == text);
    g_assert_true(gtk_text_buffer_get_can_undo(text));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    gtk_text_buffer_undo(text);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, original);
    g_assert_false(ioc_notebook_is_dirty(window->book));

    g_signal_emit_by_name(toggle, "clicked");
    check_markdown(window, 0, TRUE);
    action(window, "win.next");
    g_assert_cmpuint(window->selected, ==, 1);
    g_signal_emit_by_name(toggle, "clicked");
    check_markdown(window, 0, FALSE);
    g_assert_true(press(window, GDK_KEY_Return, GDK_SHIFT_MASK));
    g_assert_true(gtk_widget_get_visible(box));
    g_assert_cmpuint(window->selected, ==, 1);
    GtkWidget *hidden = g_ptr_array_index(window->rows, 1);
    GtkWidget *reveal = g_object_get_data(G_OBJECT(hidden), "show-source");
    g_assert_true(GTK_IS_BUTTON(reveal));
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(window, 1)));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(window)) == reveal);
    g_signal_emit_by_name(reveal, "clicked");
    g_assert_true(gtk_widget_is_visible(ioc_editor_input(window, 1)));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(window)) == ioc_editor_input(window, 1));
    action(window, "win.previous");
    check_markdown(window, 0, TRUE);
    g_assert_true(press_on(box, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 0, TRUE);
    g_assert_true(press_on(box, GDK_KEY_Return, GDK_SHIFT_MASK));
    g_assert_cmpuint(window->selected, ==, 1);
    g_assert_cmpuint(window->rows->len, ==, 4);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_null(dialog(window));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *markdown_sample(IocWindow *window, const char *source)
{
    GtkWidget *card = g_ptr_array_index(window->rows, window->selected);
    GtkWidget *box = g_object_get_data(G_OBJECT(card), "markdown-preview");
    if (gtk_widget_get_visible(box))
        g_assert_true(press_on(box, GDK_KEY_Return, 0));
    gtk_text_buffer_set_text(buffer(window, window->selected), source, -1);
    action(window, "win.run");
    return gtk_widget_get_first_child(check_markdown(window, window->selected, TRUE));
}

static void markdown_formatting(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    GtkWidget *title = markdown_sample(window,
        "# Δ & **strong**\n\n*first*\n`a < b` ~~old~~  \nsecond\n\n---\n\n"
        "> quote\n\n3. ordered\n   - nested\n4. later\n\n- [x] done\n- [ ] todo\n\n"
        "```c\nif (a < b && c) **p;\n```\n\n    indented\n\n"
        "| Left | Middle | Right |\n| :--- | :---: | ---: |\n| a | *b* | c |\n");
    g_assert_true(gtk_widget_has_css_class(title, "title-1"));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "Δ & strong");
    g_assert_nonnull(strstr(gtk_label_get_label(GTK_LABEL(title)), "<b>strong</b>"));
    GtkWidget *body = gtk_widget_get_next_sibling(title);
    g_assert_true(gtk_label_get_selectable(GTK_LABEL(body)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(body)), ==, "first a < b old\nsecond");
    const char *markup = gtk_label_get_label(GTK_LABEL(body));
    g_assert_nonnull(strstr(markup, "<i>first</i>"));
    g_assert_nonnull(strstr(markup, "<tt>a &lt; b</tt>"));
    g_assert_nonnull(strstr(markup, "<s>old</s>"));
    GtkWidget *rule = gtk_widget_get_next_sibling(body);
    g_assert_true(GTK_IS_SEPARATOR(rule));
    GtkWidget *quote = gtk_widget_get_next_sibling(rule);
    g_assert_true(gtk_widget_has_css_class(quote, "markdown-quote"));
    GtkWidget *item = gtk_widget_get_next_sibling(quote);
    GtkWidget *nested = gtk_widget_get_last_child(gtk_widget_get_last_child(item));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(nested))), ==, "•");
    const char *marks[] = { "3.", "4.", "☑", "☐" };
    for (guint i = 0; i < G_N_ELEMENTS(marks); i++) {
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(item))), ==, marks[i]);
        item = gtk_widget_get_next_sibling(item);
    }
    g_assert_true(gtk_widget_has_css_class(item, "markdown-code"));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(item)), ==, "if (a < b && c) **p;");
    GtkWidget *indented = gtk_widget_get_next_sibling(item);
    g_assert_true(gtk_widget_has_css_class(indented, "markdown-code"));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(indented)), ==, "indented");
    GtkWidget *grid = gtk_widget_get_next_sibling(indented);
    while (grid && !GTK_IS_GRID(grid))
        grid = gtk_widget_get_first_child(grid);
    g_assert_true(GTK_IS_GRID(grid));
    for (int i = 0; i < 3; i++) {
        GtkWidget *header = gtk_grid_get_child_at(GTK_GRID(grid), i, 0);
        g_assert_true(gtk_widget_has_css_class(header, "heading"));
        GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(grid), i, 1);
        g_assert_true(gtk_widget_has_css_class(cell, "markdown-table-cell"));
        g_assert_cmpfloat(gtk_label_get_xalign(GTK_LABEL(cell)), ==, i * 0.5);
    }
    GtkWidget *middle = gtk_grid_get_child_at(GTK_GRID(grid), 1, 1);
    g_assert_cmpstr(gtk_label_get_label(GTK_LABEL(middle)), ==, "<i>b</i>");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void markdown_safety(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    GtkWidget *html = markdown_sample(window,
        "<script>bad()</script>\n\n<b>literal</b> &amp; &#x3c; &bogus;\n\n"
        "[site](https://example.org/?a=1&b=2) [http](http://example.com)\n\n"
        "[local](file:///tmp/x) [script](javascript:bad) [relative](./note) [bad](https://)\n\n"
        "![missing](attachment:none)\n\n![external](https://example.com/p.png)\n\n"
        "inline ![**alt**](file:///tmp/y) text\n\n`$not_math$`\n");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(html)), ==, "<script>bad()</script>");
    GtkWidget *literal = gtk_widget_get_next_sibling(html);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(literal)), ==, "<b>literal</b> & < &bogus;");
    GtkWidget *web = gtk_widget_get_next_sibling(literal);
    const char *links = gtk_label_get_label(GTK_LABEL(web));
    g_assert_nonnull(strstr(links, "<a href=\"https://example.org/?a=1&amp;b=2\">site</a>"));
    g_assert_nonnull(strstr(links, "<a href=\"http://example.com\">http</a>"));
    GtkWidget *inert = gtk_widget_get_next_sibling(web);
    g_assert_cmpstr(gtk_label_get_label(GTK_LABEL(inert)), ==, "local script relative bad");
    const char *expected[] = { "[missing]", "[external]", "inline [alt] text", "$not_math$" };
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++) {
        inert = gtk_widget_get_next_sibling(inert);
        g_assert_true(GTK_IS_LABEL(inert));
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(inert)), ==, expected[i]);
    }
    GtkWidget *empty = markdown_sample(window, "");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(empty)), ==, "Empty Markdown cell");
    gtk_window_destroy(GTK_WINDOW(window));
}

static GdkTexture *check_display_math(GtkWidget *widget, const char *command)
{
    g_assert_true(ADW_IS_CLAMP(widget));
    WAIT_UNTIL(adw_clamp_get_child(ADW_CLAMP(widget)));
    GtkWidget *pic = display_child(widget);
    g_assert_true(GTK_IS_PICTURE(pic));
    const char *tex = gtk_picture_get_alternative_text(GTK_PICTURE(pic));
    g_assert_true(g_str_has_prefix(tex, "$$") && g_str_has_suffix(tex, "$$"));
    g_assert_nonnull(strstr(tex, command));
    return GDK_TEXTURE(gtk_picture_get_paintable(GTK_PICTURE(pic)));
}

static GtkLabel *check_inline_math(GtkWidget *widget, guint count)
{
    g_assert_true(GTK_IS_OVERLAY(widget));
    GtkLabel *label = GTK_LABEL(gtk_overlay_get_child(GTK_OVERLAY(widget)));
    g_assert_true(gtk_label_get_selectable(label));
    g_autoptr(GListModel) children = gtk_widget_observe_children(widget);
    WAIT_UNTIL(g_list_model_get_n_items(children) == 1 + count);
    for (GtkWidget *pic = gtk_widget_get_next_sibling(GTK_WIDGET(label)); pic; pic = gtk_widget_get_next_sibling(pic)) {
        WAIT_UNTIL(gtk_widget_get_width(pic) > 0 && gtk_widget_get_height(pic) > 0);
        const char *tex = gtk_picture_get_alternative_text(GTK_PICTURE(pic));
        const char *text = gtk_label_get_text(label);
        guint start = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(pic), "tex-offset"));
        g_assert_cmpuint(start, <, strlen(text));
        g_assert_true(g_str_has_prefix(text + start, tex));
        g_assert_false(gtk_widget_get_can_target(pic));
        /* Compare with the shape reserved by Pango, in label coordinates. */
        int x, y;
        gtk_label_get_layout_offsets(label, &x, &y);
        PangoRectangle pos;
        pango_layout_index_to_pos(gtk_label_get_layout(label), start, &pos);
        graphene_point_t origin;
        g_assert_true(gtk_widget_compute_point(pic, GTK_WIDGET(label), &GRAPHENE_POINT_INIT(0, 0), &origin));
        g_assert_cmpfloat_with_epsilon(origin.x, x + pos.x / (double)PANGO_SCALE, .51);
        g_assert_cmpfloat_with_epsilon(origin.y, y + pos.y / (double)PANGO_SCALE, .51);
    }
    return label;
}

static void markdown_math(void)
{
    IocWindow *window = open_window("tests/fixtures/math.ipynb");
    GtkWidget *box = check_markdown(window, 0, TRUE);
    const char *displays[] = { "\\frac", "\\begin{pmatrix}", "\\begin{aligned}" };
    const guint counts[] = { 2, 2, 3 };
    guint blocks = 0, paragraphs = 0;
    for (GtkWidget *w = gtk_widget_get_first_child(box); w; w = gtk_widget_get_next_sibling(w)) {
        if (ADW_IS_CLAMP(w)) {
            g_assert_cmpuint(blocks, <, G_N_ELEMENTS(displays));
            GdkTexture *texture = check_display_math(w, displays[blocks++]);
            g_assert_cmpint(gdk_texture_get_height(texture), >, 60);
        } else if (GTK_IS_OVERLAY(w)) {
            g_assert_cmpuint(paragraphs, <, G_N_ELEMENTS(counts));
            check_inline_math(w, counts[paragraphs++]);
        }
    }
    g_assert_cmpuint(blocks, ==, 3);
    g_assert_cmpuint(paragraphs, ==, 3);
    WAIT_UNTIL(image_child(window, 1, 0));
    g_assert_nonnull(texture_at(window, 1, 0));
    g_assert_nonnull(strstr(gtk_picture_get_alternative_text(GTK_PICTURE(image_child(window, 1, 0))), "\\sqrt{\\pi}"));
    AdwStyleManager *manager = adw_style_manager_get_default();
    AdwColorScheme prior = adw_style_manager_get_color_scheme(manager);
    adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_DARK);
    g_assert_true(gtk_widget_has_css_class(image_child(window, 1, 0), "math-dark"));
    adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
    g_assert_false(gtk_widget_has_css_class(image_child(window, 1, 0), "math-dark"));
    adw_style_manager_set_color_scheme(manager, prior);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));

    const char *source = "**Δ** &amp; `$x$` and $a_i * b_j < c$ or $\\unknown{y}$\n\n"
                         "```latex\n$$x_i$$\n```\n\n$$\\unknown{x}$$";
    GtkWidget *overlay = markdown_sample(window, source);
    GtkLabel *label = GTK_LABEL(gtk_overlay_get_child(GTK_OVERLAY(overlay)));
    WAIT_UNTIL(gtk_widget_get_next_sibling(GTK_WIDGET(label)));
    g_assert_cmpstr(gtk_label_get_text(label), ==, "Δ & $x$ and $a_i * b_j < c$ or $\\unknown{y}$");
    GtkWidget *pic = gtk_widget_get_next_sibling(GTK_WIDGET(label));
    g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(pic)), ==, "$a_i * b_j < c$");
    GtkWidget *code = gtk_widget_get_next_sibling(overlay);
    g_assert_true(gtk_widget_has_css_class(code, "markdown-code"));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(code)), ==, "$$x_i$$");
    AdwClamp *bad = ADW_CLAMP(gtk_widget_get_next_sibling(code));
    WAIT_UNTIL(adw_clamp_get_child(bad));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(adw_clamp_get_child(bad))), ==, "$$\\unknown{x}$$");
    g_assert_null(gtk_widget_get_next_sibling(pic));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, source);
    g_autoptr(GtkWidget) pending = g_object_ref(markdown_sample(window, "$x$ and $y$ and $z$"));
    GtkWidget *replacement = markdown_sample(window, "plain");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(replacement)), ==, "plain");
    g_assert_null(gtk_widget_get_parent(pending));
    g_autofree char *long_tex = g_strnfill(4097, 'x');
    g_autofree char *oversized = g_strdup_printf("$$%s$$", long_tex);
    GtkWidget *literal = markdown_sample(window, oversized);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(literal)), ==, oversized);
    GtkWidget *valid = markdown_sample(window, "$$x>0$$");
    WAIT_UNTIL(adw_clamp_get_child(ADW_CLAMP(valid)));
    g_assert_true(GTK_IS_PICTURE(display_child(valid)));
    g_assert_null(gtk_widget_get_next_sibling(gtk_overlay_get_child(GTK_OVERLAY(pending))));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void check_box_border(GdkTexture *texture)
{
    /* Parsing menclose alone does not prove the renderer painted the box. */
    g_autoptr(GdkTextureDownloader) downloader = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(downloader, GDK_MEMORY_A8);
    gsize stride;
    g_autoptr(GBytes) bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
    const guint8 *alpha = g_bytes_get_data(bytes, NULL);
    int width = gdk_texture_get_width(texture), height = gdk_texture_get_height(texture);
    gboolean top = FALSE, bottom = FALSE;
    for (int y = 0; y < height; y++) {
        if (memchr(alpha + y * stride + width / 10, 0, width * 8 / 10))
            continue;
        top |= y < height / 4;
        bottom |= y > height * 3 / 4;
    }
    g_assert_true(top && bottom);
}

static void markdown_display_math(void)
{
    IocWindow *window = open_window("tests/fixtures/display-math.ipynb");
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *source = g_strdup(ioc_cell_source(cell)->str);
    GtkWidget *preview = check_markdown(window, 0, TRUE);
    GtkWidget *first = gtk_widget_get_first_child(preview);
    GtkLabel *intro = check_inline_math(first, 1);
    g_assert_cmpstr(gtk_label_get_label(intro), ==,
                    "Pick <i>large</i> $N \\in \\mathbb{N}$, and split time into subintervals of length");
    GtkWidget *fraction = gtk_widget_get_next_sibling(first);
    check_display_math(fraction, "\\Delta t = \\frac{1}{N}.");
    GtkWidget *middle = gtk_widget_get_next_sibling(fraction);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(middle)), ==, "Our time set will be");
    GtkWidget *boxed = gtk_widget_get_next_sibling(middle);
    check_box_border(check_display_math(boxed, "\\boxed{"));
    GtkWidget *last = gtk_widget_get_next_sibling(boxed);
    GtkLabel *outro = check_inline_math(last, 2);
    g_assert_cmpstr(gtk_label_get_text(outro), ==,
                    "Increase in $N$ implies higher frequency of sampling times in $\\mathbb{T}$.");
    g_assert_null(gtk_widget_get_next_sibling(last));
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, source);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);

    GtkWidget *before = markdown_sample(window,
        "Before $$x < y$$\n$$\\unknown{x}$$ after `$$code$$`\n\n**nested $$x$$ math**\n\n"
        "| Formula | Next |\n| --- | --- |\n| before $$x$$ after | still here |");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(before)), ==, "Before");
    GtkWidget *good = gtk_widget_get_next_sibling(before);
    check_display_math(good, "x < y");
    AdwClamp *bad = ADW_CLAMP(gtk_widget_get_next_sibling(good));
    WAIT_UNTIL(adw_clamp_get_child(bad));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(adw_clamp_get_child(bad))), ==, "$$\\unknown{x}$$");
    GtkWidget *after = gtk_widget_get_next_sibling(GTK_WIDGET(bad));
    g_assert_cmpstr(gtk_label_get_label(GTK_LABEL(after)), ==, "after <tt>$$code$$</tt>");
    GtkWidget *nested = gtk_widget_get_next_sibling(after);
    g_assert_cmpstr(gtk_label_get_label(GTK_LABEL(nested)), ==, "<b>nested $$x$$ math</b>");
    GtkWidget *grid = gtk_widget_get_next_sibling(nested);
    while (grid && !GTK_IS_GRID(grid))
        grid = gtk_widget_get_first_child(grid);
    g_assert_true(GTK_IS_GRID(grid));
    GtkWidget *left = gtk_grid_get_child_at(GTK_GRID(grid), 0, 1);
    GtkWidget *right = gtk_grid_get_child_at(GTK_GRID(grid), 1, 1);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(left)), ==, "before $$x$$ after");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(right)), ==, "still here");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void math_positions(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    GtkWidget *paragraph = markdown_sample(window,
        "An ordinary paragraph with enough text for the next formula to wrap on a narrow page: $x_i$ here.\n\n"
        "| Sample | Value |\n| --- | ---: |\n| H $H$ H | a $\\frac{a}{b}$ b |");
    GtkWidget *grid = gtk_widget_get_next_sibling(paragraph);
    while (grid && !GTK_IS_GRID(grid))
        grid = gtk_widget_get_first_child(grid);
    g_assert_true(GTK_IS_GRID(grid));
    GtkWidget *left = gtk_grid_get_child_at(GTK_GRID(grid), 0, 1);
    GtkWidget *right = gtk_grid_get_child_at(GTK_GRID(grid), 1, 1);
    check_inline_math(left, 1);
    check_inline_math(right, 1);
    GtkLabel *label = check_inline_math(paragraph, 1);
    int width = gtk_widget_get_width(paragraph);
    for (int i = 0; i < 10; i++)
        action(window, "win.zoom-in");
    WAIT_UNTIL(gtk_widget_get_width(paragraph) < width);
    g_assert_cmpint(pango_layout_get_line_count(gtk_label_get_layout(label)), >, 1);
    check_inline_math(paragraph, 1);
    check_inline_math(left, 1);
    check_inline_math(right, 1);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void math_zoom(void)
{
    IocWindow *window = open_window("tests/fixtures/display-math.ipynb");
    GtkWidget *preview = check_markdown(window, 0, TRUE);
    GtkWidget *fraction = gtk_widget_get_next_sibling(gtk_widget_get_first_child(preview));
    GdkTexture *small = check_display_math(fraction, "\\frac");
    GtkWidget *boxed = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(preview));
    GdkTexture *texture = check_display_math(boxed, "\\boxed{");
    GtkWidget *picture = display_child(boxed);
    int width = gdk_texture_get_width(texture) / IOC_TEX_SCALE;
    int height = gdk_texture_get_height(texture) / IOC_TEX_SCALE;
    WAIT_UNTIL(gtk_widget_get_width(picture) == width);
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(picture, boxed, &bounds));
    g_assert_cmpfloat_with_epsilon(2 * bounds.origin.x + width, gtk_widget_get_width(boxed), 1.1);
    g_assert_cmpint(gtk_widget_get_width(display_child(fraction)), ==, gdk_texture_get_width(small) / IOC_TEX_SCALE);
    g_assert_cmpint(gtk_widget_get_height(display_child(fraction)), ==, gdk_texture_get_height(small) / IOC_TEX_SCALE);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(adw_clamp_get_child(ADW_CLAMP(boxed)));
    gtk_scrolled_window_set_overlay_scrolling(scroll, FALSE);
    gtk_window_set_default_size(GTK_WINDOW(window), 480, 700);
    for (int i = 0; i < 10; i++)
        action(window, "win.zoom-in");
    WAIT_UNTIL(gtk_widget_get_width(boxed) < width && gtk_widget_compute_bounds(picture, window->scroll, &bounds)
               && bounds.size.width > 1.9 * gtk_widget_get_width(picture));
    g_test_message("Zoomed box: %.0f × %.0f px in %d logical px", bounds.size.width, bounds.size.height,
                   gtk_widget_get_width(boxed));
    g_assert_cmpfloat_with_epsilon(bounds.size.width, width * 2, .1);
    g_assert_cmpfloat_with_epsilon(bounds.size.height, height * 2, .1);
    GtkWidget *view = gtk_widget_get_parent(picture);
    g_assert_true(GTK_IS_VIEWPORT(view));
    /* A non-overlay bar must not crop the equation, even on first allocation. */
    g_assert_cmpint(gtk_widget_get_height(view), >=, height);
    WAIT_UNTIL(gtk_widget_get_mapped(gtk_scrolled_window_get_hscrollbar(scroll)));
    g_assert_cmpint(gtk_widget_get_height(view), >=, height);
    GtkAdjustment *pan = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
    g_assert_cmpfloat(gtk_adjustment_get_value(pan), ==, 0.);
    g_assert_cmpfloat(gtk_adjustment_get_upper(pan), ==, width);
    gtk_adjustment_set_value(pan, width);
    WAIT_UNTIL(gtk_widget_compute_bounds(picture, view, &bounds) && bounds.origin.x < 0);
    g_assert_cmpfloat_with_epsilon(bounds.origin.x + bounds.size.width, gtk_widget_get_width(view), .1);
    GtkAdjustment *page = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(window->scroll));
    g_assert_cmpfloat(gtk_adjustment_get_upper(page), ==, gtk_adjustment_get_page_size(page));
    action(window, "win.zoom-reset");
    gtk_window_set_default_size(GTK_WINDOW(window), 920, 700);
    WAIT_UNTIL(gtk_widget_get_width(boxed) > width && gtk_widget_get_height(boxed) == height);
    g_assert_cmpfloat(gtk_adjustment_get_value(pan), ==, 0.);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void check_math_ink(GBytes *image, IocTexSize size, guint scale)
{
    g_assert_true(ioc_tex_size_valid(size));
    guint width = size.width * scale, height = size.height * scale;
    g_assert_cmpuint(g_bytes_get_size(image), ==, 4 * width * height);
    const guint32 *argb = g_bytes_get_data(image, NULL);
    guint ink = 0;
    for (guint i = 0; i < width * height; i++)
        ink += (argb[i] >> 24) != 0;
    g_assert_cmpuint(ink, >, 0);
}

static GBytes *math_ink(const char *source, gboolean display, IocTexSize *box)
{
    g_autoptr(GString) text = g_string_new(source);
    IocTexSize size;
    GBytes *image = ioc_tex_render(text, display, 20, &size, NULL);
    if (!image)
        g_error("No rendering for %s", source);
    check_math_ink(image, size, IOC_TEX_SCALE);
    if (box)
        *box = size;
    return image;
}

static void math_variables(void)
{
    const char *pairs[][2] = {
        { "$$s(t) = \\frac{1}{2}gt^2.$$", "$$s(t) = \\frac{1}{2} g t^2.$$" },
        { "abc+mv^2+xy_i+x^ab", "a b c+m v^2+x y_i+x^a b" },
        { "\\dfrac{AB}{x_{ij}}+\\sin(x)\\,dx", "\\dfrac{A B}{x_{i j}}+\\sin(x)\\,d x" },
        { "\\mathrm{kg}gt+\\text{mass}xy", "\\mathrm{kg}g t+\\text{mass}x y" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(pairs); i++) {
        g_autoptr(GBytes) compact = math_ink(pairs[i][0], i == 0, NULL);
        g_autoptr(GBytes) spaced = math_ink(pairs[i][1], i == 0, NULL);
        g_assert_true(g_bytes_equal(compact, spaced));
    }
    g_autoptr(GString) tex = g_string_new(pairs[0][0]);
    IocTexSize size;
    guint scale;
    g_autoptr(GBytes) compact = ioc_tex_render_print(tex, TRUE, G_MAXSIZE, &size, &scale, NULL);
    g_string_assign(tex, pairs[0][1]);
    g_autoptr(GBytes) spaced = ioc_tex_render_print(tex, TRUE, G_MAXSIZE, &size, &scale, NULL);
    g_assert_nonnull(compact);
    g_assert_nonnull(spaced);
    g_assert_true(g_bytes_equal(compact, spaced));

    g_autoptr(GBytes) variables = math_ink("gt", FALSE, NULL);
    g_autoptr(GBytes) units = math_ink("\\mathrm{gt}", FALSE, NULL);
    g_assert_false(g_bytes_equal(variables, units));
    g_autoptr(GBytes) letters = math_ink("code", FALSE, NULL);
    g_autoptr(GBytes) typewriter = math_ink("\\mathtt {code}", FALSE, NULL);
    g_assert_false(g_bytes_equal(letters, typewriter));
    g_autoptr(GBytes) product = math_ink("sin", FALSE, NULL);
    g_autoptr(GBytes) function = math_ink("\\sin", FALSE, NULL);
    g_assert_false(g_bytes_equal(product, function));
}

static void math_notation(void)
{
    const char *symbols[] = { "\\infty", "\\cdot", "\\prime", "\\approx", "\\rightarrow", "\\vdots" };
    for (guint i = 0; i < G_N_ELEMENTS(symbols); i++) {
        g_autoptr(GBytes) display = math_ink(symbols[i], TRUE, NULL);
        g_autoptr(GBytes) in_line = math_ink(symbols[i], FALSE, NULL);
    }
    const char *formulas[] = {
        "\\begin{cases}1 & \\text{if }x>0 \\\\ 0 & \\text{otherwise}\\end{cases}",
        "\\begin{split}x&=1\\\\x+y&=2\\end{split}", "\\operatorname{rank}(A)",
        "\\begin{array}{lcr}x&y&z\\\\1&2&3\\end{array}", "\\sum_{\\substack{i<j\\\\j<n}} a_{ij}",
        "\\limsup_{n} a_n + \\liminf_{n} a_n", "\\widehat{ABC}",
        "$\\displaystyle \\begin{cases} x & \\text{for}\\: x > 0 \\wedge x < 1 \\\\y & \\text{otherwise} \\end{cases}$",
        "\\neg p \\vee q \\Leftrightarrow p \\veebar q", "\\mathbb{R} \\setminus \\mathbb{Z}",
        "\\coth{\\left(x \\right)}",
        "$\\displaystyle \\int\\limits_{-\\infty}^{\\infty} e^{- x^{2}}\\, dx$",
        "\\dfrac{\\int\\limits_{\\dfrac{1}{2}}^{x^{2}} t\\,dt}{n \\bmod 3}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(formulas); i++) {
        g_autoptr(GBytes) rendered = math_ink(formulas[i], TRUE, NULL);
    }
    /* SymPy 1.14 text/latex, including the display wrappers. */
    const char *sympy[] = {
        "$\\displaystyle A^{\\dagger}$", "$\\displaystyle A \\otimes B$",
        "$\\displaystyle \\hbar$", "$\\displaystyle \\aleph$",
        "$\\displaystyle \\left[0, 1\\right] \\triangle \\left\\{x\\right\\}$"
    };
    for (guint i = 0; i < G_N_ELEMENTS(sympy); i++) {
        g_autoptr(GBytes) screen = math_ink(sympy[i], TRUE, NULL);
        g_autoptr(GString) tex = g_string_new(sympy[i]);
        IocTexSize size;
        guint scale;
        g_autoptr(GBytes) print = ioc_tex_render_print(tex, TRUE, G_MAXSIZE, &size, &scale, NULL);
        g_assert_nonnull(print);
        g_assert_cmpuint(scale, ==, 2 * IOC_TEX_SCALE);
        check_math_ink(print, size, scale);
    }
    g_autoptr(GBytes) mod = math_ink("$\\displaystyle x \\bmod 3$", TRUE, NULL);
    g_autoptr(GBytes) literal = math_ink("$\\displaystyle x \\operatorname{bmod} 3$", TRUE, NULL);
    g_assert_false(g_bytes_equal(mod, literal));
    IocTexSize stacked, side;
    g_bytes_unref(math_ink("\\int\\limits_{0}^{1}", TRUE, &stacked));
    g_bytes_unref(math_ink("\\int_{0}^{1}", TRUE, &side));
    g_assert_cmpuint(stacked.height, >, side.height);
    g_assert_cmpuint(stacked.width, <, side.width);
    g_autoptr(GBytes) scoped = math_ink("s^{\\dfrac{x}{\\dfrac{y}{z}}}+1", FALSE, NULL);
    g_autoptr(GBytes) expanded = math_ink("s^{{\\displaystyle\\frac{x}{{\\displaystyle\\frac{y}{z}}}}}+1", FALSE, NULL);
    g_assert_true(g_bytes_equal(scoped, expanded));
    const char *blocked[] = {
        "$\\displaystyle \\left\\{x\\; \\middle|\\; x \\in \\mathbb{R} \\wedge x > 0 \\right\\}$",
        "$\\displaystyle A \\otimesx B$",
        "\\text{<a>}", "\\operatorname{\\href{url}{x}}", "\\text{{nested}}", "\\text{x&y}",
        "\\begin{array}{c|c}1&2\\end{array}", "\\begin{array}{cc}a&b\\\\c\\end{array}",
        "\\begin{aligned}a&=b\\\\[2pt]c&=d\\end{aligned}", "\\begin{matrix}a\\end{split}",
        "\\begin{aligned}a&=b\\\\ \n [2pt]c&=d\\end{aligned}",
        "\\dfrac{x}", "\\dfrac x y", "\\dfrac{1}{\\input{x}}", "\\operatorname{unterminated",
        "\\int\\limits_{0}", "\\int\\limits_0^1", "\\int\\limits_{0}{1}", "\\int\\limits_{0}^1",
        "\\int\\limits_{0}^{1}_2", "\\sum\\limits_{0}^{1}", "\\int\\nolimits_{0}^{1}",
        "\\int\\limits_{\\input{x}}^{1}", "\\int\\limits_{0}^{\\href{url}{x}}", "\\underoverset{0}{1}{\\int}",
        "x \\bmodulo 3", "\\text{\\bmod}", "'hello world'", "\\begin{align*}x=y\\end{align*}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++) {
        g_autoptr(GString) tex = g_string_new(blocked[i]);
        IocTexSize size;
        guint scale;
        g_assert_null(ioc_tex_render(tex, TRUE, 20, &size, NULL));
        g_assert_null(ioc_tex_render_print(tex, TRUE, G_MAXSIZE, &size, &scale, NULL));
    }
}

static void math_fallbacks(void)
{
    IocWindow *window = open_window(NULL);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *long_tex = g_strnfill(4097, 'x');
    g_autofree char *outputs = g_strdup_printf(
        "[{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"%s\",\"text/latex\":\"x\"}},"
        "{\"output_type\":\"execute_result\",\"data\":{\"image/png\":\"?\",\"text/latex\":[\"\\\\[\",\"x_i^2\\\\]\"],\"text/plain\":\"fallback\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"\\\\frac{1}\",\"text/plain\":\"<plain>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"\\\\input{file}\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"%s\",\"text/plain\":\"long\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"x\\u0000y\",\"text/plain\":\"nul\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"\\\\href{file}{x}\",\"text/plain\":\"link\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"\\\\frac{1}{2}\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/latex\":\"\\\\(x\\\\)\",\"text/csv\":\"name\\nx\\n\"}}]", sample_svg, long_tex);
    g_assert_true(ioc_cell_set_execution(cell, NULL, outputs, NULL));
    ioc_results_show(g_ptr_array_index(window->rows, 0), cell, NULL);
    for (guint i = 0; i < 9; i++)
        WAIT_UNTIL(image_child(window, 0, i));
    g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(output_at(window, 0, 0))), ==, 30);
    g_assert_nonnull(texture_at(window, 0, 1));
    const char *expected[] = { "<plain>", "\\input{file}", "long", "nul", "link" };
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++)
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, i + 2))), ==, expected[i]);
    g_assert_nonnull(texture_at(window, 0, 7));
    /* A scrolled equation is not a text fallback with a View Table button. */
    GdkTexture *small = texture_at(window, 0, 8);
    g_assert_nonnull(small);
    GtkWidget *picture = image_child(window, 0, 8);
    WAIT_UNTIL(gtk_widget_get_width(picture) > 0);

    g_assert_cmpint(gtk_widget_get_width(picture), ==, gdk_texture_get_width(small) / IOC_TEX_SCALE);
    g_assert_cmpint(gtk_widget_get_height(picture), ==, gdk_texture_get_height(small) / IOC_TEX_SCALE);
    g_assert_null(output_at(window, 0, 9));
    g_autofree char *same = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(same, ==, outputs);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void markdown_limits(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    g_autoptr(GString) source = g_string_new("**literal**\n\n");
    for (int i = 0; i < 1100; i++)
        g_string_append(source, "---\n\n");
    for (int i = 0; i < 2; i++) {
        GtkWidget *notice = markdown_sample(window, source->str);
        g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(notice)), "limited"));
        GtkWidget *literal = gtk_widget_get_next_sibling(notice);
        g_assert_null(gtk_widget_get_next_sibling(literal));
        g_assert_false(gtk_label_get_use_markup(GTK_LABEL(literal)));
        g_assert_true(g_str_has_prefix(gtk_label_get_text(GTK_LABEL(literal)), "**literal**"));
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 1))->str, ==, source->str);
        if (!i)
            while (source->len <= 1024 * 1024)
                g_string_append(source, "ππππππππ\n");
    }
    GtkWidget *ok = markdown_sample(window, "# Small again");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(ok)), ==, "Small again");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void markdown_insert(void)
{
    IocWindow *window = open_window(NULL);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    GtkWidget *box = check_markdown(window, 1, FALSE);
    GtkWidget *card = g_ptr_array_index(window->rows, 1);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    GtkTextBuffer *text = buffer(window, 1);
    IocCell *cell = ioc_notebook_cell(window->book, 1);
    gtk_text_buffer_insert_at_cursor(text, "First draft", -1);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "First draft");
    g_assert_true(press(window, GDK_KEY_Return, GDK_SHIFT_MASK));
    g_assert_true(gtk_widget_get_visible(box));
    g_assert_cmpuint(window->rows->len, ==, 3);
    g_assert_cmpuint(window->selected, ==, 2);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(window->book, 2)), ==, "code");
    g_assert_cmpint(gtk_text_buffer_get_char_count(buffer(window, 2)), ==, 0);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(window)) == ioc_editor_input(window, 2));

    action(window, "win.previous");
    check_markdown(window, 1, TRUE);
    action(window, "win.move-up");
    g_assert_true(check_markdown(window, 0, TRUE) == box);
    g_assert_true(g_ptr_array_index(window->rows, 0) == card);
    g_assert_true(ioc_notebook_cell(window->book, 0) == cell);
    g_assert_true(buffer(window, 0) == text);
    g_assert_true(press_on(box, GDK_KEY_Return, 0));
    check_markdown(window, 0, FALSE);
    gtk_text_buffer_undo(text);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "");
    gtk_text_buffer_insert_at_cursor(text, "Revised", -1);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "Revised");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 1))->str, ==, "");
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 0, TRUE);
    g_assert_null(ioc_notebook_kernel(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_null(dialog(window));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GdkTexture *markdown_texture(GtkWidget *parent)
{
    if (GTK_IS_PICTURE(parent))
        return GDK_TEXTURE(gtk_picture_get_paintable(GTK_PICTURE(parent)));
    for (GtkWidget *w = gtk_widget_get_first_child(parent); w; w = gtk_widget_get_next_sibling(w)) {
        GdkTexture *texture = markdown_texture(w);
        if (texture)
            return texture;
    }
    return NULL;
}

static void markdown_attachments(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-markdown-XXXXXX", NULL);
    g_autofree char *original = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *path = g_build_filename(dir, "copy.ipynb", NULL);
    g_autofree char *json = g_strdup_printf(
        "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":[{\"id\":\"note\","
        "\"cell_type\":\"markdown\",\"metadata\":{\"custom\":true},\"source\":[\"![dot](attachment:dot.svg)\"],"
        "\"attachments\":{\"dot.svg\":{\"image/svg+xml\":\"%s\",\"application/octet-stream\":\"AA==\"}}}]}\n", sample_svg);
    g_assert_true(g_file_set_contents(original, json, -1, NULL));
    IocWindow *window = open_window(original);
    GtkWidget *box = check_markdown(window, 0, TRUE);
    WAIT_UNTIL(markdown_texture(box));
    gpointer texture = markdown_texture(box);
    g_object_add_weak_pointer(texture, &texture);
    g_assert_true(press_on(box, GDK_KEY_Return, 0));
    check_markdown(window, 0, FALSE);
    WAIT_UNTIL(!texture);
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 0, TRUE);
    WAIT_UNTIL(markdown_texture(box));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);

    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
    g_autofree char *copy = NULL;
    gsize length;
    g_assert_true(g_file_get_contents(path, &copy, &length, NULL));
    g_assert_cmpmem(copy, length, json, strlen(json));
    check_markdown(window, 0, TRUE);
    g_assert_true(press_on(box, GDK_KEY_Return, 0));
    check_markdown(window, 0, FALSE);
    const char *edited = "Updated π\n\n![dot](attachment:dot.svg)";
    gtk_text_buffer_set_text(buffer(window, 0), edited, -1);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 0, TRUE);
    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));

    window = open_window(path);
    box = check_markdown(window, 0, TRUE);
    WAIT_UNTIL(markdown_texture(box));
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_assert_cmpstr(ioc_cell_id(cell), ==, "note");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, edited);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_autofree char *saved = ioc_notebook_serialize(window->book, NULL);
    g_assert_nonnull(saved);
    yyjson_doc *doc = yyjson_read(saved, strlen(saved), 0);
    g_assert_nonnull(doc);
    yyjson_val *note = yyjson_arr_get_first(yyjson_obj_get(yyjson_doc_get_root(doc), "cells"));
    yyjson_val *bundle = yyjson_obj_get(yyjson_obj_get(note, "attachments"), "dot.svg");
    g_assert_true(yyjson_equals_str(yyjson_obj_get(bundle, "image/svg+xml"), sample_svg));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(bundle, "application/octet-stream"), "AA=="));
    g_assert_true(yyjson_is_true(yyjson_obj_get(yyjson_obj_get(note, "metadata"), "custom")));
    g_assert_true(yyjson_is_arr(yyjson_obj_get(note, "source")));
    yyjson_doc_free(doc);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(original), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void markdown_delete(void)
{
    IocWindow *window = open_window("tests/fixtures/markdown.ipynb");
    GtkWidget *box = check_markdown(window, 0, TRUE);
    WAIT_UNTIL(markdown_texture(box));
    /* A late paste into a hidden source must replace, not leave, a stale preview. */
    gtk_text_buffer_set_text(buffer(window, 0), "# Late edit", -1);
    GtkWidget *title = gtk_widget_get_first_child(box);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "Late edit");
    g_assert_null(markdown_texture(box));
    action(window, "win.delete");
    WAIT_UNTIL(dialog(window));
    gtk_text_buffer_set_text(buffer(window, 0), "![cycle](attachment:sine.svg)", -1);
    gpointer slot = gtk_widget_get_first_child(box);
    g_assert_true(ADW_IS_CLAMP(slot));
    g_assert_null(adw_clamp_get_child(ADW_CLAMP(slot)));
    g_object_add_weak_pointer(slot, &slot);
    respond(window, "delete");
    WAIT_UNTIL(!dialog(window) && !slot);
    g_assert_cmpuint(window->rows->len, ==, 1);
    g_assert_cmpstr(ioc_cell_id(ioc_notebook_cell(window->book, 0)), ==, "sampling");
    check_markdown(window, 0, TRUE);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void python_markdown(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "x = 41\nx", -1);
    /* Either Markdown cell would change the result if submitted as Python. */
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    gtk_text_buffer_set_text(buffer(window, 1), "x = -1", -1);
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    check_markdown(window, 1, TRUE);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", "markdown"));
    gtk_text_buffer_set_text(buffer(window, 2), "x = -2", -1);
    add_code(window, "x + 1");
    ioc_editor_focus(window, 1);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_true(enabled(window, "run-all"));
    action(window, "win.run-all");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, "41");
    g_assert_cmpstr(preview(window, 3), ==, "42");
    guint64 count;
    g_assert_true(ioc_cell_execution_count(ioc_notebook_cell(window->book, 0), &count));
    g_assert_cmpuint(count, ==, 1);
    g_assert_true(ioc_cell_execution_count(ioc_notebook_cell(window->book, 3), &count));
    g_assert_cmpuint(count, ==, 2);
    for (guint i = 1; i <= 2; i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, i == 1 ? "x = -1" : "x = -2");
        g_assert_false(ioc_cell_execution_count(cell, &count));
        g_assert_cmpuint(ioc_cell_output_count(cell), ==, 0);
        g_assert_null(output_at(window, i, 0));
    }
    check_markdown(window, 1, TRUE);
    ioc_editor_focus(window, 2);
    check_markdown(window, 2, FALSE);
    g_assert_false(enabled(window, "complete"));
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_null(dialog(window));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *assist_content(IocWindow *window)
{
    GtkWidget *view = ioc_editor_input(window, window->selected);
    for (GtkWidget *child = gtk_widget_get_first_child(view); child; child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_POPOVER(child) || !gtk_widget_get_mapped(child) || !gtk_widget_get_width(child))
            continue;
        GtkWidget *scroll = gtk_popover_get_child(GTK_POPOVER(child));
        if (!GTK_IS_SCROLLED_WINDOW(scroll))
            continue;
        GtkWidget *content = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        return GTK_IS_VIEWPORT(content) ? gtk_viewport_get_child(GTK_VIEWPORT(content)) : content;
    }
    return NULL;
}

static void offline_assistance(void)
{
    IocWindow *window = open_window(NULL);
    for (guint i = 0; i < 3; i++) {
        if (i)
            g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.insert", "s", i == 1 ? "markdown" : "raw"));
        g_assert_false(enabled(window, "complete"));
        g_assert_false(enabled(window, "inspect"));
        g_assert_false(enabled(window, "inspect-full"));
        g_assert_false(enabled(window, "indent-newline"));
        g_assert_cmpint(press(window, GDK_KEY_space, GDK_CONTROL_MASK), ==, !i);
        g_assert_cmpint(press(window, GDK_KEY_i, GDK_CONTROL_MASK), ==, !i);
        g_assert_cmpint(press(window, GDK_KEY_I, GDK_CONTROL_MASK | GDK_SHIFT_MASK), ==, !i);
        g_assert_cmpint(press(window, GDK_KEY_Return, GDK_CONTROL_MASK | GDK_ALT_MASK), ==, !i);
        g_assert_false(press(window, GDK_KEY_Tab, 0));
        g_assert_false(press(window, GDK_KEY_ISO_Left_Tab, GDK_SHIFT_MASK));
        g_assert_false(press(window, GDK_KEY_Return, 0));
        g_assert_null(window->assist);
        g_assert_cmpint(window->phase, ==, IOC_OFF);
        g_assert_cmpint(gtk_text_buffer_get_char_count(buffer(window, i)), ==, 0);
        if (!i)
            g_assert_false(ioc_notebook_is_dirty(window->book));
    }
    gtk_window_destroy(GTK_WINDOW(window));
}

static void caret(GtkTextBuffer *text, int offset)
{
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_offset(text, &iter, offset);
    gtk_text_buffer_place_cursor(text, &iter);
}

static GtkSingleSelection *matches(IocWindow *window)
{
    g_assert_true(press(window, GDK_KEY_space, GDK_CONTROL_MASK));
    g_assert_nonnull(window->assist);
    WAIT_UNTIL(assist_content(window) || !window->assist);
    GtkWidget *list = assist_content(window);
    g_assert_true(GTK_IS_LIST_VIEW(list));
    g_assert_true(gtk_list_view_get_single_click_activate(GTK_LIST_VIEW(list)));
    return GTK_SINGLE_SELECTION(gtk_list_view_get_model(GTK_LIST_VIEW(list)));
}

static void choose_match(IocWindow *window, const char *candidate)
{
    GtkSingleSelection *choices = matches(window);
    guint count = g_list_model_get_n_items(G_LIST_MODEL(choices));
    g_assert_cmpuint(gtk_single_selection_get_selected(choices), ==, 0);
    for (guint i = 0; i < count; i++) {
        GtkStringObject *item = gtk_single_selection_get_selected_item(choices);
        if (g_str_equal(gtk_string_object_get_string(item), candidate)) {
            g_assert_true(press(window, GDK_KEY_Return, 0));
            g_assert_null(window->assist);
            return;
        }
        g_assert_true(press(window, GDK_KEY_Down, 0));
    }
    g_error("Missing completion %s", candidate);
}

static void inspect_help(IocWindow *window, gboolean full, const char *expected)
{
    g_assert_true(press(window, full ? GDK_KEY_I : GDK_KEY_i,
                        GDK_CONTROL_MASK | (full ? GDK_SHIFT_MASK : 0)));
    WAIT_UNTIL(assist_content(window) || !window->assist);
    GtkWidget *help = assist_content(window);
    g_assert_true(GTK_IS_LABEL(help));
    g_assert_true(gtk_label_get_selectable(GTK_LABEL(help)));
    g_assert_false(gtk_label_get_use_markup(GTK_LABEL(help)));
    const char *text = gtk_label_get_text(GTK_LABEL(help));
    g_assert_null(strchr(text, '\033'));
    g_assert_nonnull(strstr(text, expected));
    g_assert_true(press(window, GDK_KEY_F6, 0));
    g_assert_true(gtk_widget_has_focus(help));
    gtk_label_select_region(GTK_LABEL(help), 0, 3);
    g_assert_true(gtk_label_get_selection_bounds(GTK_LABEL(help), NULL, NULL));
    g_assert_true(press(window, GDK_KEY_Escape, 0));
    g_assert_true(gtk_widget_has_focus(ioc_editor_input(window, window->selected)));
    g_assert_false(gtk_spinner_get_spinning(window->spinner));
    g_assert_null(window->assist);
}

static void assistance(void)
{
    gboolean python = g_str_equal(kernel, "python3");
    g_autofree char *dir = g_dir_make_tmp("iocaste-editor-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "editor.ipynb", NULL);
    IocWindow *window = with_kernel();
    const char *setup = python ? "hits = 0\ndef ioc_sample(x):\n    '''Literal <b> & </b>.'''\n"
        "    global hits\n    hits += 1\n    return x + 7\nioc_sampler = 3\n42" :
        "hits = 0; delayed := (hits++; 99); 42";
    const char *prefix = python ? "# 😀 π\nioc_sam + 1" : "(* 😀 *)\nπ + Integra";
    const char *completed = python ? "# 😀 π\nioc_sample + 1" : "(* 😀 *)\nπ + Integrate";
    const int offset = python ? 13 : 19;
    action(window, "win.start");
    g_assert_true(press(window, GDK_KEY_space, GDK_CONTROL_MASK));
    g_assert_null(window->assist);
    wait_idle(window);
    run_text(window, 0, setup);
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, "42");
    GtkTextBuffer *text = buffer(window, 0);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *original_outputs = ioc_cell_outputs_json(cell);
    gtk_text_buffer_set_text(text, prefix, -1);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    ioc_editor_focus(window, 0);
    caret(text, offset);
    GtkSingleSelection *choices = matches(window);
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(choices)), >=, 2);
    g_assert_true(press(window, GDK_KEY_Down, 0));
    g_assert_cmpuint(gtk_single_selection_get_selected(choices), ==, 1);
    g_assert_true(press(window, GDK_KEY_Up, 0));
    g_assert_cmpuint(gtk_single_selection_get_selected(choices), ==, 0);
    g_assert_true(press(window, GDK_KEY_Escape, 0));
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, prefix);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_IDLE);
    choose_match(window, python ? "ioc_sample" : "Integrate");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, completed);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    gtk_text_buffer_undo(text);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, prefix);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    caret(text, offset);
    action(window, "win.complete");
    WAIT_UNTIL(assist_content(window));
    GtkWidget *list = assist_content(window);
    gtk_widget_grab_focus(list);
    g_signal_emit_by_name(list, "activate", 0u);
    g_assert_null(window->assist);
    g_assert_true(gtk_widget_has_focus(ioc_editor_input(window, 0)));
    g_assert_cmpstr(ioc_cell_source(cell)->str, !=, prefix);
    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_autoptr(IocNotebook) saved = ioc_notebook_open(path, NULL);
    IocCell *stored = ioc_notebook_cell(saved, 0);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(stored, &count));
    g_assert_cmpuint(count, ==, 1);
    g_autofree char *saved_outputs = ioc_cell_outputs_json(stored);
    g_assert_cmpstr(saved_outputs, ==, original_outputs);
    g_assert_cmpstr(ioc_cell_source(stored)->str, ==, ioc_cell_source(cell)->str);
    ioc_editor_focus(window, 0);
    if (python) {
        inspect_help(window, FALSE, "Literal <b> & </b>.");
        inspect_help(window, TRUE, "return x + 7");
        g_assert_false(ioc_notebook_is_dirty(window->book));
    } else {
        gtk_text_buffer_set_text(text, "2 + Integrate[x, x]", -1);
        caret(text, 10);
        choose_match(window, "Integrate");
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "2 + Integrate[x, x]");
        gtk_text_buffer_set_text(text, "1 + \\[Alp", -1);
        choose_match(window, "α");
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "1 + α");
        gtk_text_buffer_undo(text);
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "1 + \\[Alp");
        gtk_text_buffer_set_text(text, "Plot[", -1);
        inspect_help(window, FALSE, "Plot[f, {x, xmin, xmax}]");
        inspect_help(window, TRUE, "Context: System`");
        gtk_text_buffer_set_text(text, "delayed", -1);
        inspect_help(window, FALSE, "delayed");
    }
    gtk_text_buffer_set_text(text, "iocNoSuchObject123", -1);
    action(window, "win.inspect");
    WAIT_UNTIL(!window->assist);
    g_assert_null(assist_content(window));
    const char *incomplete = python ? "if True:" : "Module[{},\n  Plot[Sin[x],";
    gtk_text_buffer_set_text(text, incomplete, -1);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(text, &start, &end);
    gtk_text_buffer_select_range(text, &end, &start);
    g_assert_false(enabled(window, "indent-newline"));
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK | GDK_ALT_MASK));
    g_assert_null(window->assist);
    g_assert_true(gtk_text_buffer_get_has_selection(text));
    caret(text, -1);
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK | GDK_ALT_MASK));
    g_assert_nonnull(window->assist);
    WAIT_UNTIL(!window->assist);
    g_autofree char *indented = g_strconcat(incomplete, "\n    ", NULL);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, indented);
    gtk_text_buffer_undo(text);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, incomplete);
    g_assert_cmpstr(preview(window, 0), ==, "42");
    gtk_text_buffer_set_text(text, python ? "(hits, _)" : "{hits, %}", -1);
    g_assert_true(press(window, GDK_KEY_Return, GDK_CONTROL_MASK));
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, python ? "(0, 42)" : "{0, 42}");
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 2);
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void python_assistance_stale(void)
{
    IocWindow *window = with_kernel();
    g_autofree char *dir = g_dir_make_tmp("iocaste-hints-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "stale.ipynb", NULL);
    g_autofree char *marker = g_build_filename(dir, "received", NULL);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    action(window, "win.start");
    wait_idle(window);
    /* Control a real kernel's response times without relying on GTK timing. */
    const char *setup = "import os, time, pathlib\n"
        "def hint(code):\n"
        "    if code == 'late':\n"
        "        pathlib.Path('received').touch()\n"
        "        time.sleep(2.3)\n"
        "    if code == 'exit': os._exit(0)\n"
        "    if code == 'missing': return dict(status='incomplete')\n"
        "    if code == 'nul': return dict(status='incomplete', indent='  \\x00bad')\n"
        "    if code == 'complete': return dict(status='complete')\n"
        "    return dict(status='incomplete', indent=' \\t  ')\n"
        "get_ipython().kernel.do_is_complete = hint\n42";
    run_text(window, 0, setup);
    wait_idle(window);
    GtkTextBuffer *text = buffer(window, 0);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    gtk_text_buffer_set_text(text, "late", -1);
    action(window, "win.indent-newline");
    WAIT_UNTIL(g_file_test(marker, G_FILE_TEST_EXISTS));
    g_assert_nonnull(window->assist);
    g_assert_false(gtk_spinner_get_spinning(window->spinner));
    g_assert_true(enabled(window, "run-all"));
    WAIT_UNTIL(!window->assist);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "late");
    const char *unchanged[] = { "missing", "complete", "nul" };
    for (guint i = 0; i < G_N_ELEMENTS(unchanged); i++) {
        gtk_text_buffer_set_text(text, unchanged[i], -1);
        action(window, "win.indent-newline");
        WAIT_UNTIL(!window->assist);
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, unchanged[i]);
    }
    gtk_text_buffer_set_text(text, "😀abc", -1);
    caret(text, 1);
    action(window, "win.indent-newline");
    g_assert_nonnull(window->assist);
    caret(text, 0);
    caret(text, 1);
    g_assert_null(window->assist);
    action(window, "win.indent-newline");
    GtkTextIter start, cursor;
    gtk_text_buffer_get_start_iter(text, &start);
    gtk_text_buffer_get_iter_at_offset(text, &cursor, 1);
    gtk_text_buffer_select_range(text, &cursor, &start);
    g_assert_null(window->assist);
    caret(text, 1);
    action(window, "win.indent-newline");
    gtk_text_buffer_insert_at_cursor(text, "!", -1);
    gtk_text_buffer_undo(text);
    g_assert_null(window->assist);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "😀abc");
    caret(text, 1);
    action(window, "win.indent-newline");
    g_assert_true(press(window, GDK_KEY_Escape, 0));
    g_assert_null(window->assist);
    action(window, "win.indent-newline");
    WAIT_UNTIL(!window->assist);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "😀\n \t  abc");
    gtk_text_buffer_undo(text);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "😀abc");

    gtk_text_buffer_set_text(text, "prin", -1);
    action(window, "win.indent-newline");
    matches(window);
    g_autoptr(GtkWidget) obsolete = g_object_ref(assist_content(window));
    gtk_text_buffer_insert_at_cursor(text, "t", -1);
    g_assert_null(window->assist);
    g_signal_emit_by_name(obsolete, "activate", 0u);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "print");
    caret(text, 4);
    matches(window);
    add_code(window, "40 + 2");
    g_assert_null(window->assist);
    ioc_editor_focus(window, 0);
    action(window, "win.indent-newline");
    action(window, "win.next");
    action(window, "win.previous");
    g_assert_null(window->assist);
    action(window, "win.indent-newline");
    action(window, "win.run-all");
    g_assert_null(window->assist);
    g_assert_false(enabled(window, "complete"));
    g_assert_true(press(window, GDK_KEY_space, GDK_CONTROL_MASK));
    g_assert_null(window->assist);
    wait_idle(window);
    g_assert_cmpstr(preview(window, 1), ==, "42");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "print");

    caret(text, 4);
    matches(window);
    g_autoptr(GtkWidget) before_restart = g_object_ref(assist_content(window));
    action(window, "win.restart");
    g_assert_null(window->assist);
    wait_idle(window);
    g_signal_emit_by_name(before_restart, "activate", 0u);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "print");
    action(window, "win.indent-newline");
    action(window, "win.delete");
    respond(window, "delete");
    WAIT_UNTIL(!dialog(window) && window->rows->len == 1);
    g_assert_null(window->assist);
    g_assert_cmpstr(preview(window, 0), ==, "42");

    g_autofree char *bad_matches = g_strconcat(setup,
        "\nget_ipython().kernel.do_complete = lambda code, cursor_pos: dict(status='ok', "
        "matches=['prefix\\x00tail'], cursor_start=0, cursor_end=1, metadata={})\n42", NULL);
    run_text(window, 0, bad_matches);
    wait_idle(window);
    gtk_text_buffer_set_text(buffer(window, 0), "p", -1);
    action(window, "win.complete");
    WAIT_UNTIL(!window->assist || assist_content(window));
    g_assert_null(window->assist);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "p");
    gtk_text_buffer_set_text(buffer(window, 0), "exit", -1);
    action(window, "win.indent-newline");
    WAIT_UNTIL(dialog(window) && window->phase == IOC_OFF);
    g_assert_null(window->assist);
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_cmpstr(preview(window, 0), ==, "42");
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_remove(marker), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void assert_reaped(const char *pid)
{
    g_assert_cmpuint(g_ascii_strtoull(pid, NULL, 10), >, 1);
    g_autofree char *process = g_build_filename("/proc", pid, NULL);
    g_assert_false(g_file_test(process, G_FILE_TEST_EXISTS));
}

static void check_rich_preview(IocWindow *window)
{
    const char *text = preview(window, 0);
    g_assert_nonnull(strstr(text, "out"));
    g_assert_nonnull(strstr(text, "[stderr] err"));
    g_assert_nonnull(strstr(text, "\"nested\": [\n    1,\n    true\n  ]"));
    g_assert_null(strstr(text, "plain"));
    g_assert_null(strstr(text, "<b>"));
}

static void python_lifecycle(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-live-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "live.ipynb", NULL);
    IocWindow *window = with_kernel();
    g_assert_cmpstr(syntax(window, 0), ==, "python3");
    gtk_text_buffer_set_text(buffer(window, 0), "import os, time\nx = 41\nprint(os.getcwd())\nos.getpid()", -1);
    add_code(window, "x + 1");
    add_code(window, "1 / 0");
    add_code(window, "x = 0");
    ioc_window_save(window, path);
    g_assert_false(enabled(window, "run"));
    WAIT_UNTIL(!window->busy);
    action(window, "win.start");
    wait_idle(window);
    ioc_editor_focus(window, 0);
    action(window, "win.run-all");
    g_assert_false(enabled(window, "delete"));
    g_assert_false(enabled(window, "clear-all"));
    action(window, "win.move-down");
    g_assert_cmpuint(window->selected, ==, 1);
    ioc_editor_focus(window, 0);
    g_assert_false(enabled(window, "delete"));
    gtk_text_buffer_set_text(buffer(window, 0), "x = 999", -1);
    /* An independent submission after Run All must survive the batch error. */
    run_text(window, 3, "x + 1");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, "42");
    g_auto(GStrv) first = g_strsplit(preview(window, 1), "\n", 2);
    g_assert_cmpstr(first[0], ==, dir);
    g_assert_nonnull(first[1]);
    g_assert_nonnull(strstr(preview(window, 2), "ZeroDivisionError"));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 2)), ==, 1);
    g_assert_cmpstr(preview(window, 3), ==, "42");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(window->book, 0))->str, ==, "x = 999");
    g_assert_cmpstr(cell_status(window, 0), ==, "Output from earlier source");

    run_text(window, 0, "import sys\nfrom IPython.display import display\n"
             "print('out', flush=True)\nprint('err', file=sys.stderr, flush=True)\n"
             "display({'text/plain':'plain','text/html':'<b>rich</b>',"
             "'application/json':{'nested':[1,True]}}, raw=True, metadata={'custom':42})");
    wait_idle(window);
    g_assert_cmpstr(cell_status(window, 0), ==, "");
    check_rich_preview(window);
    g_autofree char *rich = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
    g_assert_nonnull(strstr(rich, "\"text/plain\":\"plain\""));
    g_assert_nonnull(strstr(rich, "<b>rich</b>"));
    g_assert_nonnull(strstr(rich, "\"nested\":[1,true]"));
    g_assert_nonnull(strstr(rich, "\"custom\":42"));

    const char *sleep = "import time\nprint('standby', flush=True)\ntime.sleep(60)";
    run_text(window, 3, sleep);
    WAIT_UNTIL(strstr(preview(window, 3), "standby"));
    g_autofree char *old = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 3));
    g_assert_nonnull(strstr(old, "42"));
    run_text(window, 1, "x = 0");
    action(window, "win.interrupt");
    g_assert_cmpint(window->phase, ==, IOC_INTERRUPTING);
    wait_idle(window);
    g_assert_nonnull(strstr(preview(window, 3), "KeyboardInterrupt"));
    run_text(window, 3, "x + 1");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 3), ==, "42");
    run_text(window, 3, sleep);
    WAIT_UNTIL(strstr(preview(window, 3), "standby"));
    action(window, "win.restart");
    g_assert_cmpstr(preview(window, 3), ==, "42");
    wait_idle(window);
    assert_reaped(first[1]);
    run_text(window, 3, "'x' in globals()");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 3), ==, "False");
    run_text(window, 1, "import os; os.getpid()");
    wait_idle(window);
    g_autofree char *pid = g_strdup(preview(window, 1));
    run_text(window, 3, sleep);
    WAIT_UNTIL(strstr(preview(window, 3), "standby"));
    action(window, "win.close");
    respond(window, "cancel");
    WAIT_UNTIL(!dialog(window));
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
    action(window, "win.close");
    respond(window, "save");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    assert_reaped(pid);

    window = open_window(path);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(ioc_notebook_kernel(window->book), ==, kernel);
    g_autofree char *saved = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
    g_assert_cmpstr(saved, ==, rich);
    check_rich_preview(window);
    g_assert_cmpstr(preview(window, 3), ==, "False");
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void check_displays(IocWindow *window)
{
    const guint outputs[] = { 1, 0, 0, 1, 1, 0 };
    for (guint i = 0; i < G_N_ELEMENTS(outputs); i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        guint64 count;
        g_assert_true(ioc_cell_execution_count(cell, &count));
        g_assert_cmpuint(count, ==, i + 1);
        g_assert_cmpuint(ioc_cell_output_count(cell), ==, outputs[i]);
        g_assert_null(output_at(window, i, outputs[i]));
        if (!outputs[i])
            continue;
        yyjson_val *item = yyjson_arr_get_first(ioc_cell_outputs(cell));
        g_assert_true(yyjson_equals_str(yyjson_obj_get(item, "output_type"), "display_data"));
        g_assert_null(yyjson_obj_get(item, "transient"));
        yyjson_val *data = yyjson_obj_get(item, "data");
        if (i == 0) {
            const char *bar = yyjson_get_str(yyjson_obj_get(data, "text/plain"));
            g_assert_nonnull(bar);
            g_assert_nonnull(strstr(bar, "2/2"));
            g_assert_cmpstr(preview(window, i), ==, bar);
        } else {
            g_assert_true(yyjson_equals_str(yyjson_obj_get(data, "text/plain"), "done"));
            g_assert_true(yyjson_equals_str(yyjson_obj_get(data, "text/markdown"), "**done**"));
            g_assert_cmpstr(preview(window, i), ==, "**done**");
            yyjson_val *metadata = yyjson_obj_get(item, "metadata");
            g_assert_cmpuint(yyjson_obj_size(metadata), ==, 1);
            g_assert_cmpstr(yyjson_get_raw(yyjson_obj_get(metadata, "step")), ==, "2");
        }
    }
}

static void python_displays(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-displays-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "displays.ipynb", NULL);
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "from IPython.display import ProgressBar, display\n"
                             "bar = ProgressBar(2)\nbar.display()", -1);
    add_code(window, "bar.progress = 1");
    add_code(window, "bar.progress = 2");
    add_code(window, "h = display({'text/plain':'start'}, raw=True, display_id='n6')\n"
                     "h.update({'text/plain':'local'}, raw=True, metadata={'step':1})");
    add_code(window, "peer = display({'text/plain':'peer'}, raw=True, display_id='n6', metadata={'peer':True})");
    action(window, "win.run-all");
    wait_idle(window);
    g_assert_nonnull(strstr(preview(window, 0), "2/2"));
    g_assert_cmpstr(preview(window, 3), ==, "local");
    g_assert_cmpstr(preview(window, 4), ==, "peer");
    g_autofree char *local = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 3));
    g_autofree char *peer = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 4));
    g_assert_nonnull(strstr(local, "\"metadata\":{\"step\":1}"));
    g_assert_nonnull(strstr(peer, "\"metadata\":{\"peer\":true}"));

    /* Saving replaces the backing JSON, not the live DisplayHandle targets. */
    add_code(window, "h.update({'text/plain':'done', 'text/markdown':'**done**'}, raw=True, metadata={'step':2})");
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    action(window, "win.run");
    wait_idle(window);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    check_displays(window);
    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));

    action(window, "win.restart");
    wait_idle(window);
    add_code(window, "from IPython.display import update_display\n"
                     "update_display({'text/plain':'stale'}, raw=True, display_id='n6')");
    action(window, "win.run");
    wait_idle(window);
    check_execution(ioc_notebook_cell(window->book, 6), 1, "[]");
    g_assert_null(output_at(window, 6, 0));
    check_displays(window);
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));

    window = open_window(path);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_cmpuint(window->rows->len, ==, 6);
    check_displays(window);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void check_running_save(IocNotebook *book, const char *source, guint64 count, const char *outputs)
{
    g_assert_nonnull(book);
    g_assert_cmpuint(ioc_notebook_count(book), ==, 2);
    IocCell *first = ioc_notebook_cell(book, 0);
    g_assert_cmpstr(ioc_cell_source(first)->str, ==, source);
    check_execution(first, count, outputs);
    IocCell *queued = ioc_notebook_cell(book, 1);
    g_assert_false(ioc_cell_execution_count(queued, &count));
    g_assert_cmpuint(ioc_cell_output_count(queued), ==, 0);
}

static void python_save_running(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-live-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "running.ipynb", NULL);
    IocWindow *window = with_kernel();
    GtkTextBuffer *text = buffer(window, 0);
    gtk_text_buffer_set_text(text, "6 * 7", -1);
    action(window, "win.run");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, "42");
    g_autofree char *prior = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
    const char *running = "import time\nprint('standby', flush=True)\ntime.sleep(60)";
    const char *edited = "import time\nprint('again', flush=True)\ntime.sleep(60)";
    gtk_text_buffer_set_text(text, running, -1);
    add_code(window, "print('queued')");
    action(window, "win.run-all");
    WAIT_UNTIL(strstr(preview(window, 0), "standby"));
    g_assert_true(ioc_execution_pending(window, g_ptr_array_index(window->rows, 1)));
    g_assert_false(window->busy);
    g_assert_true(enabled(window, "save"));
    g_assert_true(enabled(window, "save-as"));
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
    ioc_window_save(window, path);
    g_assert_true(window->busy);
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
    g_assert_false(gtk_widget_get_sensitive(window->scroll));
    g_assert_false(enabled(window, "save"));
    g_assert_false(enabled(window, "save-as"));
    g_assert_false(enabled(window, "close"));
    g_assert_false(enabled(window, "insert"));
    g_assert_false(enabled(window, "run"));
    g_assert_false(enabled(window, "run-all"));
    g_assert_false(enabled(window, "restart"));
    g_assert_false(enabled(window, "shutdown"));
    g_assert_true(enabled(window, "interrupt"));
    gtk_text_buffer_set_text(text, edited, -1);  /* A paste requested before the editor was locked. */
    action(window, "win.interrupt");
    g_assert_cmpint(window->phase, ==, IOC_INTERRUPTING);
    g_assert_true(window->busy);
    /* The file callback and the interrupted execution can finish in either order. */
    WAIT_UNTIL(!window->busy);
    wait_idle(window);
    g_assert_true(gtk_widget_get_sensitive(window->scroll));
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(cell_status(window, 0), ==, "Output from earlier source");
    g_assert_nonnull(strstr(preview(window, 0), "KeyboardInterrupt"));
    g_assert_null(output_at(window, 1, 0));
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    yyjson_val *stream = yyjson_arr_get_first(ioc_cell_outputs(cell));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(stream, "name"), "stdout"));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(stream, "text"), "standby\n"));
    g_autofree char *completed = ioc_cell_outputs_json(cell);
    g_assert_nonnull(strstr(completed, "KeyboardInterrupt"));
    check_running_save(window->book, edited, 2, completed);
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    check_running_save(disk, running, 1, prior);

    action(window, "win.save");
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_autoptr(IocNotebook) saved = ioc_notebook_open(path, NULL);
    check_running_save(saved, edited, 2, completed);

    /* A clean notebook still has work to lose when closing mid-execution. */
    ioc_editor_focus(window, 0);
    action(window, "win.run");
    WAIT_UNTIL(strstr(preview(window, 0), "again"));
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void python_idle_exit(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-exit-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "idle.ipynb", NULL);
    g_autofree char *marker = g_build_filename(dir, "exit", NULL);
    IocWindow *window = with_kernel();
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    g_assert_cmpstr(ioc_notebook_path(window->book), ==, path);
    gtk_text_buffer_set_text(buffer(window, 0),
        "import os, threading, time\n"
        "def exit_on_marker():\n"
        "    while not os.path.exists('exit'):\n"
        "        time.sleep(0.02)\n"
        "    os._exit(23)\n"
        "threading.Thread(target=exit_on_marker, daemon=True).start()\n"
        "os.getpid()", -1);
    action(window, "win.run");
    wait_idle(window);
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *pid = g_strdup(preview(window, 0));
    g_autofree char *outputs = ioc_cell_outputs_json(cell);
    const char *edit = "import os; os.getpid()";
    gtk_text_buffer_set_text(buffer(window, 0), edit, -1);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_true(enabled(window, "complete"));

    /* Only the idle kernel sees the marker. No request probes its liveness. */
    g_assert_true(g_file_set_contents(marker, "", 0, NULL));
    WAIT_UNTIL(window->phase == IOC_OFF && dialog(window));
    assert_reaped(pid);
    g_assert_cmpstr(adw_window_title_get_subtitle(window->title), ==, "Offline");
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window))), "Run a cell"));
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(enabled(window, "start"));
    g_assert_true(enabled(window, "run"));
    g_assert_false(enabled(window, "shutdown"));
    g_assert_false(enabled(window, "complete"));
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, edit);
    g_autofree char *preserved = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(preserved, ==, outputs);
    g_assert_cmpstr(preview(window, 0), ==, pid);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 1);

    action(window, "win.run");
    g_assert_cmpint(window->phase, ==, IOC_STARTING);
    wait_idle(window);
    g_autofree char *fresh = g_strdup(preview(window, 0));
    g_assert_cmpstr(fresh, !=, pid);
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 1);
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    assert_reaped(fresh);
    g_assert_cmpint(g_remove(marker), ==, 0);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void python_restart(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "stale = 1", -1);
    action(window, "win.run");
    for (guint i = 0; i < 3; i++) {
        g_assert_cmpint(window->phase, ==, IOC_STARTING);
        action(window, "win.restart");
        g_assert_cmpint(window->phase, ==, IOC_STOPPING);
        g_assert_false(enabled(window, "restart"));
        WAIT_UNTIL(window->phase == IOC_STARTING);
    }
    wait_idle(window);
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 0)), ==, 0);
    run_text(window, 0, "'stale' in globals()");
    wait_idle(window);
    g_assert_cmpstr(preview(window, 0), ==, "False");

    for (guint i = 0; i < 2; i++) {
        run_text(window, 0, "import os; os.getpid()");
        wait_idle(window);
        g_autofree char *pid = g_strdup(preview(window, 0));
        run_text(window, 0, "import time; print('running', flush=True); time.sleep(60)");
        WAIT_UNTIL(strstr(preview(window, 0), "running"));
        run_text(window, 0, "stale = 2");
        action(window, "win.restart");
        g_assert_cmpstr(preview(window, 0), ==, pid);
        if (!i) {
            wait_idle(window);
            run_text(window, 0, "'stale' in globals()");
            wait_idle(window);
            g_assert_cmpstr(preview(window, 0), ==, "False");
        } else {
            g_assert_cmpint(window->phase, ==, IOC_STOPPING);
            action(window, "win.close");
            respond(window, "discard");
            WAIT_UNTIL(!gtk_application_get_windows(app));
        }
        assert_reaped(pid);
    }
}

static void python_windows(void)
{
    IocWindow *a = with_kernel(), *b = with_kernel();
    action(a, "win.start");
    action(b, "win.start");
    wait_idle(a);
    wait_idle(b);
    run_text(a, 0, "import os; x = 17; os.getpid()");
    run_text(b, 0, "import os; x = 42; os.getpid()");
    wait_idle(a);
    wait_idle(b);
    g_autofree char *pid_a = g_strdup(preview(a, 0));
    g_autofree char *pid_b = g_strdup(preview(b, 0));
    g_assert_cmpstr(pid_a, !=, pid_b);
    run_text(a, 0, "import time; print(x, flush=True); time.sleep(60)");
    WAIT_UNTIL(g_str_equal(preview(a, 0), "17\n"));
    run_text(b, 0, "x");
    wait_idle(b);
    g_assert_cmpstr(preview(b, 0), ==, "42");
    g_assert_cmpint(a->phase, ==, IOC_BUSY);
    action(a, "win.shutdown");
    g_assert_cmpint(a->phase, ==, IOC_STOPPING);
    action(a, "win.close");
    respond(a, "discard");
    WAIT_UNTIL(g_list_length(gtk_application_get_windows(app)) == 1);
    assert_reaped(pid_a);
    run_text(b, 0, "x + 1");
    wait_idle(b);
    g_assert_cmpstr(preview(b, 0), ==, "43");
    action(b, "win.close");
    respond(b, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    assert_reaped(pid_b);
}

static GBytes *pixels(GdkTexture *texture)
{
    g_autoptr(GdkTextureDownloader) downloader = gdk_texture_downloader_new(texture);
    gsize stride;
    return gdk_texture_downloader_download_bytes(downloader, &stride);
}

static GtkWidget *area_at(IocWindow *window, guint index, guint position)
{
    GtkWidget *panel = output_at(window, index, position);
    if (!GTK_IS_BOX(panel))
        return NULL;
    GtkWidget *first = gtk_widget_get_first_child(panel);
    GtkWidget *frame = first ? gtk_widget_get_next_sibling(first) : NULL;
    GtkWidget *area = frame ? gtk_widget_get_first_child(frame) : NULL;
    return GTK_IS_GL_AREA(area) ? area : NULL;
}

static void m3_fallback(void)
{
    if (gdk_display_prepare_gl(gdk_display_get_default(), NULL)) {
        g_test_skip("Use Broadway to test a display without GL");
        return;
    }
    IocWindow *window = open_window("tests/fixtures/m3-formats.ipynb");
    for (guint i = 0; i < 5; i++)
        WAIT_UNTIL(texture_at(window, 0, i));
    g_assert_cmpstr(preview(window, 0), ==, "Sine grid: surface lists\nSine grid: surface typed");
    gtk_window_destroy(GTK_WINDOW(window));
    window = open_window("tests/fixtures/line-overlays.ipynb");
    g_assert_true(g_str_has_prefix(preview(window, 0), "Surface with a broken red line"));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *plot_panel(GtkWidget *area)
{
    return gtk_widget_get_parent(gtk_widget_get_parent(area));
}

/* Force an actual snapshot even if the compositor has suspended the window. */
static GBytes *mesh_pixels(GtkWidget *area, int width)
{
    g_assert_true(gtk_widget_get_mapped(area));
    int height;
    GtkWidget *frame = gtk_widget_get_parent(area);
    gtk_widget_get_size_request(frame, NULL, &height);
    gtk_widget_allocate(frame, width, height, -1, NULL);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gtk_widget_snapshot_child(gtk_widget_get_parent(area), area, snapshot);
    g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(snapshot);
    g_assert_nonnull(node);
    g_assert_null(gtk_gl_area_get_error(GTK_GL_AREA(area)));
    GskRenderer *renderer = gtk_native_get_renderer(gtk_widget_get_native(area));
    g_autoptr(GdkTexture) texture = gsk_renderer_render_texture(renderer, node, NULL);
    g_autoptr(GdkTextureDownloader) downloader = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
    gsize stride;
    GBytes *image = gdk_texture_downloader_download_bytes(downloader, &stride);
    const guint8 *data = g_bytes_get_data(image, NULL);
    guint colored = 0;
    for (int y = 0; y < gdk_texture_get_height(texture); y++) {
        for (int x = 0; x < gdk_texture_get_width(texture); x++) {
            const guint8 *p = data + y * stride + x * 4;
            colored += memcmp(p, data, 3) != 0;
        }
    }
    g_assert_cmpuint(colored, >, 100);
    g_assert_cmpuint(colored, <, g_bytes_get_size(image) / 5);
    return image;
}

static GtkEventController *controller_of(GtkWidget *widget, GType type)
{
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) item = g_list_model_get_item(list, i);
        if (G_TYPE_CHECK_INSTANCE_TYPE(item, type))
            return g_steal_pointer(&item);
    }
    g_error("Missing %s", g_type_name(type));
}

static gboolean plot_wheel(GtkWidget *area)
{
    g_autoptr(GtkEventController) scroll = controller_of(area, GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    gboolean handled;
    g_signal_emit_by_name(scroll, "scroll", 0., -1., &handled);
    return handled;
}

static void check_export(GtkWidget *area, GBytes *expected, const char *destination)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) image = ioc_plot_capture(area, &error);
    g_assert_no_error(error);
    g_assert_nonnull(image);
    g_autofree char *dir = destination ? NULL : g_dir_make_tmp("iocaste-export-XXXXXX", NULL);
    g_autofree char *path = destination ? g_strdup(destination) : g_build_filename(dir, "scene.png", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(ioc_plot_write_png(image, file, &error));
    g_assert_no_error(error);
    g_autoptr(GdkTexture) decoded = gdk_texture_new_from_file(file, &error);
    g_assert_no_error(error);
    int scale = gtk_widget_get_scale_factor(area);
    g_assert_cmpint(gdk_texture_get_width(decoded), ==, gtk_widget_get_width(area) * scale);
    g_assert_cmpint(gdk_texture_get_height(decoded), ==, gtk_widget_get_height(area) * scale);
    if (scale == 1) {
        g_autoptr(GdkTextureDownloader) downloader = gdk_texture_downloader_new(decoded);
        gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
        gsize stride;
        g_autoptr(GBytes) rgba = gdk_texture_downloader_download_bytes(downloader, &stride);
        g_assert_true(g_bytes_equal(expected, rgba));
    }
    if (dir) {
        g_autoptr(GFile) wrong = g_file_new_build_filename(dir, "notebook.ipynb", NULL);
        g_assert_false(ioc_plot_write_png(image, wrong, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_assert_false(g_file_query_exists(wrong, NULL));
        g_assert_cmpint(g_unlink(path), ==, 0);
        g_assert_cmpint(g_rmdir(dir), ==, 0);
    }
}

/* Only for a private GTK display with the in-process file chooser. Drive
 * GTK's dialog implementation, not a portal or the user's desktop. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS
static GtkWindow *file_picker(IocWindow *window)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) picker = g_list_model_get_item(windows, i);
        if (GTK_IS_FILE_CHOOSER(picker) && gtk_window_get_transient_for(picker) == GTK_WINDOW(window) &&
            gtk_widget_get_mapped(GTK_WIDGET(picker)))
            return g_steal_pointer(&picker);
    }
    return NULL;
}

static gboolean export_destination(GtkFileChooser *chooser, GFile *expected)
{
    g_autoptr(GFile) actual = gtk_file_chooser_get_file(chooser);
    return actual && g_file_equal(actual, expected);
}

static void export_dialog(void)
{
    IocWindow *window = open_window("tests/fixtures/scene-layout.ipynb");
    WAIT_UNTIL(area_at(window, 0, 0));
    GtkWidget *area = area_at(window, 0, 0);
    WAIT_UNTIL(gtk_widget_get_width(area) > 0);
    g_assert_true(gtk_widget_grab_focus(area));
    g_autoptr(GtkEventController) click = controller_of(area, GTK_TYPE_GESTURE_CLICK);
    g_assert_cmpuint(gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(click)), ==, GDK_BUTTON_SECONDARY);
    g_signal_emit_by_name(click, "pressed", 1, 120., 80.);
    GtkWidget *menu = gtk_widget_get_first_child(area);
    g_assert_true(GTK_IS_POPOVER_MENU(menu));
    WAIT_UNTIL(gtk_widget_get_mapped(menu));
    GMenuModel *model = gtk_popover_menu_get_menu_model(GTK_POPOVER_MENU(menu));
    g_autofree char *name = NULL;
    g_assert_true(g_menu_model_get_item_attribute(model, 0, G_MENU_ATTRIBUTE_ACTION, "s", &name));
    gtk_popover_popdown(GTK_POPOVER(menu));
    g_assert_false(plot_wheel(area));
    g_assert_true(gtk_widget_activate_action(menu, name, NULL));
    WAIT_UNTIL(dialog(window) || dismiss_picker(window));
    if (dialog(window))
        g_error("Export action: %s", adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(window))));
    g_autoptr(GdkTexture) view = NULL;
    WAIT_UNTIL((view = ioc_plot_capture(area, NULL)));
    g_assert_true(gtk_widget_activate_action(area, name, NULL));
    g_autoptr(GtkWindow) picker = NULL;
    WAIT_UNTIL((picker = file_picker(window)));
    g_autofree char *dir = g_dir_make_tmp("iocaste-chooser-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "view.png", NULL);
    g_autoptr(GFile) target = g_file_new_for_path(path);
    GtkFileChooser *chooser = GTK_FILE_CHOOSER(picker);
    /* Initial folder discovery is asynchronous. Use an absolute destination
     * so that a later folder change cannot redirect the save. */
    gtk_file_chooser_set_current_name(chooser, path);
    WAIT_UNTIL(export_destination(chooser, target));
    /* The pending export must not follow a changed camera. */
    g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_signal_emit_by_name(drag, "drag-update", 50., 12.);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    GtkWidget *save = gtk_window_get_default_widget(picker);
    g_assert_true(GTK_IS_BUTTON(save));
    WAIT_UNTIL(gtk_widget_is_sensitive(save));
    g_assert_true(gtk_widget_activate(save));
    WAIT_UNTIL(!gtk_widget_get_mapped(GTK_WIDGET(picker)));
    WAIT_UNTIL(g_file_query_exists(target, NULL) || dialog(window));
    g_assert_null(dialog(window));
    g_autoptr(GdkTexture) saved = gdk_texture_new_from_file(target, NULL);
    g_assert_nonnull(saved);
    g_autoptr(GBytes) before = pixels(view), after = pixels(saved);
    g_assert_true(g_bytes_equal(before, after));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_true(g_file_delete(target, NULL, NULL));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    gtk_window_destroy(GTK_WINDOW(window));
}
G_GNUC_END_IGNORE_DEPRECATIONS

static void mesh_controls(GtkWidget *area, GtkWidget *other)
{
    g_autoptr(GBytes) before = mesh_pixels(area, 480);
    g_autoptr(GBytes) independent = mesh_pixels(other, 480);
    g_autoptr(GtkEventController) motion = controller_of(area, GTK_TYPE_EVENT_CONTROLLER_MOTION);
    g_assert_true(gtk_widget_grab_focus(other));
    g_signal_emit_by_name(motion, "enter", 10., 10.);
    g_assert_true(gtk_widget_is_focus(other));
    g_assert_null(gtk_widget_get_cursor(area));
    g_assert_false(plot_wheel(area));
    g_assert_true(gtk_widget_grab_focus(area));
    g_assert_false(plot_wheel(area));
    g_autoptr(GBytes) untouched = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(before, untouched));

    /* GtkGestureDrag starts at the primary press, even for a stationary click. */
    g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
    g_assert_cmpuint(gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(drag)), ==, GDK_BUTTON_PRIMARY);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_signal_emit_by_name(drag, "drag-end", 0., 0.);
    g_assert_nonnull(gtk_widget_get_cursor(area));
    g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(area)), ==, "grab");
    g_assert_null(gtk_widget_get_cursor(other));
    g_assert_true(plot_wheel(area));
    g_assert_false(plot_wheel(other));
    g_autoptr(GBytes) clicked = mesh_pixels(area, 480);
    g_assert_false(g_bytes_equal(before, clicked));
    g_signal_emit_by_name(motion, "leave");
    g_assert_null(gtk_widget_get_cursor(area));
    g_assert_true(gtk_widget_is_focus(area));
    g_assert_false(plot_wheel(area));

    g_signal_emit_by_name(motion, "enter", 10., 10.);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_assert_true(gtk_widget_grab_focus(other));
    g_assert_null(gtk_widget_get_cursor(area));
    g_assert_false(plot_wheel(other));
    g_assert_true(gtk_widget_grab_focus(area));
    g_assert_false(plot_wheel(area));
    g_assert_true(gtk_widget_grab_focus(other));
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_assert_true(gtk_widget_is_focus(area));
    g_signal_emit_by_name(drag, "drag-update", 50., 12.);
    g_autoptr(GBytes) orbited = mesh_pixels(area, 480);
    g_assert_false(g_bytes_equal(clicked, orbited));
    g_assert_true(plot_wheel(area));
    g_autoptr(GBytes) zoomed = mesh_pixels(area, 480);
    g_assert_false(g_bytes_equal(orbited, zoomed));
    g_autoptr(GBytes) unchanged = mesh_pixels(other, 480);
    g_assert_true(g_bytes_equal(independent, unchanged));
    g_autoptr(GtkEventController) keys = controller_of(area, GTK_TYPE_EVENT_CONTROLLER_KEY);
    gboolean handled;
    g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_Escape, 0u, 0, &handled);
    g_assert_true(handled);
    g_assert_true(gtk_widget_is_focus(area));
    g_assert_null(gtk_widget_get_cursor(area));
    g_assert_false(plot_wheel(area));
    g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_Escape, 0u, 0, &handled);
    g_assert_false(handled);
    g_autoptr(GBytes) escaped = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(zoomed, escaped));
    GtkWidget *panel = plot_panel(area);
    g_signal_emit_by_name(find_button(panel, "Reset"), "clicked");
    g_autoptr(GBytes) restored = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(before, restored));
    g_autoptr(GBytes) resized = mesh_pixels(area, 260);
    g_assert_cmpuint(g_bytes_get_size(resized), <, g_bytes_get_size(before));
    g_assert_null(find_button(panel, "Show original"));
    GtkWidget *original = gtk_widget_get_next_sibling(gtk_widget_get_parent(area));
    g_assert_null(adw_clamp_get_child(ADW_CLAMP(original)));
    g_assert_false(gtk_widget_get_visible(original));
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    gtk_widget_set_visible(area, FALSE);
    g_assert_null(gtk_widget_get_cursor(area));
    gtk_widget_unrealize(area);
    g_assert_null(gtk_gl_area_get_context(GTK_GL_AREA(area)));
    gtk_widget_set_visible(area, TRUE);
    g_assert_false(plot_wheel(area));
    g_autoptr(GBytes) again = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(before, again));
    GtkWidget *grip = gtk_widget_get_next_sibling(original);
    g_autoptr(GtkEventController) resize = controller_of(grip, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(resize, "drag-update", 0., 60.);
    g_autoptr(GBytes) taller = mesh_pixels(area, 480);
    g_assert_cmpint(gtk_widget_get_height(area), ==, 400);
    g_assert_cmpuint(g_bytes_get_size(taller), >, g_bytes_get_size(before));
    check_export(area, taller, NULL);
    /* A saved PNG is still available automatically on loss of GL. */
    g_autoptr(GError) error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "lost GL");
    gtk_gl_area_set_error(GTK_GL_AREA(area), error);
    g_assert_null(ioc_plot_capture(area, NULL));
    gboolean rendered;
    g_signal_emit_by_name(area, "render", gtk_gl_area_get_context(GTK_GL_AREA(area)), &rendered);
    WAIT_UNTIL(gtk_widget_get_visible(original));
    WAIT_UNTIL(GTK_IS_PICTURE(adw_clamp_get_child(ADW_CLAMP(original))));
}

static void mesh_updates(IocWindow *window)
{
    GtkWidget *card = g_ptr_array_index(window->rows, 0);
    g_autoptr(IocOutput) out = ioc_output_new();
    ioc_results_show(card, NULL, out);
    const char *plot = "{\"transient\":{\"display_id\":\"a\"},\"data\":{\"" IOC_MESH_MIME "\":"
                       "{\"data\":[{\"type\":\"surface\",\"z\":[[1,2],[3,4]]}]},\"text/plain\":\"surface\"}}";
    const char *tilted = "{\"transient\":{\"display_id\":\"a\"},\"data\":{\"" IOC_MESH_MIME "\":"
                         "{\"data\":[{\"type\":\"surface\",\"z\":[[1,2],[3,4]]}],\"layout\":{\"scene\":{\"camera\":{"
                         "\"eye\":{\"x\":-2,\"y\":-1,\"z\":1},\"projection\":{\"type\":\"orthographic\"}}}}},"
                         "\"text/plain\":\"surface\"}}";
    const char *bad = "{\"transient\":{\"display_id\":\"a\"},\"data\":{\"" IOC_MESH_MIME "\":"
                      "{\"data\":[{\"type\":\"surface\",\"z\":[[1,null],[3,4]]}]},\"text/plain\":\"invalid\"}}";
    g_assert_true(ioc_output_push(out, "display_data", plot, NULL));
    ioc_results_show(card, NULL, out);
    g_autoptr(GtkWidget) removed = g_object_ref(output_at(window, 0, 0));
    g_assert_true(ioc_output_push(out, "update_display_data", bad, NULL));
    g_assert_true(ioc_output_push(out, "display_data", plot, NULL));
    ioc_results_show(card, NULL, out);
    WAIT_UNTIL(area_at(window, 0, 1));
    g_assert_null(gtk_widget_get_first_child(removed));
    GtkWidget *fallback = gtk_widget_get_first_child(output_at(window, 0, 0));
    WAIT_UNTIL(gtk_widget_get_visible(fallback));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(fallback)), ==, "invalid");
    g_autoptr(GtkWidget) prior = g_object_ref(area_at(window, 0, 1));
    g_autoptr(GBytes) initial = mesh_pixels(prior, 480);
    g_autoptr(GtkEventController) drag = controller_of(prior, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_signal_emit_by_name(drag, "drag-update", 50., 12.);
    g_autoptr(GBytes) orbited = mesh_pixels(prior, 480);
    g_assert_false(g_bytes_equal(initial, orbited));
    g_assert_true(ioc_output_push(out, "update_display_data", tilted, NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(area_at(window, 0, 1) == prior);
    g_assert_true(ioc_result_pending(output_at(window, 0, 1)));

    /* The old plot remains interactive until the main loop commits the swap. */
    g_assert_true(plot_wheel(prior));
    g_autoptr(GBytes) zoomed = mesh_pixels(prior, 480);
    g_assert_false(g_bytes_equal(orbited, zoomed));
    GtkWidget *grip = gtk_widget_get_last_child(plot_panel(prior));
    g_autoptr(GtkEventController) resize = controller_of(grip, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(resize, "drag-update", 0., 60.);
    g_autoptr(GBytes) latest = mesh_pixels(prior, 480);
    WAIT_UNTIL(area_at(window, 0, 1) != prior);
    g_assert_nonnull(area_at(window, 0, 1));
    GtkWidget *area = area_at(window, 0, 1);
    g_assert_false(plot_wheel(prior));
    g_assert_false(plot_wheel(area));
    g_autoptr(GBytes) swapped = mesh_pixels(area, 480);
    g_assert_cmpint(gtk_widget_get_height(area), ==, 400);
    g_assert_true(g_bytes_equal(latest, swapped));
    check_export(area, swapped, NULL);

    /* Output widgets replace the same slot directly, without a display ID.
     * Change geometry and back: only the second swap should reproduce A. */
    g_autoptr(IocOutput) widget = ioc_output_new();
    const char *bent = "{\"data\":{\"" IOC_MESH_MIME "\":{\"data\":[{\"type\":\"surface\",\"z\":[[4,2],[1,4]]}]}}}";
    g_assert_true(ioc_output_push(widget, "display_data", bent, NULL));
    g_autoptr(GPtrArray) changed = ioc_output_blocks(widget, TRUE);
    g_autoptr(GPtrArray) current = ioc_output_blocks(out, TRUE);
    GtkWidget *slot = output_at(window, 0, 1);
    g_assert_true(ioc_result_render(g_ptr_array_index(changed, 0), slot) == slot);
    WAIT_UNTIL(!ioc_result_pending(output_at(window, 0, 1)));
    area = area_at(window, 0, 1);
    g_autoptr(GBytes) different = mesh_pixels(area, 480);
    g_assert_cmpint(gtk_widget_get_height(area), ==, 400);
    g_assert_false(g_bytes_equal(latest, different));
    slot = output_at(window, 0, 1);
    g_assert_true(ioc_result_render(g_ptr_array_index(current, 1), slot) == slot);
    WAIT_UNTIL(!ioc_result_pending(output_at(window, 0, 1)));
    g_autoptr(GtkWidget) kept = g_object_ref(area_at(window, 0, 1));
    g_autoptr(GBytes) returned = mesh_pixels(kept, 480);
    g_assert_true(g_bytes_equal(latest, returned));

    /* Hold a sibling back after the new mesh is ready. A later gesture on
     * the old mesh must still transfer at promotion, not at submission. */
    IocResultGroup *group = ioc_result_group_new();
    g_autoptr(GPtrArray) slots = g_ptr_array_new_with_free_func(g_object_unref);
    GtkWidget *gate = gtk_picture_new();
    ioc_result_loading(gate);
    g_ptr_array_add(slots, g_object_ref(output_at(window, 0, 0)));
    g_ptr_array_add(slots, g_object_ref_sink(ioc_result_render(current->pdata[1], NULL)));
    g_ptr_array_add(slots, g_object_ref_sink(gate));
    ioc_result_group_stage(group, output_box(window, 0), slots);
    WAIT_UNTIL(!ioc_result_pending(slots->pdata[1]));
    g_assert_true(kept == area_at(window, 0, 1));
    g_autoptr(GtkEventController) late = controller_of(kept, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(late, "drag-begin", 0., 0.);
    g_signal_emit_by_name(late, "drag-update", 35., 10.);
    g_autoptr(GBytes) at_swap = mesh_pixels(kept, 480);
    g_assert_false(g_bytes_equal(returned, at_swap));
    ioc_result_ready(gate);
    g_assert_false(ioc_result_group_pending(group));
    ioc_result_group_free(group);
    g_assert_true(kept != area_at(window, 0, 1));
    g_object_unref(kept);
    kept = g_object_ref(area_at(window, 0, 1));
    g_assert_false(plot_wheel(kept));
    g_autoptr(GBytes) promoted = mesh_pixels(kept, 480);
    g_assert_true(g_bytes_equal(promoted, at_swap));
    gtk_box_remove(GTK_BOX(output_box(window, 0)), gate);
    g_clear_pointer(&slots, g_ptr_array_unref);

    /* The other destination of the same display ID had no viewer. It gives
     * us an independent rendering of the replacement's producer camera. */
    WAIT_UNTIL(area_at(window, 0, 0));
    GtkWidget *fresh = area_at(window, 0, 0);
    g_autoptr(GBytes) defaults = mesh_pixels(fresh, 480);
    g_assert_cmpint(gtk_widget_get_height(fresh), ==, 340);
    g_assert_false(g_bytes_equal(initial, defaults));
    gtk_widget_set_size_request(gtk_widget_get_parent(fresh), -1, 400);
    g_autoptr(GBytes) expected = mesh_pixels(fresh, 480);
    g_assert_false(g_bytes_equal(swapped, expected));
    g_signal_emit_by_name(find_button(plot_panel(kept), "Reset"), "clicked");
    g_autoptr(GBytes) restored = mesh_pixels(kept, 480);
    g_assert_true(g_bytes_equal(expected, restored));
    g_assert_true(ioc_output_push(out, "stream", "{\"text\":\"more\"}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(kept == area_at(window, 0, 1));
    g_autoptr(GError) error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "lost GL");
    gtk_gl_area_set_error(GTK_GL_AREA(kept), error);
    gboolean handled;
    g_signal_emit_by_name(kept, "render", gtk_gl_area_get_context(GTK_GL_AREA(kept)), &handled);
    g_assert_true(handled);
    WAIT_UNTIL(!gtk_widget_get_realized(kept));
    fallback = gtk_widget_get_first_child(output_at(window, 0, 1));
    g_assert_true(gtk_widget_get_visible(fallback));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(fallback)), ==, "surface");

    /* Clearing a staged replacement ends the slot, even with a reused ID. */
    g_autoptr(GtkEventController) click = controller_of(fresh, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(click, "drag-begin", 0., 0.);
    g_assert_true(plot_wheel(fresh));
    g_autoptr(GBytes) adjusted = mesh_pixels(fresh, 480);
    g_assert_false(g_bytes_equal(expected, adjusted));
    g_autoptr(GtkWidget) held = g_object_ref(output_at(window, 0, 0));
    g_assert_true(ioc_output_push(out, "update_display_data", plot, NULL));
    ioc_results_show(card, NULL, out);
    g_assert_true(ioc_result_pending(held));
    g_assert_true(ioc_output_push(out, "clear_output", "{}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_null(output_at(window, 0, 0));
    g_assert_false(ioc_result_pending(held));
    g_assert_true(ioc_output_push(out, "display_data", tilted, NULL));
    ioc_results_show(card, NULL, out);
    WAIT_UNTIL(area_at(window, 0, 0));
    g_assert_false(plot_wheel(area_at(window, 0, 0)));
    g_autoptr(GBytes) cleared = mesh_pixels(area_at(window, 0, 0), 480);
    g_assert_true(g_bytes_equal(defaults, cleared));
}

static gboolean live_probe(const char *flag)
{
    return kernel && g_strcmp0(g_getenv(flag), "1") == 0;
}

static void run_probe_notebook(IocWindow *window)
{
    g_assert_nonnull(kernel);
    g_assert_cmpstr(ioc_notebook_kernel(window->book), ==, kernel);
    WAIT_UNTIL(enabled(window, "run-all"));
    action(window, "win.run-all");
    wait_idle(window);
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
}

static void m3_notebook(void)
{
    const char *path = g_getenv("M3_NOTEBOOK");
    IocWindow *window = open_window(path ? path : "tests/fixtures/m3-formats.ipynb");
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gboolean live = live_probe("M3_LIVE");
    if (live) {
        g_assert_nonnull(path);
        run_probe_notebook(window);
    }
    const guint positions[] = { 1, 2, 5, 6 };
    for (guint i = 0; i < (live ? 2 : 4); i++) {
        guint cell = live ? i + 1 : 0, pos = live ? 0 : positions[i];
        WAIT_UNTIL(area_at(window, cell, pos));
        GtkWidget *area = area_at(window, cell, pos);
        g_autoptr(GBytes) pixels = mesh_pixels(area, 480);
        if (!i) {
            gtk_gl_area_make_current(GTK_GL_AREA(area));
            g_test_message("%s / %s", glGetString(GL_RENDERER), glGetString(GL_VERSION));
        }
    }
    if (!live) {
        g_autoptr(GtkWidget) other = g_object_ref(area_at(window, 0, 2));
        mesh_controls(area_at(window, 0, 1), other);
        g_assert_false(ioc_notebook_is_dirty(window->book));
        action(window, "win.clear");
        g_assert_false(gtk_widget_get_realized(other));
        mesh_updates(window);
    }
    gtk_window_destroy(GTK_WINDOW(window));
}

/* The two red runs together have the same length as the green line but
 * are wider. Blue lies below the surface and appears only after orbiting. */
static void overlay_pixels(GBytes *pixels, gboolean below)
{
    gsize size;
    const guint8 *p = g_bytes_get_data(pixels, &size);
    guint red = 0, green = 0, blue = 0;
    g_assert_cmpuint(size, ==, 480 * 340 * 4);
    for (gsize i = 0; i < size / 4; i++, p += 4) {
        if (p[0] > 180 && p[1] < 75 && p[2] < 75) {
            red++;
            g_assert_cmpint(ABS((int)(i % 480) - 240), >, 12);
        }
        green += p[1] > 180 && p[0] < 75 && p[2] < 75;
        blue += p[2] > 180 && p[0] < 75 && p[1] < 75;
    }
    g_test_message("Overlay pixels: red %u, green %u, blue %u", red, green, blue);
    if (below) {
        g_assert_cmpuint(blue, >, 75);
        g_assert_cmpuint(green, ==, 0);
    } else {
        g_assert_cmpuint(green, >, 100);
        g_assert_cmpuint(red, >, green * 1.5);
        g_assert_cmpuint(blue, ==, 0);
    }
}

/* Project a receding path with several short segments per pixel. The faint
 * end cap of one segment must not occlude the next segment's center. */
static void dense_path(void)
{
    IocWindow *window = open_window(NULL);
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autoptr(GString) ramp = g_string_new("0");
    g_autoptr(GString) zero = g_string_new("0");
    for (int i = 1; i <= 512; i++) {
        g_string_append_printf(ramp, ",%d", i);
        g_string_append(zero, ",0");
    }
    g_autofree char *plot = g_strdup_printf("{\"data\":{\"" IOC_MESH_MIME "\":{\"data\":["
        "{\"type\":\"scatter3d\",\"mode\":\"lines\",\"line\":{\"width\":3,\"color\":\"red\"},"
        "\"x\":[%s],\"y\":[%s],\"z\":[%s]},{\"type\":\"scatter3d\",\"mode\":\"markers\","
        "\"x\":[0,512],\"y\":[0,512],\"z\":[0,0],\"marker\":{\"size\":12,\"color\":\"blue\"}}],"
        "\"layout\":{\"scene\":{\"camera\":{\"eye\":{\"x\":0,\"y\":-2,\"z\":0},"
        "\"projection\":{\"type\":\"orthographic\"}}}}}}}", ramp->str, ramp->str, zero->str);
    g_assert_true(ioc_output_push(out, "display_data", plot, NULL));
    ioc_results_show(g_ptr_array_index(window->rows, 0), NULL, out);
    WAIT_UNTIL(area_at(window, 0, 0));
    GtkWidget *area = area_at(window, 0, 0);
    g_autoptr(GBytes) frame = mesh_pixels(area, 480);
    const guint8 *p = g_bytes_get_data(frame, NULL);
    guint blue = 0;
    for (int x = 0; x < 480; x++) {
        gboolean red = FALSE;
        for (int y = 0; y < 340; y++) {
            const guint8 *rgb = p + 4 * (480 * y + x);
            red |= rgb[0] > 220 && rgb[1] < 35 && rgb[2] < 35;
            blue += rgb[0] < 35 && rgb[1] < 35 && rgb[2] > 220;
        }
        if (ABS(x - 240) < 50)
            g_assert_true(red);
    }
    g_assert_cmpuint(blue, >, 130);
    check_export(area, frame, NULL);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void line_overlays(void)
{
    IocWindow *window = open_window("tests/fixtures/line-overlays.ipynb");
    gboolean live = live_probe("M4_LIVE");
    if (live) {
        run_probe_notebook(window);
        g_assert_true(ioc_notebook_is_dirty(window->book));
        g_autofree char *output = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
        g_assert_nonnull(strstr(output, "\"bdata\""));
    }
    WAIT_UNTIL(area_at(window, 0, 0));
    GtkWidget *area = area_at(window, 0, 0);
    g_autoptr(GBytes) before = mesh_pixels(area, 480);
    gtk_gl_area_make_current(GTK_GL_AREA(area));
    g_test_message("%s / %s", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    overlay_pixels(before, FALSE);
    g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_signal_emit_by_name(drag, "drag-update", 0., -120.);
    g_autoptr(GBytes) below = mesh_pixels(area, 480);
    overlay_pixels(below, TRUE);
    check_export(area, below, NULL);
    GtkWidget *panel = plot_panel(area);
    g_signal_emit_by_name(find_button(panel, "Reset"), "clicked");
    g_assert_null(find_button(panel, "Show original"));
    g_assert_false(gtk_widget_get_visible(gtk_widget_get_next_sibling(gtk_widget_get_parent(area))));
    gtk_widget_set_visible(area, FALSE);
    gtk_widget_unrealize(area);
    gtk_widget_set_visible(area, TRUE);
    g_autoptr(GBytes) again = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(before, again));
    g_assert_cmpint(ioc_notebook_is_dirty(window->book), ==, live);

    /* A valid solid with an unsupported overlay must not show just the solid. */
    g_autoptr(IocOutput) output = ioc_output_new();
    GtkWidget *card = g_ptr_array_index(window->rows, 0);
    ioc_results_show(card, NULL, output);  /* Start a new execution before revision 1. */
    const char *unsupported = "{\"data\":{\"" IOC_MESH_MIME "\":{\"data\":["
        "{\"type\":\"surface\",\"z\":[[0,0],[0,0]]},{\"type\":\"scatter3d\",\"mode\":\"lines\","
        "\"x\":[0,1],\"y\":[0,1],\"z\":[0,0],\"line\":{\"dash\":\"dot\"}}]},\"text/plain\":\"dotted\"}}";
    g_assert_true(ioc_output_push(output, "display_data", unsupported, NULL));
    ioc_results_show(card, NULL, output);
    GtkWidget *slot = output_at(window, 0, 0);
    GtkWidget *fallback = GTK_IS_LABEL(slot) ? slot : gtk_widget_get_first_child(slot);
    WAIT_UNTIL(gtk_widget_get_visible(fallback));
    g_assert_null(area_at(window, 0, 0));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(fallback)), ==, "dotted");
    mesh_updates(window);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void guide_limits(GtkWidget *area)
{
    IocScene scene = { .boxed = TRUE, .perspective = .45f };
    for (guint i = 0; i < 3; i++) {
        IocAxis *a = &scene.axes[i];
        a->half = 1 / sqrt(3);
        a->line = a->grid = a->visible = TRUE;
        a->n_ticks = IOC_MAX_TICKS;
        for (guint j = 0; j < a->n_ticks; j++)
            a->ticks[j].fraction = (j + .5) / a->n_ticks;
    }
    IocSegment lines[IOC_MAX_GUIDES];
    for (int i = -8; i <= 8; i++) {
        IocCamera camera = { .azimuth = i * G_PI / 8, .elevation = i * .19f, .zoom = 1 };
        IocView view, moved;
        guint n = ioc_guides_prepare(&view, &scene, &camera, area, lines);
        g_assert_cmpuint(n, ==, IOC_MAX_GUIDES);
        camera.x = .25f;
        camera.y = -.125f;
        camera.zoom = 2;
        g_assert_cmpuint(ioc_guides_prepare(&moved, &scene, &camera, area, lines), ==, n);
        g_assert_cmpmem(view.rotation, sizeof view.rotation, moved.rotation, sizeof moved.rotation);
        g_assert_cmpfloat(moved.projection[0], ==, 2 * view.projection[0]);
        g_assert_cmpfloat_with_epsilon(moved.projection[2] - view.projection[2], .25 * 340 / 480, 1e-6);
        g_assert_cmpfloat_with_epsilon(moved.projection[3] - view.projection[3], -.125, 1e-6);
    }
}

static void scene_controls(void)
{
    AdwStyleManager *manager = adw_style_manager_get_default();
    AdwColorScheme prior = adw_style_manager_get_color_scheme(manager);
    adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
    IocWindow *window = open_window("tests/fixtures/scene-layout.ipynb");
    for (guint i = 0; i < 2; i++) {
        WAIT_UNTIL(area_at(window, i, 0));
        GtkWidget *area = area_at(window, i, 0);
        g_autoptr(GBytes) before = mesh_pixels(area, 480);
        gsize size;
        const guint8 *pixels = g_bytes_get_data(before, &size);
        g_assert_cmpuint(size, ==, 480 * 340 * 4);
        g_assert_cmpmem(pixels, 3, "\x16\x28\x3e", 3);
        guint bright = 0, grid = 0;
        for (gsize n = 0; n < size; n += 4) {
            bright += pixels[n] > 212 && pixels[n+1] > 212 && pixels[n+2] > 212;
            grid += pixels[n+2] > 125 && pixels[n+2] > pixels[n] + 50;
        }
        g_test_message("Figure %u: %u bright, %u grid pixels", i, bright, grid);
        check_export(area, before, NULL);
        if (!i) {
            guide_limits(area);
            guint title_pixels = 0;
            for (guint y = 0; y < 340; y++) {
                for (guint x = 0; x < 75; x++)
                    title_pixels += pixels[(480 * y + x) * 4] > 210;
            }
            g_assert_cmpuint(title_pixels, >, 20);
            g_assert_cmpuint(bright, >, 100);
            g_assert_cmpuint(grid, >, 250);
        } else {
            g_assert_cmpuint(bright, ==, 0);
            g_assert_cmpuint(grid, ==, 0);
        }
        g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
        g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
        g_signal_emit_by_name(drag, "drag-update", 160., -155.);
        g_autoptr(GBytes) below = mesh_pixels(area, 480);
        check_export(area, below, NULL);
        g_assert_false(g_bytes_equal(before, below));
        g_signal_emit_by_name(find_button(plot_panel(area), "Reset"), "clicked");
        g_autoptr(GBytes) reset = mesh_pixels(area, 480);
        g_assert_true(g_bytes_equal(before, reset));
        check_export(area, reset, NULL);
        adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_DARK);
        gtk_gl_area_queue_render(GTK_GL_AREA(area));
        g_autoptr(GBytes) dark = mesh_pixels(area, 480);
        g_assert_true(g_bytes_equal(before, dark));
        adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
    }
    adw_style_manager_set_color_scheme(manager, prior);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void scene_snapshot(GtkWidget *area, GBytes *pixels, guint index, const char *view)
{
    const char *directory = g_getenv("M4_SNAPSHOTS");
    g_autofree char *name = directory ? g_strdup_printf("%s/scene-%u-%s.png", directory, index, view) : NULL;
    check_export(area, pixels, name);
}

static void overlay_notebook(void)
{
    IocWindow *window = open_window(g_getenv("M4_NOTEBOOK"));
    gboolean execute = live_probe("M6_EXECUTE");
    if (execute)
        run_probe_notebook(window);
    gboolean dirty = ioc_notebook_is_dirty(window->book);
    g_assert_true(execute || !dirty);
    guint n = ioc_notebook_count(window->book);
    g_assert_cmpuint(n, >, 0);
    for (guint i = 0; i < n; i++) {
        WAIT_UNTIL(area_at(window, i, 0));
        GtkWidget *area = area_at(window, i, 0);
        g_autoptr(GBytes) image = mesh_pixels(area, 480);
        scene_snapshot(area, image, i, "home");
        g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
        g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
        g_signal_emit_by_name(drag, "drag-update", -210., -160.);
        g_autoptr(GBytes) below = mesh_pixels(area, 480);
        scene_snapshot(area, below, i, "below");
        g_assert_false(g_bytes_equal(image, below));
        g_assert_false(gtk_widget_get_visible(gtk_widget_get_next_sibling(gtk_widget_get_parent(area))));
        g_assert_null(find_button(plot_panel(area), "Show original"));
        g_signal_emit_by_name(find_button(plot_panel(area), "Reset"), "clicked");
        g_autoptr(GBytes) reset = mesh_pixels(area, 480);
        g_assert_true(g_bytes_equal(image, reset));
        check_export(area, reset, NULL);
    }
    g_test_message("Exported %u %s figures at scale %d", n, execute ? "re-evaluated" : "saved",
                   gtk_widget_get_scale_factor(GTK_WIDGET(window)));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_cmpint(ioc_notebook_is_dirty(window->book), ==, dirty);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void python_math(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-math-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    IocWindow *window = open_window("tests/fixtures/math.ipynb");
    WAIT_UNTIL(texture_at(window, 1, 0));
    g_autoptr(GBytes) initial = pixels(texture_at(window, 1, 0));
    ioc_editor_focus(window, 1);
    WAIT_UNTIL(enabled(window, "run"));
    action(window, "win.clear");
    g_assert_null(output_at(window, 1, 0));
    action(window, "win.run");
    wait_idle(window);
    WAIT_UNTIL(texture_at(window, 1, 0));
    g_autoptr(GBytes) live = pixels(texture_at(window, 1, 0));
    g_assert_true(g_bytes_equal(initial, live));
    g_autofree char *original = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 1));
    g_assert_nonnull(strstr(original, "text/latex"));
    g_assert_nonnull(strstr(original, "text/plain"));
    g_assert_null(strstr(original, "image/"));
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    action(window, "win.close");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    window = open_window(path);
    WAIT_UNTIL(texture_at(window, 1, 0));
    g_autoptr(GBytes) reopened = pixels(texture_at(window, 1, 0));
    g_assert_true(g_bytes_equal(live, reopened));
    g_autofree char *saved = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 1));
    g_assert_cmpstr(original, ==, saved);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void python_graphics(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-images-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    IocWindow *window = open_window("tests/fixtures/three-results.ipynb");
    WAIT_UNTIL(enabled(window, "run"));
    action(window, "win.clear");
    action(window, "win.run");
    wait_idle(window);
    check_three(window);
    g_autoptr(GBytes) live = pixels(texture_at(window, 0, 1));
    IocCell *cell = ioc_notebook_cell(window->book, 0);
    g_autofree char *original = ioc_cell_outputs_json(cell);
    g_assert_null(strstr(original, "transient"));
    g_assert_null(strstr(original, "\"old\""));
    for (guint i = 0; i < 3; i++) {
        yyjson_val *output = yyjson_arr_get(ioc_cell_outputs(cell), i);
        g_assert_true(yyjson_equals_str(yyjson_obj_get(output, "output_type"), i == 2 ? "execute_result" : "display_data"));
        yyjson_val *data = yyjson_obj_get(output, "data");
        g_assert_true(yyjson_is_obj(yyjson_obj_get(data, "application/x-test+json")));
        g_assert_true(yyjson_equals_str(yyjson_obj_get(data, "text/html"), "<b>text</b>"));
        g_assert_true(yyjson_is_obj(yyjson_obj_get(yyjson_obj_get(output, "metadata"), "info")));
    }
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    action(window, "win.close");
    WAIT_UNTIL(!gtk_application_get_windows(app));
    window = open_window(path);
    check_three(window);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_autofree char *saved = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
    g_assert_cmpstr(original, ==, saved);
    for (guint i = 0; i < 3; i++) {
        g_autoptr(GBytes) restored = pixels(texture_at(window, 0, i));
        g_assert_true(g_bytes_equal(live, restored));
    }
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void check_ordered(IocWindow *window)
{
    static const int sizes[][2] = { {36, 18}, {22, 30}, {40, 24} };
    static const guint8 rgba[][4] = { {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255} };
    g_assert_cmpuint(window->rows->len, ==, 3);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 0, 0))), ==, "before\n");
    for (guint i = 0; i < 3; i++) {
        WAIT_UNTIL(image_child(window, 0, i + 1));
        GdkTexture *texture = texture_at(window, 0, i + 1);
        g_assert_nonnull(texture);
        g_assert_cmpint(gdk_texture_get_width(texture), ==, sizes[i][0]);
        g_assert_cmpint(gdk_texture_get_height(texture), ==, sizes[i][1]);
        g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(texture);
        gdk_texture_downloader_set_format(download, GDK_MEMORY_R8G8B8A8);
        gsize stride;
        g_autoptr(GBytes) bytes = gdk_texture_downloader_download_bytes(download, &stride);
        g_assert_cmpmem(g_bytes_get_data(bytes, NULL), 4, rgba[i], 4);
    }
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 0, 4))), ==, "[stderr] after\n");
    g_assert_null(output_at(window, 0, 5));
    WAIT_UNTIL(image_child(window, 1, 0));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 1, 0))), ==, "broken image");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 1, 1))), ==, "42");
    g_assert_null(output_at(window, 1, 2));
    g_assert_null(output_at(window, 2, 0));
}

/* Keep the cell's final expression (PID, callback count, etc.) separate
 * from the kernel observations printed in the same execution. */
static const char *probe_result(IocWindow *window, guint index, const char *observations)
{
    GtkWidget *stream = output_at(window, index, 0);
    GtkWidget *result = output_at(window, index, 1);
    g_assert_true(GTK_IS_LABEL(stream));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(stream)), ==, observations);
    g_assert_true(GTK_IS_LABEL(result));
    g_assert_null(output_at(window, index, 2));
    return gtk_label_get_text(GTK_LABEL(result));
}

static void m1_recovery(IocWindow *window)
{
    /* Exercise child loss only after publishing the interchange notebook. */
    run_text(window, 0, "import os; print(repr(x)); os.getpid()");
    wait_idle(window);
    g_autofree char *pid = g_strdup(probe_result(window, 0, "41\n"));
    run_text(window, 0, "os._exit(0)");
    WAIT_UNTIL(window->phase == IOC_OFF && dialog(window));
    g_assert_cmpstr(probe_result(window, 0, "41\n"), ==, pid);
    assert_reaped(pid);
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    gtk_text_buffer_set_text(buffer(window, 0), "import os; print('x' in globals()); os.getpid()", -1);
    action(window, "win.run");
    wait_idle(window);
    g_autofree char *fresh = g_strdup(probe_result(window, 0, "False\n"));
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    assert_reaped(fresh);
}

static void check_mime_priority(IocWindow *window)
{
    static const int sizes[][2] = { {38, 20}, {36, 18}, {7, 5} };
    for (guint i = 0; i < 5; i++)
        WAIT_UNTIL(image_child(window, 0, i));
    for (guint i = 0; i < G_N_ELEMENTS(sizes); i++) {
        GdkTexture *texture = texture_at(window, 0, i);
        g_assert_nonnull(texture);
        GtkWidget *slot = output_at(window, 0, i);
        int scale = i == 0 ? CLAMP(gtk_widget_get_scale_factor(slot), 1, 4) : 1;
        g_assert_cmpint(gdk_texture_get_width(texture), ==, sizes[i][0] * scale);
        g_assert_cmpint(gdk_texture_get_height(texture), ==, sizes[i][1] * scale);
        if (i < 2)
            g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(slot)), ==, sizes[i][0] / 2);
    }
    g_assert_nonnull(texture_at(window, 0, 3));
    g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(image_child(window, 0, 3))), ==, "x^2");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 4))), ==, "<literal>");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 0, 5))), ==, "42");
    g_assert_null(output_at(window, 0, 6));
}

static void m2_malformed(IocWindow *window)
{
    /* Invalid wire values belong in a disposable probe, not the nbformat fixture. */
    run_text(window, 0, "display({'image/png': 42, 'text/plain': 'fallback'}, raw=True)\n6 * 7");
    wait_idle(window);
    WAIT_UNTIL(image_child(window, 0, 0));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 0))), ==, "fallback");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(output_at(window, 0, 1))), ==, "42");
    g_autofree char *json = ioc_cell_outputs_json(ioc_notebook_cell(window->book, 0));
    g_assert_nonnull(strstr(json, "\"image/png\":42"));
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
}

static void m1_baseline(void)
{
    const char *dir = g_getenv("M1_DIR");
    const char *mode = g_getenv("M1_MODE");
    const char *names[] = { "mixed.ipynb", "opaque-output.ipynb", "three-results.ipynb", "ordered.ipynb" };
    gboolean m2 = !g_strcmp0(g_getenv("M1_SUITE"), "m2");
    gboolean copy = m2 && g_str_equal(mode, "copy");
    g_assert_true(g_path_is_absolute(dir));
    g_assert_cmpstr(mode, ==, kernel ? "live" : copy ? "copy" : "edit");
    if (kernel)
        g_assert_cmpstr(kernel, ==, "python3");
    g_autofree char *out = g_build_filename(dir, "out", NULL);
    g_assert_cmpint(g_mkdir(out, 0700), ==, 0);
    for (guint i = 0; i < (m2 ? 1 : G_N_ELEMENTS(names)); i++) {
        const char *name = m2 ? "mime-priority.ipynb" : names[i];
        gboolean ordered = g_str_equal(name, "ordered.ipynb");
        if (kernel && !ordered && !m2)
            continue;
        g_test_message("%s %s", mode, name);
        g_autofree char *path = g_build_filename(dir, name, NULL);
        g_autofree char *dest = g_build_filename(out, name, NULL);
        IocWindow *window = open_window(path);
        g_assert_null(dialog(window));
        g_assert_cmpint(window->phase, ==, IOC_OFF);
        g_assert_false(ioc_notebook_is_dirty(window->book));
        guint index = g_str_equal(name, "mixed.ipynb") ? 1 : 0;
        ioc_editor_focus(window, index);
        GtkTextBuffer *source = buffer(window, index);
        if (kernel) {
            g_assert_cmpstr(ioc_notebook_kernel(window->book), ==, kernel);
            WAIT_UNTIL(enabled(window, "run-all"));
            action(window, "win.run-all");
            g_assert_true(ioc_execution_pending(window, g_ptr_array_index(window->rows, 0)));
            if (ordered) {
                action(window, "win.move-down");
                g_assert_true(buffer(window, 1) == source);
            }
            wait_idle(window);
            if (ordered)
                action(window, "win.move-up");
            g_assert_true(buffer(window, 0) == source);
        }
        if (m2)
            check_mime_priority(window);
        else if (ordered)
            check_ordered(window);
        else if (g_str_equal(name, "three-results.ipynb"))
            check_three(window);
        else if (g_str_equal(name, "opaque-output.ipynb"))
            g_assert_cmpstr(preview(window, 0), ==, "before\nfallback\n[stderr] after");
        else
            g_assert_cmpstr(preview(window, 1), ==, "one\ntwo\n[stderr] warning\n42\nline 1\nline 2");
        if (!kernel && !copy) {
            GtkTextIter end;
            gtk_text_buffer_get_end_iter(source, &end);
            gtk_text_buffer_insert(source, &end, m2 ? " # M2" : " # M1", -1);
        }
        g_assert_cmpint(ioc_notebook_is_dirty(window->book), ==, !copy);
        ioc_window_save(window, dest);
        WAIT_UNTIL(!window->busy);
        g_assert_null(dialog(window));
        g_assert_false(ioc_notebook_is_dirty(window->book));
        if (ordered || g_str_equal(name, "three-results.ipynb")) {
            gpointer images[3];
            for (guint j = 0; j < 3; j++) {
                images[j] = texture_at(window, 0, j + (ordered ? 1 : 0));
                g_assert_nonnull(images[j]);
                g_object_add_weak_pointer(images[j], &images[j]);
            }
            gpointer pending = NULL;
            if (!ordered) {
                /* Replace the decoded pictures, then clear before any new
                 * decoder callback can run on the main context. */
                ioc_results_show(g_ptr_array_index(window->rows, 0), ioc_notebook_cell(window->book, 0), NULL);
                pending = output_at(window, 0, 0);
                g_assert_true(ADW_IS_CLAMP(pending));
                g_assert_null(image_child(window, 0, 0));
                g_object_add_weak_pointer(pending, &pending);
            }
            action(window, "win.clear");
            WAIT_UNTIL(!pending && !images[0] && !images[1] && !images[2]);
            g_assert_null(output_at(window, 0, 0));
        }
        if (kernel && m2)
            m2_malformed(window);
        else if (kernel)
            m1_recovery(window);
        g_assert_cmpint(window->phase, ==, IOC_OFF);
        g_assert_null(dialog(window));
        gtk_window_destroy(GTK_WINDOW(window));
    }
}

typedef struct {
    GtkPicture *picture;
    GtkButton *button;
    GtkRange *slider;
    GtkLabel *counter;
} AnimationControls;

static AnimationControls animation_controls(IocWindow *window, guint position)
{
    GtkWidget *box = image_child(window, 0, position);
    g_assert_true(GTK_IS_BOX(box));
    GtkWidget *image = gtk_widget_get_first_child(box);
    GtkWidget *row = gtk_widget_get_next_sibling(image);
    GtkWidget *button = gtk_widget_get_first_child(row);
    GtkWidget *scale = gtk_widget_get_next_sibling(button);
    WAIT_UNTIL(gtk_widget_get_mapped(image) && gtk_widget_get_width(scale) > 32);
    return (AnimationControls){ GTK_PICTURE(adw_clamp_get_child(ADW_CLAMP(image))), GTK_BUTTON(button),
                                GTK_RANGE(scale), GTK_LABEL(gtk_widget_get_next_sibling(scale)) };
}

static void saved_animation(void)
{
    IocWindow *window = open_window("tests/fixtures/animation.ipynb");
    WAIT_UNTIL(image_child(window, 0, 0));
    AnimationControls ui = animation_controls(window, 0);
    g_assert_cmpstr(gtk_label_get_text(ui.counter), ==, "1 / 32");
    g_assert_cmpstr(gtk_button_get_label(ui.button), ==, "Play");
    gpointer first = gtk_picture_get_paintable(ui.picture);
    g_object_add_weak_pointer(first, &first);
    gtk_range_set_value(ui.slider, 17);
    g_assert_cmpstr(gtk_label_get_text(ui.counter), ==, "17 / 32");
    g_assert_true(gtk_picture_get_paintable(ui.picture) != first);
    g_autoptr(GtkEventController) scroll = controller_of(GTK_WIDGET(ui.slider), GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    gboolean handled = FALSE;
    g_signal_emit_by_name(scroll, "scroll", 0., -1., &handled);
    g_assert_true(handled);
    g_assert_cmpstr(gtk_label_get_text(ui.counter), ==, "18 / 32");
    g_signal_emit_by_name(scroll, "scroll", 0., 1., &handled);
    g_assert_cmpstr(gtk_label_get_text(ui.counter), ==, "17 / 32");
    g_signal_emit_by_name(ui.button, "clicked");
    WAIT_UNTIL(gtk_range_get_value(ui.slider) > 17);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    /* Replace an active timeline, then clear the replacement before it loads. */
    ioc_results_show(g_ptr_array_index(window->rows, 0), ioc_notebook_cell(window->book, 0), NULL);
    g_autoptr(GtkWidget) pending = g_object_ref(output_at(window, 0, 0));
    action(window, "win.clear");
    WAIT_UNTIL(!first);
    g_assert_null(adw_clamp_get_child(ADW_CLAMP(pending)));
    g_assert_null(output_at(window, 0, 0));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GdkTexture *check_frame(AnimationControls ui, guint number, gboolean playing)
{
    g_assert_cmpstr(gtk_button_get_label(ui.button), ==, playing ? "Pause" : "Play");
    g_assert_cmpfloat(gtk_range_get_value(ui.slider), ==, number);
    g_autofree char *position = g_strdup_printf("%u / 3", number);
    g_assert_cmpstr(gtk_label_get_text(ui.counter), ==, position);
    GdkTexture *texture = GDK_TEXTURE(gtk_picture_get_paintable(ui.picture));
    g_assert_cmpint(gdk_texture_get_width(texture), ==, 32);
    g_assert_cmpint(gdk_texture_get_height(texture), ==, 16);
    g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(download, GDK_MEMORY_R8G8B8A8);
    gsize stride;
    g_autoptr(GBytes) pixels = gdk_texture_downloader_download_bytes(download, &stride);
    const guint8 *rgba = g_bytes_get_data(pixels, NULL);
    guint8 expected[] = { 0, 0, 0, 255 };
    expected[number - 1] = 255;
    for (guint y = 0; y < 16; y++)
        for (guint x = 0; x < 32; x++)
            g_assert_cmpmem(rgba + stride * y + x * 4, 4, expected, 4);
    return texture;
}

static void m25_animation(void)
{
    IocWindow *window = open_window(g_getenv("M25_NOTEBOOK"));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    if (kernel) {
        g_assert_cmpstr(kernel, ==, "python3");
        run_probe_notebook(window);
    }
    const char *fallbacks[] = { "unsafe fallback", "limit fallback", "depth fallback", "bad fallback", "budget fallback" };
    for (guint i = 0; i < 4 + G_N_ELEMENTS(fallbacks); i++)
        WAIT_UNTIL(image_child(window, 0, i));
    g_assert_nonnull(texture_at(window, 0, 3));
    for (guint i = 0; i < G_N_ELEMENTS(fallbacks); i++)
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(image_child(window, 0, 4 + i))), ==, fallbacks[i]);
    g_assert_cmpstr(preview(window, 0), ==, "42");
    gpointer textures[3][3];
    for (guint i = 0; i < 3; i++) {
        AnimationControls ui = animation_controls(window, i);
        GtkAdjustment *adjustment = gtk_range_get_adjustment(ui.slider);
        g_assert_cmpfloat(gtk_adjustment_get_lower(adjustment), ==, 1);
        g_assert_cmpfloat(gtk_adjustment_get_upper(adjustment), ==, 3);
        g_assert_cmpfloat(gtk_adjustment_get_step_increment(adjustment), ==, 1);
        g_assert_cmpint(gtk_range_get_round_digits(ui.slider), ==, 0);
        textures[i][0] = check_frame(ui, 1, FALSE);
        gint64 start = g_get_monotonic_time();
        g_signal_emit_by_name(ui.button, "clicked");
        check_frame(ui, 1, TRUE);
        WAIT_UNTIL(gtk_range_get_value(ui.slider) == 2);
        g_assert_cmpint(g_get_monotonic_time() - start, >=, 110000);
        textures[i][1] = check_frame(ui, 2, TRUE);
        g_signal_emit_by_name(ui.button, "clicked");
        check_frame(ui, 2, FALSE);
        start = g_get_monotonic_time();
        g_signal_emit_by_name(ui.button, "clicked");
        WAIT_UNTIL(gtk_range_get_value(ui.slider) == 3);
        g_assert_cmpint(g_get_monotonic_time() - start, >=, 230000);
        textures[i][2] = check_frame(ui, 3, FALSE);
        g_signal_emit_by_name(ui.button, "clicked");
        check_frame(ui, 1, TRUE);
        gtk_range_set_value(ui.slider, 2);
        check_frame(ui, 2, FALSE);
        for (guint j = 0; j < 3; j++)
            g_object_add_weak_pointer(textures[i][j], &textures[i][j]);
    }
    g_assert_cmpint(ioc_notebook_is_dirty(window->book), ==, kernel != NULL);
    ioc_window_save(window, g_getenv("M25_SAVE"));
    WAIT_UNTIL(!window->busy);
    g_assert_null(dialog(window));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    for (guint i = 0; i < 3; i++)
        check_frame(animation_controls(window, i), 2, FALSE);

    AnimationControls ui = animation_controls(window, 0);
    g_autoptr(GtkWidget) slot = g_object_ref(output_at(window, 0, 0));
    g_signal_emit_by_name(ui.button, "clicked");
    gtk_widget_set_visible(slot, FALSE);
    check_frame(ui, 2, FALSE);
    gtk_widget_set_visible(slot, TRUE);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(ui.picture)));
    g_signal_emit_by_name(ui.button, "clicked");
    check_frame(ui, 2, TRUE);
    action(window, "win.clear");
    g_assert_null(adw_clamp_get_child(ADW_CLAMP(slot)));
    for (guint i = 0; i < 3; i++)
        for (guint j = 0; j < 3; j++)
            WAIT_UNTIL(!textures[i][j]);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void python_failure(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "6 * 7", -1);
    action(window, "win.run");
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(window->book, 0)), ==, 0);
    g_assert_true(enabled(window, "delete"));
    action(window, "win.run");
    wait_idle(window);
    run_text(window, 0, "import os; os._exit(0)");
    WAIT_UNTIL(window->phase == IOC_OFF && dialog(window));
    g_assert_cmpstr(preview(window, 0), ==, "42");
    respond(window, "close");
    WAIT_UNTIL(!dialog(window));
    g_assert_true(enabled(window, "start"));
    action(window, "win.start");
    wait_idle(window);
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
}

typedef struct {
    gint64 last, longest;
    guint samples;
} Pulse;

static gboolean tick(gpointer data)
{
    Pulse *pulse = data;
    gint64 now = g_get_monotonic_time();
    pulse->longest = MAX(pulse->longest, now - pulse->last);
    pulse->last = now;
    pulse->samples++;
    return G_SOURCE_CONTINUE;
}

static void memory(const char *stage)
{
    g_autofree char *text = NULL;
    g_assert_true(g_file_get_contents("/proc/self/smaps_rollup", &text, NULL, NULL));
    const char *pss = strstr(text, "\nPss:"), *rss = strstr(text, "\nRss:");
    g_assert_nonnull(pss);
    g_assert_nonnull(rss);
    g_test_message("%s PSS/RSS %.1f/%.1f MiB", stage,
                   g_ascii_strtoull(pss + 5, NULL, 10) / 1024., g_ascii_strtoull(rss + 5, NULL, 10) / 1024.);
}

static void settle(const char *stage)
{
    gint64 until = g_get_monotonic_time() + 500 * G_TIME_SPAN_MILLISECOND;
    WAIT_UNTIL(g_get_monotonic_time() >= until);
    memory(stage);
}

static guint surviving(GWeakRef *refs, guint n)
{
    guint count = 0;
    for (guint i = 0; i < n; i++) {
        g_autoptr(GObject) object = g_weak_ref_get(&refs[i]);
        count += object != NULL;
        g_weak_ref_clear(&refs[i]);
    }
    return count;
}

/* Re-run one cell without clearing it. Each execution replaces the same
 * display ID before idle; only the last revision may survive in the document. */
static void replacement_probe(void)
{
    IocWindow *window = with_kernel();
    action(window, "win.start");
    wait_idle(window);
    run_text(window, 0, "import os, math\nfrom IPython.display import display, update_display\n"
             "axis = list(range(65))\n"
             "heights = [[math.sin(x*y/256) for x in axis] for y in axis]\n"
             "surfaces = [heights, [[-z for z in row] for row in heights], [heights[1]]*65]\n"
             "def show(n):\n"
             "    display({'text/plain':'pending'}, raw=True, display_id='plot')\n"
             "    for i, k in enumerate([2, 1-n%2, n%2]):\n"
             "        trace = dict(type='surface', x=axis, y=axis, z=surfaces[k])\n"
             "        update_display({'" IOC_MESH_MIME "':{'data':[trace]}, 'text/plain':f'{n}:{i}'}, "
             "raw=True, display_id='plot')\n"
             "os.getpid()");
    wait_idle(window);
    g_autofree char *pid = g_strdup(preview(window, 0));
    g_assert_cmpint(atoi(pid), >, 1);
    settle("before replacements");
    GWeakRef refs[50];
    g_autoptr(GBytes) even = NULL, odd = NULL;
    gint64 total = 0;
    for (guint i = 0; i < G_N_ELEMENTS(refs); i++) {
        g_autofree char *code = g_strdup_printf("show(%u)", i);
        gint64 start = g_get_monotonic_time();
        run_text(window, 0, code);
        wait_idle(window);
        WAIT_UNTIL(area_at(window, 0, 0));
        GtkWidget *area = area_at(window, 0, 0);
        g_autoptr(GBytes) pixels = mesh_pixels(area, 480);
        total += g_get_monotonic_time() - start;
        if (i == 0)
            even = g_bytes_ref(pixels);
        else if (i == 1) {
            odd = g_bytes_ref(pixels);
            g_assert_false(g_bytes_equal(even, odd));
        } else {
            g_assert_true(g_bytes_equal(i % 2 ? odd : even, pixels));
        }
        g_weak_ref_init(&refs[i], area);
        IocCell *cell = ioc_notebook_cell(window->book, 0);
        g_assert_cmpuint(ioc_cell_output_count(cell), ==, 1);
        yyjson_val *out = yyjson_arr_get_first(ioc_cell_outputs(cell));
        yyjson_val *data = yyjson_obj_get(out, "data");
        g_autofree char *last = g_strdup_printf("%u:2", i);
        g_assert_true(yyjson_equals_str(yyjson_obj_get(data, "text/plain"), last));
        g_assert_true(yyjson_is_obj(yyjson_obj_get(data, IOC_MESH_MIME)));
        if ((i + 1) % 10 == 0) {
            g_test_message("%u executions, last 10 mean to snapshot %.2f ms", i + 1, total / 10000.);
            total = 0;
            settle("replaced");
        }
    }
    action(window, "win.clear");
    settle("cleared");
    g_assert_cmpuint(surviving(refs, G_N_ELEMENTS(refs)), ==, 0);
    g_assert_null(output_at(window, 0, 0));
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    assert_reaped(pid);
    gtk_window_destroy(GTK_WINDOW(window));
    settle("closed");
}

/* Keep GTK running between samples: exiting the process would hide retention. */
static void load_probe(void)
{
    const char *dir = g_getenv("IOC_LOAD_FIXTURES");
    gboolean editors_only = g_strcmp0(g_getenv("GTK_IM_MODULE"), "ibus") == 0;
    guint retained = 0;
    const guint repeats = 3;
    for (guint cycle = 0; cycle < (editors_only ? repeats : 2 * repeats + 1); cycle++) {
        gboolean images = cycle >= repeats;
        gboolean direct_close = cycle == 2 * repeats;
        guint n = editors_only ? 100 : images ? 40 : 500;
        const char *name = editors_only ? "code100.ipynb" : images ? "png40.ipynb" : "code500.ipynb";
        g_autofree char *path = g_build_filename(dir, name, NULL);
        g_autoptr(GFile) file = g_file_new_for_path(path);
        Pulse pulse = { .last = g_get_monotonic_time() };
        gint64 start = pulse.last;
        guint timer = g_timeout_add(16, tick, &pulse);
        IocWindow *window = ioc_window_new(app, file);
        WAIT_UNTIL(!window->busy);
        gint64 first = g_get_monotonic_time();
        g_assert_null(dialog(window));
        WAIT_UNTIL(!window->build_source);
        gint64 rows = g_get_monotonic_time();
        g_assert_cmpuint(window->rows->len, ==, n);
        if (images) {
            for (guint i = 0; i < n; i++) {
                WAIT_UNTIL(image_child(window, i, 0));
                GdkTexture *texture = texture_at(window, i, 0);
                g_assert_nonnull(texture);
                g_assert_cmpint(gdk_texture_get_width(texture), ==, 1024);
                g_assert_cmpint(gdk_texture_get_height(texture), ==, 768);
            }
        }
        gint64 ready = g_get_monotonic_time();
        g_source_remove(timer);
        g_test_message("%s first/rows/ready %.1f/%.1f/%.1f ms, %u ticks, max gap %.1f ms", name,
                       (first - start) / 1000., (rows - start) / 1000., (ready - start) / 1000.,
                       pulse.samples, MAX(pulse.longest, ready - pulse.last) / 1000.);
        g_assert_cmpint(window->phase, ==, IOC_OFF);
        g_autofree GWeakRef *views = g_new0(GWeakRef, n), *buffers = g_new0(GWeakRef, n);
        g_autofree GWeakRef *slots = g_new0(GWeakRef, n), *textures = g_new0(GWeakRef, n);
        for (guint i = 0; i < n; i++) {
            g_weak_ref_init(&views[i], ioc_editor_input(window, i));
            g_weak_ref_init(&buffers[i], buffer(window, i));
            if (images) {
                g_weak_ref_init(&slots[i], output_at(window, i, 0));
                g_weak_ref_init(&textures[i], texture_at(window, i, 0));
            }
        }
        settle("loaded");
        if (!images) {
            ioc_editor_reset(window, ioc_notebook_new());
            settle("replace");
        } else {
            if (direct_close) {
                gtk_window_close(GTK_WINDOW(window));
                WAIT_UNTIL(!gtk_application_get_windows(app));
                settle("direct close");
            } else {
                action(window, "win.clear-all");
                respond(window, "clear");
                WAIT_UNTIL(!dialog(window));
                settle("clear");
            }
            g_assert_cmpuint(surviving(slots, n), ==, 0);
            g_assert_cmpuint(surviving(textures, n), ==, 0);
            if (!direct_close) {
                gtk_window_destroy(GTK_WINDOW(window));
                settle("close after clear");
            }
        }
        guint v = surviving(views, n), b = surviving(buffers, n);
        g_test_message("retained views/buffers: %u/%u of %u each", v, b, n);
        retained += v + b;
        if (!images)
            gtk_window_destroy(GTK_WINDOW(window));
    }
    g_assert_cmpuint(retained, ==, 0);
}

static void python_responsiveness(void)
{
    IocWindow *window = with_kernel();
    action(window, "win.start");
    wait_idle(window);
    for (guint i = 0; i < 2; i++) {
        if (!i) {
            run_text(window, 0, "import time; print('start', flush=True); time.sleep(3)");
            WAIT_UNTIL(strstr(preview(window, 0), "start"));
        }
        Pulse pulse = { .last = g_get_monotonic_time() };
        gint64 start = pulse.last;
        guint timer = g_timeout_add(16, tick, &pulse);
        if (i)
            run_text(window, 0, "for _ in range(1000): print('x'*99, flush=True)");
        wait_idle(window);
        gint64 end = g_get_monotonic_time();
        g_source_remove(timer);
        g_test_message("%s: %.1f ms, %u ticks, max gap %.1f ms", i ? "stdout" : "sleep",
                       (end - start) / 1000., pulse.samples, MAX(pulse.longest, end - pulse.last) / 1000.);
        if (i) {
            yyjson_val *outputs = ioc_cell_outputs(ioc_notebook_cell(window->book, 0));
            g_assert_cmpuint(yyjson_arr_size(outputs), ==, 1);
            yyjson_val *stream = yyjson_arr_get_first(outputs);
            g_assert_true(yyjson_equals_str(yyjson_obj_get(stream, "name"), "stdout"));
            g_assert_cmpuint(yyjson_get_len(yyjson_obj_get(stream, "text")), ==, 100000);
            GtkWidget *scroll = output_at(window, 0, 0);
            g_assert_true(GTK_IS_SCROLLED_WINDOW(scroll));
            GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
            g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(view)));
            GtkTextBuffer *log = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
            g_assert_cmpint(gtk_text_buffer_get_char_count(log), >, 32000);
            g_assert_cmpint(gtk_text_buffer_get_char_count(log), <, 100000);
        } else {
            g_assert_cmpuint(pulse.samples, >, 0);
        }
    }
    action(window, "win.close");
    respond(window, "discard");
    WAIT_UNTIL(!gtk_application_get_windows(app));
}

/* Widget callbacks have their own queue and busy/idle pairs, independent of
 * cell execution. The image and mesh decoders can outlive both. */
static void wait_widgets(IocWindow *window)
{
    WAIT_FOR(window->phase == IOC_IDLE && !ioc_widgets_pending(window->widgets), 25);
    g_assert_null(dialog(window));
}

static void m7_finished(IocWindow *window, guint index, guint64 expected)
{
    wait_idle(window);
    wait_widgets(window);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(ioc_notebook_cell(window->book, index), &count));
    g_assert_cmpuint(count, ==, expected);
}

static void m7_run_all(IocWindow *window, guint last, guint64 expected)
{
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    WAIT_UNTIL(enabled(window, "kernel"));
    if (g_strcmp0(ioc_notebook_kernel(window->book), kernel) != 0)
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.kernel", "s", kernel));
    g_assert_cmpstr(ioc_notebook_kernel(window->book), ==, kernel);
    g_assert_true(enabled(window, "run-all"));
    action(window, "win.run-all");
    m7_finished(window, last, expected);
}

static void m7_stop(IocWindow *window)
{
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_null(dialog(window));
    g_assert_false(ioc_widgets_pending(window->widgets));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void m7_run(IocWindow *window, guint index, guint64 expected)
{
    ioc_editor_focus(window, index);
    g_assert_true(enabled(window, "run"));
    action(window, "win.run");
    m7_finished(window, index, expected);
}

static void check_unchanged(IocWindow *window, const char *before)
{
    /* Includes the execution counts and original, possibly large, MIME alternatives. */
    g_autofree char *after = ioc_notebook_serialize(window->book, NULL);
    g_assert_nonnull(before);
    g_assert_nonnull(after);
    g_assert_true(g_str_equal(before, after));
}

static yyjson_val *check_widget_view(IocWindow *window, guint index, guint position, const char *kind)
{
    IocCell *cell = ioc_notebook_cell(window->book, index);
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, position + 1);
    g_assert_nonnull(output_at(window, index, position));
    g_assert_null(output_at(window, index, position + 1));
    yyjson_val *record = yyjson_arr_get(ioc_cell_outputs(cell), position);
    g_assert_true(yyjson_equals_str(yyjson_obj_get(record, "output_type"), kind));
    yyjson_val *data = yyjson_obj_get(record, "data");
    yyjson_val *view = yyjson_obj_get(data, "application/vnd.jupyter.widget-view+json");
    g_assert_true(yyjson_is_str(yyjson_obj_get(view, "model_id")));
    return data;
}

/* Search only the card's results, not its editor or toolbar. Match labels
 * literally and boxes by CSS class, independent of VBox/HBox nesting. */
static GtkWidget *widget_part(GtkWidget *root, GType type, const char *name)
{
    if (!root)
        return NULL;
    if (G_TYPE_CHECK_INSTANCE_TYPE(root, type) &&
        (!name || (GTK_IS_LABEL(root) ? g_str_equal(gtk_label_get_text(GTK_LABEL(root)), name)
                                     : gtk_widget_has_css_class(root, name))))
        return root;
    for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *part = widget_part(w, type, name);
        if (part)
            return part;
    }
    return NULL;
}

static GtkWidget *widget_input(IocWindow *window, guint index, const char *name)
{
    GtkWidget *label = widget_part(output_box(window, index), GTK_TYPE_LABEL, name);
    return label ? gtk_widget_get_next_sibling(label) : NULL;
}

static GtkRange *widget_scale(IocWindow *window, guint index, const char *name, double value)
{
    GtkWidget *scale = widget_input(window, index, name);
    g_assert_true(GTK_IS_SCALE(scale));
    g_assert_true(gtk_widget_is_sensitive(scale));
    g_assert_cmpfloat_with_epsilon(gtk_range_get_value(GTK_RANGE(scale)), value, 1e-8);
    return GTK_RANGE(scale);
}

static void slide(IocWindow *window, guint index, const char *name, double from, double to)
{
    gtk_range_set_value(widget_scale(window, index, name, from), to);
    wait_widgets(window);
    widget_scale(window, index, name, to);
}

static void widget_click(IocWindow *window, guint index, const char *name)
{
    GtkWidget *button = find_button(output_box(window, index), name);
    g_assert_nonnull(button);
    g_assert_true(gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

static GtkWidget *widget_output(IocWindow *window, guint index)
{
    GtkWidget *box = widget_part(output_box(window, index), GTK_TYPE_BOX, "widget-output");
    g_assert_nonnull(box);
    return box;
}

static GtkWidget *widget_result(IocWindow *window, guint index)
{
    GtkWidget *result = gtk_widget_get_first_child(widget_output(window, index));
    g_assert_nonnull(result);
    g_assert_null(gtk_widget_get_next_sibling(result));
    return result;
}

static GBytes *widget_pixels(IocWindow *window, guint index, const char *alt)
{
    GtkWidget *picture;
    WAIT_UNTIL(!ioc_result_pending(widget_result(window, index)) &&
               (picture = widget_part(widget_result(window, index), GTK_TYPE_PICTURE, NULL)));
    if (alt)
        g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(picture)), ==, alt);
    GdkPaintable *paintable = gtk_picture_get_paintable(GTK_PICTURE(picture));
    g_assert_true(GDK_IS_TEXTURE(paintable));
    return pixels(GDK_TEXTURE(paintable));
}

static const char *widget_text(IocWindow *window, guint index)
{
    GtkWidget *result = widget_result(window, index);
    g_assert_true(GTK_IS_LABEL(result));
    return gtk_label_get_text(GTK_LABEL(result));
}

static void commit_number(IocWindow *window, guint index, const char *name, const char *text)
{
    GtkWidget *spin = widget_input(window, index, name);
    g_assert_true(GTK_IS_SPIN_BUTTON(spin));
    g_assert_true(gtk_widget_is_sensitive(spin));
    gtk_editable_set_text(GTK_EDITABLE(spin), text);
    g_assert_false(ioc_widgets_pending(window->widgets));
    gtk_spin_button_update(GTK_SPIN_BUTTON(spin));
    wait_widgets(window);
}

static GdkTexture *panel_texture(GtkWidget *slot, const char *alt)
{
    g_assert_nonnull(slot);
    g_assert_false(ioc_result_pending(slot));
    GtkWidget *picture = widget_part(slot, GTK_TYPE_PICTURE, NULL);
    g_assert_nonnull(picture);
    if (alt)
        g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(picture)), ==, alt);
    GdkPaintable *paintable = gtk_picture_get_paintable(GTK_PICTURE(picture));
    g_assert_true(GDK_IS_TEXTURE(paintable));
    return GDK_TEXTURE(paintable);
}

/* Called after every main-context turn, not only once the kernel is idle. */
static GdkTexture *square_panel(GtkWidget *box, gboolean *changed)
{
    GtkWidget *label = gtk_widget_get_first_child(box);
    g_assert_true(GTK_IS_LABEL(label));
    const char *text = gtk_label_get_text(GTK_LABEL(label));
    if (g_str_equal(text, "n = 5"))
        *changed = TRUE;
    g_assert_cmpstr(text, ==, *changed ? "n = 5" : "n = 2");
    GtkWidget *math = gtk_widget_get_next_sibling(label);
    panel_texture(math, *changed ? "$$5^2 = 25$$" : "$$2^2 = 4$$");
    GtkWidget *plot = gtk_widget_get_next_sibling(math);
    g_assert_true(plot == gtk_widget_get_last_child(box));
    return panel_texture(plot, *changed ? "25 dots" : "4 dots");
}

enum {
    M10_SETUP = 1, M10_PANEL = 3, M10_AUTO = 5, M10_MANUAL, M10_SELECTION = 8, M10_CAPTURE,
    M10_LINKS = 11, M10_STATISTICS = 13, M10_PALETTE, M10_PROBE
};

static IocWindow *m10_setup(void)
{
    IocWindow *window = open_window("tests/fixtures/m10a-python.ipynb");
    WAIT_UNTIL(enabled(window, "kernel"));
    if (g_strcmp0(ioc_notebook_kernel(window->book), kernel))
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), "win.kernel", "s", kernel));
    m7_run(window, M10_SETUP, 1);
    return window;
}

/* Keep explicit kernel checks separate from the fixture and from snapshots
 * taken across GTK edits. Only these executions should advance the count. */
static const char *m10_read(IocWindow *window, guint64 count, const char *code)
{
    if (ioc_notebook_count(window->book) == M10_PROBE) {
        ioc_editor_focus(window, M10_PALETTE);
        add_code(window, "");
    }
    run_text(window, M10_PROBE, code);
    m7_finished(window, M10_PROBE, count);
    g_assert_null(output_at(window, M10_PROBE, 1));
    return preview(window, M10_PROBE);
}

static void m10_probe(IocWindow *window, guint64 count, const char *code, const char *expected)
{
    g_assert_cmpstr(m10_read(window, count, code), ==, expected);
    if (!*expected)
        g_assert_null(output_at(window, M10_PROBE, 0));
}

static void m10_python_panel(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_PANEL, 2);
    check_widget_view(window, M10_PANEL, 0, "display_data");
    GtkWidget *box = widget_output(window, M10_PANEL);
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    gboolean changed = FALSE;
    g_autoptr(GBytes) four = pixels(square_panel(box, &changed));
    g_assert_false(changed);
    gtk_range_set_value(widget_scale(window, M10_PANEL, "n", 2), 5);
    WAIT_UNTIL(square_panel(box, &changed) && changed && !ioc_widgets_pending(window->widgets));
    g_autoptr(GBytes) more = pixels(square_panel(box, &changed));
    g_assert_false(g_bytes_equal(four, more));
    check_unchanged(window, before);
    m7_stop(window);
}

static gboolean color_pair(GtkWidget *box, GdkTexture *red)
{
    GtkWidget *label = gtk_widget_get_first_child(box);
    const char *text = gtk_label_get_text(GTK_LABEL(label));
    gboolean blue = g_str_equal(text, "blue");
    g_assert_cmpstr(text, ==, blue ? "blue" : "red");
    GtkWidget *slot = gtk_widget_get_next_sibling(label);
    g_assert_true(slot == gtk_widget_get_last_child(box));
    g_assert_cmpint(panel_texture(slot, text) != red, ==, blue);
    return blue;
}

static void m10_python_pair(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "def item(label, **data):\n"
        "    return dict(output_type='display_data', data={'text/plain':label, **data}, metadata={})\n"
        "def pair(color, png): return item(color), item(color, **{'image/png':png})\n"
        "red = pair('red', 'iVBORw0KGgoAAAANSUhEUgAAACAAAAAQCAIAAAD4YuoOAAAAJUlEQVR4nGP8z0BbwERj8xlG"
        "LSAIRoOIIBgNIoJgNIgIgqEfRABwWwEf8KXAjQAAAABJRU5ErkJggg==')\n"
        "blue = pair('blue', 'iVBORw0KGgoAAAANSUhEUgAAACAAAAAQCAIAAAD4YuoOAAAAJ0lEQVR4nGNkYPjPQEvARFPT"
        "GUYtIAKMxgFBMBpEBMFoEBEEQz+IAG5dAR+9S/PUAAAAAElFTkSuQmCC')\n"
        "out = w.Output(outputs=red)\n"
        "updates = iter([blue, (item('partial'), dict(output_type='display_data',data=3)),\n"
        "                (item('same image'), blue[1]), red, (), (item('back'),)])\n"
        "button = w.Button(description='Replace')\n"
        "def replace(_):\n"
        "    out.outputs = change = next(updates)\n"
        "    if change is red:\n"
        "        with out: print('tail', flush=True)\n"
        "button.on_click(replace)\n"
        "w.VBox([button, out, out])", -1);
    m7_run(window, 0, 1);
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    GtkWidget *a = widget_part(output_box(window, 0), GTK_TYPE_BOX, "widget-output");
    g_assert_nonnull(a);
    GtkWidget *b = gtk_widget_get_next_sibling(a);
    g_assert_nonnull(b);
    g_autoptr(GdkTexture) red_a = g_object_ref(panel_texture(gtk_widget_get_last_child(a), "red"));
    g_autoptr(GdkTexture) red_b = g_object_ref(panel_texture(gtk_widget_get_last_child(b), "red"));
    widget_click(window, 0, "Replace");
    gint64 deadline = g_get_monotonic_time() + 8 * G_TIME_SPAN_SECOND;
    while (ioc_widgets_pending(window->widgets)) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        if (!g_main_context_iteration(NULL, FALSE))
            g_usleep(500);
        g_assert_cmpint(color_pair(a, red_a), ==, color_pair(b, red_b));
    }
    g_autoptr(GdkTexture) blue = g_object_ref(panel_texture(gtk_widget_get_last_child(a), "blue"));
    g_autoptr(GBytes) initial = pixels(red_a), next = pixels(blue);
    g_assert_false(g_bytes_equal(initial, next));
    widget_click(window, 0, "Replace");
    wait_widgets(window);
    g_assert_true(color_pair(a, red_a));
    g_assert_true(color_pair(b, red_b));
    widget_click(window, 0, "Replace");
    wait_widgets(window);
    g_assert_nonnull(widget_part(a, GTK_TYPE_LABEL, "same image"));
    g_assert_true(blue == panel_texture(gtk_widget_get_last_child(a), "blue"));
    widget_click(window, 0, "Replace");
    deadline = g_get_monotonic_time() + 8 * G_TIME_SPAN_SECOND;
    while (ioc_widgets_pending(window->widgets)) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        if (!g_main_context_iteration(NULL, FALSE))
            g_usleep(500);
        GtkWidget *label = gtk_widget_get_first_child(a);
        gboolean old = g_str_equal(gtk_label_get_text(GTK_LABEL(label)), "same image");
        panel_texture(gtk_widget_get_next_sibling(label), old ? "blue" : "red");
    }
    g_assert_nonnull(widget_part(a, GTK_TYPE_LABEL, "red"));
    g_assert_nonnull(widget_part(b, GTK_TYPE_LABEL, "tail\n"));
    widget_click(window, 0, "Replace");
    wait_widgets(window);
    g_assert_null(gtk_widget_get_first_child(a));
    g_assert_null(gtk_widget_get_first_child(b));
    widget_click(window, 0, "Replace");
    wait_widgets(window);
    g_assert_nonnull(widget_part(a, GTK_TYPE_LABEL, "back"));
    g_assert_nonnull(widget_part(b, GTK_TYPE_LABEL, "back"));
    check_unchanged(window, before);
    m7_stop(window);
}

static GtkDropDown *m10_dropdown(GtkWidget *input, guint selected, const char *label)
{
    g_assert_true(GTK_IS_DROP_DOWN(input));
    GtkDropDown *menu = GTK_DROP_DOWN(input);
    g_assert_cmpuint(gtk_drop_down_get_selected(menu), ==, selected);
    GtkStringObject *item = gtk_drop_down_get_selected_item(menu);
    if (label) {
        g_assert_true(GTK_IS_STRING_OBJECT(item));
        g_assert_cmpstr(gtk_string_object_get_string(item), ==, label);
    } else {
        g_assert_null(item);
    }
    return menu;
}

static void m10_choose_second(IocWindow *window, guint index, const char *name, const char *from, const char *to)
{
    GtkDropDown *menu = m10_dropdown(widget_input(window, index, name), 0, from);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(menu)));
    gtk_drop_down_set_selected(menu, 1);
    wait_widgets(window);
    m10_dropdown(widget_input(window, index, name), 1, to);
}

static GtkWidget *m10_entry(IocWindow *window, guint index)
{
    GtkWidget *entry = widget_input(window, index, "label");
    g_assert_true(GTK_IS_ENTRY(entry));
    g_assert_true(gtk_widget_is_sensitive(entry));
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "y");
    return entry;
}

static void m10_python_interact(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_AUTO, 2);
    m7_run(window, M10_MANUAL, 3);
    check_widget_view(window, M10_AUTO, 0, "display_data");
    check_widget_view(window, M10_MANUAL, 0, "display_data");
    m10_probe(window, 4,
        "import warnings\n"
        "from unittest.mock import Mock\n"
        "auto.widget.f = Mock(wraps=auto.widget.f)\n"
        "manual.widget.f = Mock(wraps=manual.widget.f)\n"
        "text = manual.widget.children[0]\n"
        "text.set_state = Mock(wraps=text.set_state)\n"
        "submitted = []\n"
        "with warnings.catch_warnings():\n"
        "    warnings.simplefilter('ignore', DeprecationWarning)\n"
        "    text.on_submit(lambda owner: submitted.append((owner.value, manual.widget.result)))", "");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    g_assert_cmpstr(widget_text(window, M10_AUTO), ==, "'y: 4'");
    m10_choose_second(window, M10_AUTO, "exponent", "Square", "Cube");
    g_assert_cmpstr(widget_text(window, M10_AUTO), ==, "'y: 8'");
    gtk_editable_set_text(GTK_EDITABLE(m10_entry(window, M10_AUTO)), "Δ");
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, M10_AUTO), ==, "'Δ: 8'");

    g_assert_null(gtk_widget_get_first_child(widget_output(window, M10_MANUAL)));
    m10_choose_second(window, M10_MANUAL, "exponent", "2", "3");
    g_assert_null(gtk_widget_get_first_child(widget_output(window, M10_MANUAL)));
    GtkWidget *entry = m10_entry(window, M10_MANUAL);
    g_assert_true(gtk_widget_grab_focus(entry));
    gtk_editable_set_text(GTK_EDITABLE(entry), "π");
    g_assert_false(ioc_widgets_pending(window->widgets));
    g_signal_emit_by_name(entry, "activate");
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, M10_MANUAL), ==, "'π: 8'");
    ioc_editor_focus(window, M10_MANUAL);
    wait_widgets(window);
    check_unchanged(window, before);
    m10_probe(window, 5,
        "print((auto.widget.result, auto.widget.f.call_count), list(manual.widget.f.call_args_list),\n"
        "      list(text.set_state.call_args_list), submitted, sep='\\n')",
        "('Δ: 8', 2)\n[call(label='π', exponent=3)]\n[call({'value': 'π'})]\n[('π', 'π: 8')]\n");

    g_autofree char *committed = ioc_notebook_serialize(window->book, NULL);
    widget_click(window, M10_MANUAL, "Run Interact");
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, M10_MANUAL), ==, "'π: 8'");
    check_unchanged(window, committed);
    m10_probe(window, 6,
        "print(list(manual.widget.f.call_args_list), submitted, sep='\\n')",
        "[call(label='π', exponent=3), call(label='π', exponent=3)]\n[('π', 'π: 8')]\n");
    m7_stop(window);
}

static GtkWidget *m10_choice(IocWindow *window, guint position)
{
    return widget_part(output_at(window, M10_SELECTION, position), GTK_TYPE_DROP_DOWN, NULL);
}

static void m10_shared(IocWindow *window, guint selected, const char *label, guint size,
                       gboolean sensitive, const char *result)
{
    /* Nonempty menus reserve their trailing row for a null index. */
    if (size && selected == GTK_INVALID_LIST_POSITION) {
        selected = size;
        label = "No selection";
    }
    for (guint i = 0; i < 2; i++) {
        GtkDropDown *menu = m10_dropdown(m10_choice(window, i), selected, label);
        GListModel *options = gtk_drop_down_get_model(menu);
        g_assert_cmpuint(options ? g_list_model_get_n_items(options) : 0, ==, size ? size + 1 : 0);
        g_assert_cmpint(gtk_widget_is_sensitive(GTK_WIDGET(menu)), ==, sensitive);
    }
    g_assert_cmpstr(widget_text(window, M10_SELECTION), ==, result);
}

static void m10_python_selection(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_SELECTION, 2);
    check_widget_view(window, M10_SELECTION, 1, "display_data");
    /* Trait observers alone would miss a duplicate send of the current index. */
    m10_probe(window, 3,
        "from unittest.mock import Mock\n"
        "choice.set_state = Mock(wraps=choice.set_state)", "");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    m10_shared(window, 2, "<x> & π", 3, TRUE, "sample 33\n");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(m10_choice(window, 0)), 0);
    wait_widgets(window);
    m10_shared(window, 0, "same", 3, TRUE, "sample 11\n");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(m10_choice(window, 1)), 1);
    wait_widgets(window);
    m10_shared(window, 1, "same", 3, TRUE, "sample 22\n");
    check_unchanged(window, before);

    m10_probe(window, 4, "print(repr(choice.value))\nchoice.disabled = True\nchoice.options = [('only', 44)]", "22\n");
    m10_shared(window, 0, "only", 1, FALSE, "sample 44\n");
    m10_probe(window, 5, "choice.options = [('only', 55)]\nprint(repr(choice.value))", "55\n");
    m10_shared(window, 0, "only", 1, FALSE, "sample 55\n");
    m10_probe(window, 6, "choice.options = ()", "");
    m10_shared(window, GTK_INVALID_LIST_POSITION, NULL, 0, FALSE, "sample None\n");
    m10_probe(window, 7, "choice.options = [('one', 1), ('two', 2)]\nchoice.disabled = False", "");
    m10_shared(window, GTK_INVALID_LIST_POSITION, NULL, 2, TRUE, "sample None\n");

    g_autofree char *refilled = ioc_notebook_serialize(window->book, NULL);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(m10_choice(window, 1)), 1);
    wait_widgets(window);
    m10_shared(window, 1, "two", 2, TRUE, "sample 2\n");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(m10_choice(window, 0)), 2);
    wait_widgets(window);
    m10_shared(window, GTK_INVALID_LIST_POSITION, NULL, 2, TRUE, "sample None\n");
    check_unchanged(window, refilled);
    m10_probe(window, 8,
        "print((choice.value, choice.index), list(choice.set_state.call_args_list))",
        "(None, None) [call({'index': 0}), call({'index': 1}), call({'index': 1}), call({'index': None})]\n");
    m7_stop(window);
}

static void m10_queued_index(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import time, ipywidgets as w\n"
        "from unittest.mock import Mock\n"
        "d = w.Dropdown(description='ID', options=['A','B'])\n"
        "d.set_state = Mock(wraps=d.set_state)\n"
        "b = w.Button(description='Reset')\n"
        "def reset(button):\n"
        "    time.sleep(.12)\n"
        "    if d.options[0] == 'A': d.options = ['C','D']\n"
        "    else: d.send_state('index')\n"
        "b.on_click(reset)\n"
        "w.VBox([b,d])", -1);
    m7_run(window, 0, 1);
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    for (guint i = 0; i < 2; i++) {
        GtkDropDown *menu = m10_dropdown(widget_input(window, 0, "ID"), 0, i ? "C" : "A");
        widget_click(window, 0, "Reset");
        WAIT_UNTIL(ioc_widgets_busy(window->widgets));
        gtk_drop_down_set_selected(menu, 1);
        wait_widgets(window);
        m10_dropdown(widget_input(window, 0, "ID"), 0, "C");
    }
    check_unchanged(window, before);
    add_code(window, "d.value, d.set_state.call_count");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, "('C', 0)");
    m7_stop(window);
}

static void m10_selection_repair(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "from IPython.display import display\n"
        "d = [w.Dropdown(options=['A','B'], index=1) for _ in range(4)]\n"
        "s = w.IntSlider(description='other', value=1)\n"
        "def mismatch(item):\n"
        "    item.comm.send(dict(method='update', state={'_options_labels':['A']}, buffer_paths=[]))\n"
        "for item in d: display(item)\n"
        "display(s)", -1);
    m7_run(window, 0, 1);
    add_code(window, "for item in d[:2]: mismatch(item)");
    m7_run(window, 1, 2);
    for (guint i = 0; i < 2; i++) {
        GtkWidget *menu = widget_part(output_at(window, 0, i), GTK_TYPE_DROP_DOWN, NULL);
        g_assert_nonnull(menu);
        g_assert_false(gtk_widget_is_sensitive(menu));
    }
    run_text(window, 1, "d[0].index = 0");
    m7_finished(window, 1, 3);
    GtkWidget *fixed = widget_part(output_at(window, 0, 0), GTK_TYPE_DROP_DOWN, NULL);
    m10_dropdown(fixed, 0, "A");
    g_assert_true(gtk_widget_is_sensitive(fixed));
    /* Waiting for another producer patch must not keep the send gate busy. */
    slide(window, 0, "other", 1, 4);
    WAIT_UNTIL(!widget_part(output_at(window, 0, 1), GTK_TYPE_DROP_DOWN, NULL));
    g_assert_nonnull(widget_part(output_at(window, 0, 1), GTK_TYPE_LABEL, NULL));
    m10_dropdown(fixed, 0, "A");
    run_text(window, 1, "print(repr(s.value))\nfor item in d[2:]: mismatch(item)\nd[2].close()");
    m7_finished(window, 1, 4);
    g_assert_cmpstr(preview(window, 1), ==, "4\n");
    g_assert_null(output_at(window, 1, 1));
    g_assert_null(widget_part(output_at(window, 0, 2), GTK_TYPE_DROP_DOWN, NULL));
    GtkWidget *waiting = widget_part(output_at(window, 0, 3), GTK_TYPE_DROP_DOWN, NULL);
    g_assert_nonnull(waiting);
    g_assert_false(gtk_widget_is_sensitive(waiting));
    gint64 start = g_get_monotonic_time();
    action(window, "win.restart");
    wait_idle(window);
    WAIT_UNTIL(g_get_monotonic_time() - start >= 1100000);
    g_assert_null(widget_part(output_box(window, 0), GTK_TYPE_DROP_DOWN, NULL));
    run_text(window, 1, "6 * 7");
    m7_finished(window, 1, 1);
    g_assert_cmpstr(preview(window, 1), ==, "42");
    m7_stop(window);
}

static void m10_text_barriers(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "t = w.Text(description='Entry', continuous_update=False)\n"
        "events = []\n"
        "def record(change):\n"
        "    events.append(('value', change.new))\n"
        "    if change.new == 'reject': t.value = 'reset'\n"
        "t.observe(record, names='value')\n"
        "t.on_msg(lambda obj, data, buffers: events.append((data['event'], obj.value)))\n"
        "t", -1);
    m7_run(window, 0, 1);
    GtkWidget *entry = widget_input(window, 0, "Entry");
    g_assert_true(GTK_IS_ENTRY(entry));
    g_assert_true(gtk_widget_grab_focus(entry));
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    const char *values[] = {"π <&> \"\\", "", "reject"};
    for (guint i = 0; i < G_N_ELEMENTS(values); i++) {
        gtk_editable_set_text(GTK_EDITABLE(entry), values[i]);
        g_signal_emit_by_name(entry, "activate");
    }
    wait_widgets(window);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "reset");
    gtk_editable_set_text(GTK_EDITABLE(entry), "blur");
    g_assert_false(ioc_widgets_pending(window->widgets));
    ioc_editor_focus(window, 0);
    wait_widgets(window);
    check_unchanged(window, before);
    const char *expected =
        "[('value', 'π <&> \"\\\\'), ('submit', 'π <&> \"\\\\'), ('value', ''), ('submit', ''), "
        "('value', 'reject'), ('value', 'reset'), ('value', 'blur')] 'blur'\n";
    add_code(window,
        "print(events, repr(t.value))\n"
        "t.comm.send(dict(method='update', state={'padding':'x'*63000}, buffer_paths=[]))");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, expected);
    g_assert_null(output_at(window, 1, 1));
    /* A valid text literal that would exceed the merged model budget must
     * not submit the previous value instead. */
    g_autofree char *large = g_strnfill(3600, 'x');
    gtk_editable_set_text(GTK_EDITABLE(entry), large);
    g_signal_emit_by_name(entry, "activate");
    wait_widgets(window);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "blur");
    run_text(window, 1, "print(events, repr(t.value))");
    m7_finished(window, 1, 3);
    g_assert_cmpstr(preview(window, 1), ==, expected);
    g_assert_null(output_at(window, 1, 1));
    m7_stop(window);
}

static GtkCheckButton *m10_fit(IocWindow *window, guint index, guint selected)
{
    GtkWidget *group = widget_input(window, index, "Fit");
    g_assert_true(GTK_IS_BOX(group));
    g_assert_true(gtk_widget_is_sensitive(group));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(group)), ==, GTK_ORIENTATION_VERTICAL);
    GtkCheckButton *constant = GTK_CHECK_BUTTON(gtk_widget_get_first_child(group));
    GtkCheckButton *linear = GTK_CHECK_BUTTON(gtk_widget_get_last_child(group));
    g_assert_cmpstr(gtk_check_button_get_label(constant), ==, "Constant");
    g_assert_cmpstr(gtk_check_button_get_label(linear), ==, "Linear");
    g_assert_cmpint(gtk_check_button_get_active(constant), ==, selected == 0);
    g_assert_cmpint(gtk_check_button_get_active(linear), ==, selected == 1);
    return linear;
}

static void m10_linear(IocWindow *window, guint index)
{
    gtk_check_button_set_active(m10_fit(window, index, 0), TRUE);
    wait_widgets(window);
    m10_fit(window, index, 1);
}

/* Exercise B2 on its own even if the box containing the range falls back. */
static void m10_python_choices(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_CAPTURE, 2);
    m10_probe(window, 3,
        "from unittest.mock import Mock\n"
        "method.set_state = Mock(wraps=method.set_state)\n"
        "grid.set_state = Mock(wraps=grid.set_state)", "");
    add_code(window, "display(method, grid)");
    const guint choices = M10_PROBE + 1;
    m7_run(window, choices, 4);
    check_widget_view(window, choices, 1, "display_data");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    m10_linear(window, choices);
    g_assert_nonnull(widget_part(output_box(window, choices), GTK_TYPE_LABEL, "Coarse"));
    slide(window, choices, "Grid", 0, 1);
    g_assert_nonnull(widget_part(output_box(window, choices), GTK_TYPE_LABEL, "Fine"));
    check_unchanged(window, before);
    m10_probe(window, 5,
        "print((method.value, grid.value))\n"
        "method.index = None\n"
        "grid.options = [('Small', 2), ('Large', 32)]", "(1, 16)\n");
    m10_fit(window, choices, GTK_INVALID_LIST_POSITION);
    widget_scale(window, choices, "Grid", 0);
    g_assert_nonnull(widget_part(output_box(window, choices), GTK_TYPE_LABEL, "Small"));
    m10_probe(window, 6,
        "print((method.value, grid.value), list(method.set_state.call_args_list), list(grid.set_state.call_args_list))",
        "(None, 2) [call({'index': 1})] [call({'index': 1})]\n");
    m7_stop(window);
}

static guint m10_scales(GtkWidget *node, GtkRange **ends, guint n)
{
    if (GTK_IS_SCALE(node)) {
        g_assert_cmpuint(n, <, 2);
        g_assert_true(gtk_widget_is_sensitive(node));
        ends[n++] = GTK_RANGE(node);
    } else {
        for (GtkWidget *child = gtk_widget_get_first_child(node); child; child = gtk_widget_get_next_sibling(child))
            n = m10_scales(child, ends, n);
    }
    return n;
}

static void m10_range(IocWindow *window, guint index, const char *name, double low, double high)
{
    GtkRange *ends[2];
    GtkWidget *input = widget_input(window, index, name);
    g_assert_nonnull(input);
    g_assert_cmpuint(m10_scales(gtk_widget_get_parent(input), ends, 0), ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(ends[0]), ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(ends[1]), ==, 8);
    /* Change both endpoints before dispatch: the queued value is one pair. */
    gtk_range_set_value(ends[0], low);
    gtk_range_set_value(ends[1], high);
    wait_widgets(window);
    input = widget_input(window, index, name);
    g_assert_nonnull(input);
    g_assert_cmpuint(m10_scales(gtk_widget_get_parent(input), ends, 0), ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(ends[0]), ==, low);
    g_assert_cmpfloat(gtk_range_get_value(ends[1]), ==, high);
}

/* Captured output is incremental. A decoder can replace either slot after
 * comm idle, so re-fetch the displayed slots while waiting. */
static GtkWidget *m10_records(IocWindow *window, guint index)
{
    GtkWidget *box = widget_output(window, index);
    GtkWidget *first = gtk_widget_get_first_child(box);
    g_assert_nonnull(first);
    g_assert_nonnull(gtk_widget_get_next_sibling(first));
    g_assert_true(gtk_widget_get_next_sibling(first) == gtk_widget_get_last_child(box));
    WAIT_UNTIL(!ioc_result_pending(gtk_widget_get_first_child(box)) &&
               !ioc_result_pending(gtk_widget_get_last_child(box)));
    return gtk_widget_get_first_child(box);
}

static void m10_summary(IocWindow *window, const char *line, const char *math)
{
    GtkWidget *first = m10_records(window, M10_CAPTURE);
    g_assert_true(GTK_IS_LABEL(first));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(first)), ==, line);
    panel_texture(gtk_widget_get_next_sibling(first), math);
}

static void m10_python_capture(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_CAPTURE, 2);
    check_widget_view(window, M10_CAPTURE, 0, "display_data");
    m10_probe(window, 3, "from unittest.mock import Mock\nspan.set_state = Mock(wraps=span.set_state)", "");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    m10_summary(window, "degree 0, grid 4, rows (2, 8)\n", "$\\displaystyle N = 7$");
    m10_linear(window, M10_CAPTURE);
    m10_summary(window, "degree 1, grid 4, rows (2, 8)\n", "$\\displaystyle N = 7$");
    slide(window, M10_CAPTURE, "Grid", 0, 1);
    m10_summary(window, "degree 1, grid 16, rows (2, 8)\n", "$\\displaystyle N = 7$");
    m10_range(window, M10_CAPTURE, "Rows", 3, 7);
    m10_summary(window, "degree 1, grid 16, rows (3, 7)\n", "$\\displaystyle N = 5$");
    check_unchanged(window, before);
    m10_probe(window, 4,
        "print((method.value, grid.value, span.value), list(span.set_state.call_args_list))",
        "(1, 16, (3, 7)) [call({'value': [3, 7]})]\n");
    m7_stop(window);
}

static void m10_lab_views(IocWindow *window)
{
    const guint views[] = {
        [M10_PANEL] = 1, [M10_AUTO] = 1, [M10_MANUAL] = 1, [M10_SELECTION] = 2,
        [M10_CAPTURE] = 1, [M10_LINKS] = 2, [M10_STATISTICS] = 1, [M10_PALETTE] = 1
    };
    guint live = 0, total = 0;
    g_assert_cmpuint(ioc_notebook_count(window->book), ==, G_N_ELEMENTS(views));
    for (guint i = 0; i < G_N_ELEMENTS(views); i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        guint n = ioc_cell_output_count(cell);
        g_assert_cmpuint(n, ==, views[i]);
        total += n;
        for (guint j = 0; j < n; j++) {
            yyjson_val *record = yyjson_arr_get(ioc_cell_outputs(cell), j);
            yyjson_val *data = yyjson_obj_get(record, "data");
            g_assert_true(yyjson_is_obj(yyjson_obj_get(data, "application/vnd.jupyter.widget-view+json")));
            GtkWidget *slot = output_at(window, i, j);
            g_assert_nonnull(slot);
            if (GTK_IS_LABEL(slot)) {
                /* Neither Play box should expose just its supported slider. */
                g_assert_cmpuint(i, ==, M10_LINKS);
                g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(slot)), "Play("));
                continue;
            }
            g_assert_cmpuint(i, !=, M10_LINKS);
            if (i == M10_SELECTION && j == 1)
                g_assert_nonnull(m10_choice(window, j));
            else
                g_assert_nonnull(widget_part(slot, GTK_TYPE_BOX, "widget-output"));
            live++;
        }
    }
    g_assert_cmpuint(total, ==, 10);
    g_assert_cmpuint(live, ==, 8);
}

static GdkTexture *m10_statistic(IocWindow *window, const char *math)
{
    GtkWidget *first = m10_records(window, M10_STATISTICS);
    panel_texture(first, math);
    return panel_texture(gtk_widget_get_next_sibling(first), NULL);
}

/* Compare runtime-dependent values (callable identities and palettes) in C
 * without relying on IPython's pretty-printing or a particular library version. */
static GStrv m10_lines(IocWindow *window, guint64 count, const char *code, guint n)
{
    GStrv lines = g_strsplit(m10_read(window, count, code), "\n", -1);
    g_assert_cmpuint(g_strv_length(lines), ==, n + 1);
    g_assert_cmpstr(lines[n], ==, "");
    return lines;
}

static void m10_python_lab(void)
{
    IocWindow *window = open_window("tests/fixtures/m10a-python.ipynb");
    m7_run_all(window, M10_PALETTE, 9);
    m10_lab_views(window);
    m10_probe(window, 10,
        "from unittest.mock import Mock\n"
        "interval = stats.children[1]\n"
        "interval.set_state = Mock(wraps=interval.set_state)", "");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    g_autoptr(GBytes) mean = pixels(m10_statistic(window, "$\\displaystyle s = 0.29$"));
    m10_choose_second(window, M10_STATISTICS, "stat", "Mean", "Median");
    m10_statistic(window, "$\\displaystyle s = 0.25$");
    m10_range(window, M10_STATISTICS, "interval", 1.5, 6.5);
    m10_statistic(window, "$\\displaystyle s = 0.16$");
    GtkWidget *scale = widget_part(output_box(window, M10_STATISTICS), GTK_TYPE_CHECK_BUTTON, NULL);
    g_assert_nonnull(scale);
    g_assert_cmpstr(gtk_check_button_get_label(GTK_CHECK_BUTTON(scale)), ==, "Scale");
    g_assert_true(gtk_widget_is_sensitive(scale));
    g_assert_true(gtk_check_button_get_active(GTK_CHECK_BUTTON(scale)));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(scale), FALSE);
    wait_widgets(window);
    g_autoptr(GBytes) median = pixels(m10_statistic(window, "$\\displaystyle s = 16$"));
    g_assert_false(g_bytes_equal(mean, median));
    check_unchanged(window, before);
    g_auto(GStrv) lines = m10_lines(window, 11,
        "import json\n"
        "kw = stats.kwargs\n"
        "print(id(kw['stat']), id(np.median), sep='\\n')\n"
        "print(sorted(kw), (kw['interval'], kw['scale']))\n"
        "print(list(interval.set_state.call_args_list))\n"
        "print(json.dumps([dict.fromkeys(record['data']) for record in stats.out.outputs]))", 5);
    g_assert_cmpstr(lines[0], ==, lines[1]);
    g_assert_cmpstr(lines[2], ==, "['interval', 'scale', 'stat'] ((1.5, 6.5), False)");
    g_assert_cmpstr(lines[3], ==, "[call({'value': [1.5, 6.5]})]");
    yyjson_doc *doc = yyjson_read(lines[4], strlen(lines[4]), 0);
    g_assert_nonnull(doc);
    yyjson_val *records = yyjson_doc_get_root(doc);
    g_assert_cmpuint(yyjson_arr_size(records), ==, 2);
    g_assert_nonnull(yyjson_obj_get(yyjson_arr_get(records, 0), "text/latex"));
    g_assert_nonnull(yyjson_obj_get(yyjson_arr_get(records, 1), "image/png"));
    yyjson_doc_free(doc);
    m7_stop(window);
}

static void m10_check_reds(IocWindow *window, guint64 count)
{
    g_auto(GStrv) colors = m10_lines(window, count,
        "print(list(palette), list(sns.color_palette('Reds', len(palette))), sep='\\n')", 2);
    g_assert_cmpstr(colors[0], ==, colors[1]);
}

static void m10_python_palette(void)
{
    IocWindow *window = m10_setup();
    m7_run(window, M10_PALETTE, 2);
    check_widget_view(window, M10_PALETTE, 0, "display_data");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    g_autoptr(GBytes) greys = widget_pixels(window, M10_PALETTE, NULL);
    m10_choose_second(window, M10_PALETTE, "name", "Greys", "Reds");
    g_autoptr(GBytes) reds = widget_pixels(window, M10_PALETTE, NULL);
    g_assert_false(g_bytes_equal(greys, reds));
    check_unchanged(window, before);
    m10_check_reds(window, 3);

    /* On the audited stack the magic changes the backend name. Seaborn's
     * first PNG then belongs to the cell, not the already-released Output. */
    run_text(window, M10_PROBE, "%matplotlib inline\nimport matplotlib.pyplot as plt\nprint(plt.get_backend())");
    m7_finished(window, M10_PROBE, 4);
    if (g_str_equal(preview(window, M10_PROBE), "module://matplotlib_inline.backend_inline\n")) {
        g_test_message("Inline magic retained the module backend; no post-release case");
        m7_stop(window);
        return;
    }
    g_assert_cmpstr(preview(window, M10_PROBE), ==, "inline\n");
    m7_run(window, M10_PALETTE, 5);
    yyjson_val *outputs = ioc_cell_outputs(ioc_notebook_cell(window->book, M10_PALETTE));
    g_assert_cmpuint(yyjson_arr_size(outputs), ==, 2);
    yyjson_val *data = yyjson_obj_get(yyjson_arr_get(outputs, 1), "data");
    g_assert_true(yyjson_is_str(yyjson_obj_get(data, "image/png")));
    WAIT_UNTIL(texture_at(window, M10_PALETTE, 1));
    g_autoptr(GBytes) outside = pixels(texture_at(window, M10_PALETTE, 1));
    g_assert_null(gtk_widget_get_first_child(widget_output(window, M10_PALETTE)));
    g_autofree char *released = ioc_notebook_serialize(window->book, NULL);
    m10_choose_second(window, M10_PALETTE, "name", "Greys", "Reds");
    g_assert_null(gtk_widget_get_first_child(widget_output(window, M10_PALETTE)));
    g_autoptr(GBytes) kept = pixels(texture_at(window, M10_PALETTE, 1));
    g_assert_true(g_bytes_equal(outside, kept));
    check_unchanged(window, released);
    m10_check_reds(window, 6);
    m7_stop(window);
}

static void m7_continuous_python(void)
{
    enum { STEPS = 100 };
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import time, ipywidgets as w\n"
        "s = w.IntSlider(description='sweep', value=0, max=100, continuous_update=True)\n"
        "out = w.Output()\n"
        "moves = []\n"
        "def slow(change):\n"
        "    time.sleep(0.12)\n"
        "    moves.append(change.new)\n"
        "    out.outputs = [dict(output_type='stream', name='stdout', text=str(change.new))]\n"
        "s.observe(slow, names='value')\n"
        "w.VBox([s, out])", -1);
    m7_run(window, 0, 1);

    /* Pump GTK between edits without waiting for each slow callback to finish. */
    gint64 start = g_get_monotonic_time(), last = start;
    for (guint i = 0; i < STEPS; i++) {
        if (i)
            WAIT_UNTIL(g_get_monotonic_time() - last >= 10 * G_TIME_SPAN_MILLISECOND);
        last = g_get_monotonic_time();
        gtk_range_set_value(widget_scale(window, 0, "sweep", i), i + 1);
    }
    wait_widgets(window);
    gint64 done = g_get_monotonic_time();
    widget_scale(window, 0, "sweep", STEPS);
    g_assert_cmpstr(widget_text(window, 0), ==, "100");

    add_code(window, "print((s.value, moves[-1], s.max))\nlen(moves)");
    m7_run(window, 1, 2);
    char *end;
    guint64 calls = g_ascii_strtoull(probe_result(window, 1, "(100, 100, 100)\n"), &end, 10);
    g_assert_cmpstr(end, ==, "");
    g_test_message("Continuous sweep: %" G_GUINT64_FORMAT "/%u callbacks, final value in %.1f ms "
                   "(%.1f ms after last edit)", calls, (guint)STEPS, (done - start) / 1000., (done - last) / 1000.);
    g_assert_cmpuint(calls, >, 1);
    g_assert_cmpuint(calls, <, STEPS / 2);

    slide(window, 0, "sweep", STEPS, 0);
    g_assert_cmpstr(widget_text(window, 0), ==, "0");
    m7_stop(window);
}

static void m7_python(void)
{
    enum { PLOT = 1, SECOND = 2, CAPTURED = 4, SECANT = 6, READBACK = 8, PROBE = 9, STEPS = 40 };
    const char *guide = "Integer squares · 0, 1, 4, 9, 16, 25, 36, 49, 64\n";
    IocWindow *window = open_window("tests/fixtures/m7-python.ipynb");
    gint64 start = g_get_monotonic_time();
    m7_run_all(window, READBACK, 5);
    g_assert_true(g_str_has_suffix(preview(window, READBACK), "Ready · try the controls above\n"));
    check_widget_view(window, PLOT, 0, "display_data");
    check_widget_view(window, SECOND, 0, "execute_result");
    check_widget_view(window, CAPTURED, 1, "display_data");
    check_widget_view(window, SECANT, 0, "display_data");
    g_assert_cmpstr(preview(window, CAPTURED), ==, guide);
    g_assert_cmpstr(widget_text(window, SECANT), ==, "a = 1   ·   h = 1   ·   slope = 3   ·   samples: 0\n");
    g_autoptr(GBytes) initial = widget_pixels(window, PLOT, "1² = 1");
    g_autoptr(GBytes) four = widget_pixels(window, CAPTURED, NULL);
    g_test_message("Python Run All through both decoded SVGs: %.1f ms", (g_get_monotonic_time() - start) / 1000.);

    /* Count real observer calls, not local value-changed signals or echoes. */
    ioc_editor_focus(window, READBACK);
    add_code(window, "moves = []\na.observe(lambda change: moves.append(change.new), names='value')");
    m7_run(window, PROBE, 6);
    g_assert_null(output_at(window, PROBE, 0));
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    widget_scale(window, PLOT, "x", 1);
    start = g_get_monotonic_time();
    slide(window, SECOND, "x", 1, 2.5);
    widget_scale(window, PLOT, "x", 2.5);
    g_autoptr(GBytes) point = widget_pixels(window, PLOT, "2.5² = 6.25");
    g_assert_false(g_bytes_equal(initial, point));
    g_test_message("Shared slider to decoded SVG: %.1f ms", (g_get_monotonic_time() - start) / 1000.);

    slide(window, CAPTURED, "n", 2, 7);
    g_autoptr(GBytes) square = widget_pixels(window, CAPTURED, NULL);
    g_assert_false(g_bytes_equal(four, square));
    g_assert_cmpstr(preview(window, CAPTURED), ==, guide);
    g_autoptr(GBytes) kept = widget_pixels(window, PLOT, "2.5² = 6.25");
    g_assert_true(g_bytes_equal(point, kept));
    /* Both producers draw the very same SVG at 7, but only one supplies alt text. */
    slide(window, PLOT, "x", 2.5, 7);
    widget_scale(window, SECOND, "x", 7);
    g_autoptr(GBytes) reference = widget_pixels(window, PLOT, "7² = 49");
    g_assert_true(g_bytes_equal(reference, square));
    slide(window, SECOND, "x", 7, 2.5);

    GtkCheckButton *slow = GTK_CHECK_BUTTON(widget_part(output_box(window, SECANT), GTK_TYPE_CHECK_BUTTON, NULL));
    g_assert_nonnull(slow);
    g_assert_cmpstr(gtk_check_button_get_label(slow), ==, "Slow (300 ms)");
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(slow)));
    g_assert_false(gtk_check_button_get_active(slow));
    gtk_check_button_set_active(slow, TRUE);
    wait_widgets(window);
    start = g_get_monotonic_time();
    for (guint i = 0; i < STEPS; i++) {
        GtkRange *a = widget_scale(window, SECANT, "a", 1 + i / 20.);
        gtk_range_set_value(a, 1 + (i + 1) / 20.);
        g_main_context_iteration(NULL, FALSE);
    }
    wait_widgets(window);
    gint64 elapsed = g_get_monotonic_time() - start;
    widget_scale(window, SECANT, "a", 3);
    g_assert_cmpstr(widget_text(window, SECANT), ==, "a = 3   ·   h = 1   ·   slope = 7   ·   samples: 0\n");
    commit_number(window, SECANT, "h", "0");
    g_assert_nonnull(strstr(widget_text(window, SECANT), "ZeroDivisionError"));
    g_assert_cmpstr(preview(window, SECANT), ==, "");
    commit_number(window, SECANT, "h", "0.5");
    g_assert_cmpstr(widget_text(window, SECANT), ==, "a = 3   ·   h = 0.5   ·   slope = 6.5   ·   samples: 0\n");
    widget_click(window, SECANT, "Sample");
    widget_click(window, SECANT, "Sample");
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, SECANT), ==, "a = 3   ·   h = 0.5   ·   slope = 6.5   ·   samples: 2\n");
    slow = GTK_CHECK_BUTTON(widget_part(output_box(window, SECANT), GTK_TYPE_CHECK_BUTTON, NULL));
    g_assert_nonnull(slow);
    g_assert_true(gtk_check_button_get_active(slow));
    check_widget_view(window, SECANT, 0, "display_data");
    check_widget_view(window, CAPTURED, 1, "display_data");
    check_unchanged(window, before);
    m7_run(window, READBACK, 7);
    g_assert_true(g_str_has_suffix(preview(window, READBACK), "Pass · both points and both slopes agree\n"));

    /* Keep the control root alive too: losing its signal handlers on finalization
     * would otherwise mask a still-connected view after Clear. */
    g_autoptr(GtkRange) stale = g_object_ref(widget_scale(window, SECOND, "x", 2.5));
    g_autoptr(GtkWidget) detached = g_object_ref(gtk_widget_get_parent(GTK_WIDGET(stale)));
    ioc_editor_focus(window, SECOND);
    action(window, "win.clear");
    wait_widgets(window);
    g_assert_null(output_at(window, SECOND, 0));
    g_assert_null(gtk_widget_get_root(detached));
    guint64 count;
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(window->book, SECOND), &count));
    gtk_range_set_value(stale, 6);
    g_assert_false(ioc_widgets_pending(window->widgets));
    slide(window, PLOT, "x", 2.5, 4);
    g_autoptr(GBytes) survivor = widget_pixels(window, PLOT, "4² = 16");
    g_assert_false(g_bytes_equal(point, survivor));
    run_text(window, PROBE, "print((visits, x.value, moves[-1]))\nlen(moves)");
    m7_finished(window, PROBE, 8);
    char *end;
    guint64 calls = g_ascii_strtoull(probe_result(window, PROBE, "([2, 7], 4.0, 3.0)\n"), &end, 10);
    g_assert_cmpstr(end, ==, "");
    g_assert_cmpuint(calls, >, 0);
    g_assert_cmpuint(calls, <, STEPS);
    g_test_message("Slow sweep: %" G_GUINT64_FORMAT "/%u callbacks, final readout in %.1f ms",
                   calls, (guint)STEPS, elapsed / 1000.);
    run_text(window, PROBE, "slow.value = False\nsamples.clear()\nx.value = 1\nn.value = 0\na.value = 0\nh.value = 1");
    m7_finished(window, PROBE, 9);
    m7_run(window, READBACK, 10);
    g_assert_nonnull(strstr(preview(window, READBACK), "(1.0, 0, 0.0, 1.0, False)"));
    g_assert_true(g_str_has_suffix(preview(window, READBACK), "In sync · try any values or follow the guided example\n"));
    commit_number(window, SECANT, "h", "0");
    m7_run(window, READBACK, 11);
    g_assert_nonnull(strstr(preview(window, READBACK), "The slope is undefined at h = 0"));
    m7_stop(window);
}

static void end_sample(gpointer loop)
{
    g_main_loop_quit(loop);
}

/* Keep performance observations separate from correctness thresholds. Use a
 * blocking main loop during the idle interval, not the polling test macro. */
static void m7_profile(void)
{
    if (g_str_equal(G_OBJECT_TYPE_NAME(gdk_display_get_default()), "GdkBroadwayDisplay")) {
        g_test_skip("Use a desktop display to profile rendering and idle CPU");
        return;
    }
    IocWindow *window = open_window("tests/fixtures/m7-python.ipynb");
    settle("Offline");
    m7_run_all(window, 8, 5);
    g_autoptr(GBytes) initial = widget_pixels(window, 1, "1² = 1");
    settle("Live");
    GWeakRef old[50];
    for (guint i = 0; i < G_N_ELEMENTS(old); i++) {
        g_weak_ref_init(&old[i], widget_result(window, 1));
        slide(window, 1, "x", i % 2 ? 2.5 : 1, i % 2 ? 1 : 2.5);
        g_autoptr(GBytes) current = widget_pixels(window, 1, i % 2 ? "1² = 1" : "2.5² = 6.25");
        g_assert_cmpint(g_bytes_equal(initial, current), ==, i % 2);
    }
    settle("After 50 SVG replacements");
    g_assert_cmpuint(surviving(old, G_N_ELEMENTS(old)), ==, 0);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add_once(3000, end_sample, loop);
    gint64 start = g_get_monotonic_time();
    clock_t cpu = clock();
    g_main_loop_run(loop);
    double used = (clock() - cpu) / (double)CLOCKS_PER_SEC;
    double elapsed = (g_get_monotonic_time() - start) / 1e6;
    g_test_message("Idle: %.2f ms CPU in %.3f s (%.3f%% of one core)", used * 1000, elapsed, 100 * used / elapsed);
    g_assert_false(ioc_widgets_pending(window->widgets));
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_null(dialog(window));
    settle("After shutdown");
    gtk_window_destroy(GTK_WINDOW(window));
}

static void m7_python_interrupt_batch(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import time, ipywidgets as w\n"
        "button = w.Button(description='Start')\n"
        "def slow(b):\n"
        "    try:\n"
        "        b.description = 'Waiting'\n"
        "        time.sleep(30)\n"
        "    except KeyboardInterrupt: b.description = 'Interrupted'\n"
        "button.on_click(slow)\nbutton", -1);
    m7_run(window, 0, 1);
    g_autoptr(CylleneSession) session = g_object_ref(ioc_execution_idle_session(window));
    add_code(window, "41");
    add_code(window, "ran_tail = True");
    GtkWidget *tail = g_ptr_array_index(window->rows, 2);
    widget_click(window, 0, "Start");
    WAIT_UNTIL(ioc_widgets_busy(window->widgets) && find_button(output_box(window, 0), "Waiting"));
    ioc_editor_focus(window, 1);
    action(window, "win.run-below");
    g_assert_cmpint(window->phase, ==, IOC_BUSY);
    g_assert_cmpstr(cell_status(window, 2), ==, "Queued");
    action(window, "win.interrupt");
    g_assert_false(ioc_execution_pending(window, tail));
    m7_finished(window, 1, 2);  /* The first Run was already submitted to Cyllene. */
    g_assert_cmpstr(preview(window, 1), ==, "41");
    g_assert_nonnull(find_button(output_box(window, 0), "Interrupted"));
    g_assert_true(ioc_execution_idle_session(window) == session);
    guint64 count;
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(window->book, 2), &count));

    /* Before the feedback pump runs, only the unsent cells should be dropped. */
    gtk_text_buffer_set_text(buffer(window, 1), "out = w.Output()\nwith out: print('kept', flush=True)", -1);
    action(window, "win.run-below");
    WAIT_UNTIL(window->phase == IOC_SYNC);
    g_assert_true(ioc_execution_pending(window, tail));
    action(window, "win.interrupt");
    g_assert_false(ioc_execution_pending(window, tail));
    m7_finished(window, 1, 3);
    run_text(window, 1, "('ran_tail' in globals(), out.outputs[0]['text'].strip())");
    m7_finished(window, 1, 4);
    g_assert_cmpstr(preview(window, 1), ==, "(False, 'kept')");
    m7_stop(window);
}

static void m7_python_lifecycle(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import asyncio, time, ipywidgets as w\n"
        "s = w.IntSlider(description='early', value=1, model_id='m7-reuse')\n"
        "def changed(event):\n"
        "    if event.new == 2:\n"
        "        s.description = 'running'\n"
        "        try: time.sleep(30)\n"
        "        except KeyboardInterrupt: s.description = 'interrupted'\n"
        "    else: s.description = 'recovered'\n"
        "s.observe(changed, names='value')\n"
        "handle = asyncio.get_running_loop().call_later(0.4, setattr, s, 'description', 'late')\n"
        "s", -1);
    m7_run(window, 0, 1);
    /* No second execution to pump a message parented to the first one. */
    WAIT_UNTIL(widget_input(window, 0, "late"));
    wait_widgets(window);
    gtk_range_set_value(widget_scale(window, 0, "late", 1), 2);
    WAIT_UNTIL(widget_input(window, 0, "running") && enabled(window, "interrupt"));
    action(window, "win.interrupt");
    WAIT_UNTIL(widget_input(window, 0, "interrupted"));
    wait_widgets(window);
    gtk_range_set_value(widget_scale(window, 0, "interrupted", 2), 3);
    wait_widgets(window);
    widget_scale(window, 0, "recovered", 3);
    add_code(window, "s.value");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, "3");

    /* Restart with one callback sleeping and another value queued. Reuse the
     * comm ID deliberately: neither the queue nor the old view may follow it. */
    gtk_range_set_value(widget_scale(window, 0, "recovered", 3), 2);
    WAIT_UNTIL(widget_input(window, 0, "running"));
    g_autoptr(GtkRange) stale = g_object_ref(widget_scale(window, 0, "running", 2));
    g_autoptr(GtkWidget) held = g_object_ref(gtk_widget_get_parent(GTK_WIDGET(stale)));
    gtk_range_set_value(stale, 6);
    g_assert_true(ioc_widgets_pending(window->widgets));
    g_assert_true(enabled(window, "restart"));
    action(window, "win.restart");
    wait_idle(window);
    wait_widgets(window);
    g_assert_true(!gtk_widget_get_root(held) || !gtk_widget_is_sensitive(GTK_WIDGET(stale)));
    run_text(window, 1, "import ipywidgets as w\nfresh = w.IntSlider(description='fresh', value=4, "
                        "model_id='m7-reuse')\nfresh");
    m7_finished(window, 1, 1);
    GtkWidget *old = widget_part(output_box(window, 0), GTK_TYPE_SCALE, NULL);
    g_assert_true(!old || !gtk_widget_is_sensitive(old));
    gtk_range_set_value(stale, 5);
    g_assert_false(ioc_widgets_pending(window->widgets));
    slide(window, 1, "fresh", 4, 7);
    run_text(window, 0, "fresh.value");
    m7_finished(window, 0, 2);
    g_assert_cmpstr(preview(window, 0), ==, "7");
    m7_stop(window);
}

static void m7_saved(void)
{
    IocWindow *window = open_window("tests/fixtures/m7-saved.ipynb");
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_null(window->widgets);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpstr(preview(window, 0), ==, "Saved slider: 4");
    g_assert_null(widget_part(output_box(window, 0), GTK_TYPE_SCALE, NULL));
    yyjson_val *data = check_widget_view(window, 0, 0, "execute_result");
    g_assert_nonnull(yyjson_obj_get(data, "application/x-future-control+json"));
    gtk_text_buffer_set_text(buffer(window, 0), "# edited offline", -1);
    ioc_editor_flush(window);
    g_autofree char *json = ioc_notebook_serialize(window->book, NULL);
    g_assert_nonnull(strstr(json, "# edited offline"));
    g_assert_nonnull(strstr(json, "application/vnd.jupyter.widget-state+json"));
    g_assert_nonnull(strstr(json, "application/x-future-control+json"));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void m7_python_fallbacks(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "from IPython.display import display\n"
        "def view(mid, text):\n"
        "    ref = dict(version_major=2, version_minor=0, model_id=mid)\n"
        "    display({'application/vnd.jupyter.widget-view+json': ref, 'text/plain': text}, raw=True)\n"
        "s = w.IntSlider(description='valid', value=1)\n"
        "unknown = w.IntSlider(_model_name='UnknownModel')\n"
        "box = w.VBox([s, unknown])\n"
        "cycle = w.HBox()\n"
        "cycle.children = (s, cycle)\n"
        "view('m7-missing', 'missing model')\n"
        "view(unknown.model_id, 'unknown model')\n"
        "view(box.model_id, 'unsupported child')\n"
        "view(cycle.model_id, 'cyclic box')", -1);
    add_code(window, "view(s.model_id, 'saved slider')");
    m7_run_all(window, 1, 2);
    check_widget_view(window, 0, 3, "display_data");
    g_assert_cmpstr(preview(window, 0), ==, "missing model\nunknown model\nunsupported child\ncyclic box");
    g_assert_null(widget_part(output_box(window, 0), GTK_TYPE_SCALE, NULL));

    /* The valid first child still works alone. Saving must keep its original alternative. */
    check_widget_view(window, 1, 0, "display_data");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    slide(window, 1, "valid", 1, 7);
    g_autofree char *dir = g_dir_make_tmp("iocaste-m7-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    ioc_window_save(window, path);
    WAIT_UNTIL(!window->busy);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    m7_stop(window);

    window = open_window(path);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_null(window->widgets);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    check_widget_view(window, 1, 0, "display_data");
    g_assert_cmpstr(preview(window, 1), ==, "saved slider");
    g_assert_null(widget_part(output_box(window, 1), GTK_TYPE_SCALE, NULL));
    check_unchanged(window, before);
    gtk_window_destroy(GTK_WINDOW(window));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void m7_python_capture(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "from IPython.display import clear_output\n"
        "k = get_ipython().kernel\n"
        "out = w.Output()\n"
        "print('outer', flush=True)\n"
        "out.msg_id = k.get_parent()['header']['msg_id']\n"
        "k.send_response(k.iopub_socket, 'stream', dict(name='stdout', text=42))\n"
        "clear_output(wait=False)\n"
        "print('discard', flush=True)\n"
        "out.msg_id = ''\n"
        "print('released')", -1);
    m7_run(window, 0, 1);
    /* Invalid stream content must not turn the subsequent clear into a cell clear. */
    g_assert_cmpstr(preview(window, 0), ==, "outer\nreleased\n");
    yyjson_val *outputs = ioc_cell_outputs(ioc_notebook_cell(window->book, 0));
    g_assert_cmpuint(yyjson_arr_size(outputs), ==, 1);
    g_assert_true(yyjson_equals_str(yyjson_obj_get(yyjson_arr_get_first(outputs), "text"), "outer\nreleased\n"));
    add_code(window, "out.outputs");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, "()");
    run_text(window, 0,
        "left, right = w.Output(), w.Output()\n"
        "with left:\n"
        "    print('first', flush=True)\n"
        "    with right: print('inner', flush=True)\n"
        "    print('last', flush=True)\n"
        "print('outside')");
    m7_finished(window, 0, 3);
    g_assert_cmpstr(preview(window, 0), ==, "outside\n");
    run_text(window, 1,
        "print(left.outputs[0]['text'].splitlines(), right.outputs[0]['text'].splitlines())\n42");
    m7_finished(window, 1, 4);
    g_assert_cmpstr(probe_result(window, 1, "['first', 'last'] ['inner']\n"), ==, "42");
    run_text(window, 0,
        "broken = w.Output()\n"
        "print('before', flush=True)\n"
        "with broken.hold_sync():\n"
        "    broken.msg_id = k.get_parent()['header']['msg_id']\n"
        "    broken.outputs = (dict(output_type='display_data', data=False),)\n"
        "clear_output(wait=False)\n"
        "print('discard', flush=True)\n"
        "broken.msg_id = ''\n"
        "print('after')");
    m7_finished(window, 0, 5);
    g_assert_cmpstr(preview(window, 0), ==, "before\nafter\n");
    run_text(window, 0,
        "broken = w.Output()\n"
        "broken.msg_id = k.get_parent()['header']['msg_id']\n"
        "with broken.hold_sync():\n"
        "    broken.msg_id = ''\n"
        "    broken.outputs = (dict(output_type='stream', text=False),)\n"
        "print('released')");
    m7_finished(window, 0, 6);
    g_assert_cmpstr(preview(window, 0), ==, "released\n");
    m7_stop(window);
}

static void m7_python_registry(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import time, ipywidgets as w\n"
        "k = get_ipython().kernel\n"
        "def announce(mid):\n"
        "    data = dict(state=dict(_model_name='LayoutModel', _model_module='@jupyter-widgets/base', "
        "_model_module_version='2.0.0'), buffer_paths=[])\n"
        "    k.send_response(k.iopub_socket, 'comm_open', dict(comm_id=mid, target_name='jupyter.widget', "
        "data=data), metadata={'version':'2.1.0'})\n"
        "s = w.IntSlider(description='original', value=1)\n"
        "for i in range(4100):\n"
        "    announce(f'layout-{i}')\n"
        "    if i % 100 == 0: time.sleep(0.01)\n"
        "announce(s.model_id)\n"
        "t = w.IntSlider(description='new', value=3)\n"
        "w.VBox([s,t])", -1);
    m7_run(window, 0, 1);
    slide(window, 0, "original", 1, 5);
    slide(window, 0, "new", 3, 7);
    add_code(window, "s.value, t.value");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, "(5, 7)");
    m7_stop(window);
}

static void m7_python_reading(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), "print('offline output')", -1);
    add_code(window,
        "import ipywidgets as w\n"
        "b = w.Button(description='Count')\n"
        "def clicked(button):\n"
        "    button.description += '!'\n"
        "b.on_click(clicked)\n"
        "b");
    m7_run_all(window, 1, 2);
    CylleneSession *session = ioc_execution_idle_session(window);
    g_assert_nonnull(session);
    check_widget_view(window, 1, 0, "execute_result");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    widget_click(window, 1, "Count");
    wait_widgets(window);

    action(window, "win.reading");
    g_autoptr(GVariant) on = g_action_group_get_action_state(G_ACTION_GROUP(window), "reading");
    g_assert_true(g_variant_get_boolean(on));
    g_assert_cmpint(window->phase, ==, IOC_IDLE);
    const char *blocked[] = {
        "run", "run-next", "run-insert", "run-selected", "run-above", "run-below", "run-section", "run-all",
        "restart-run-all", "restart", "start", "kernel", "complete", "inspect", "inspect-full", "indent-newline"
    };
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++)
        if (enabled(window, blocked[i]))
            g_error("win.%s enabled while reading", blocked[i]);
    g_assert_true(enabled(window, "shutdown"));
    g_assert_cmpstr(preview(window, 0), ==, "offline output\n");

    /* Bypass GTK input filtering: a blocked click must not replay on exit. */
    GtkWidget *button = find_button(output_box(window, 1), "Count!");
    g_assert_nonnull(button);
    g_assert_false(gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    g_assert_false(ioc_widgets_pending(window->widgets));
    check_unchanged(window, before);

    action(window, "win.reading");
    g_autoptr(GVariant) off = g_action_group_get_action_state(G_ACTION_GROUP(window), "reading");
    g_assert_false(g_variant_get_boolean(off));
    g_assert_true(ioc_execution_idle_session(window) == session);
    g_assert_true(enabled(window, "run"));
    g_assert_true(enabled(window, "restart"));
    g_assert_true(enabled(window, "complete"));
    widget_click(window, 1, "Count!");
    wait_widgets(window);
    g_assert_nonnull(find_button(output_box(window, 1), "Count!!"));

    action(window, "win.reading");
    action(window, "win.shutdown");
    WAIT_UNTIL(window->phase == IOC_OFF);
    g_assert_null(dialog(window));
    g_assert_false(enabled(window, "start"));
    g_assert_false(enabled(window, "kernel"));
    g_assert_false(enabled(window, "run"));
    g_assert_cmpstr(preview(window, 0), ==, "offline output\n");
    check_unchanged(window, before);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void m7_python_queued_value(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0),
        "import ipywidgets as w\n"
        "s = w.IntSlider(description='target', value=1)\n"
        "b = w.Button(description='Set')\n"
        "moves = []\n"
        "s.observe(lambda change: moves.append(change.new), names='value')\n"
        "def set_value(button):\n"
        "    s.value = 4\n"
        "    button.disabled = True\n"
        "b.on_click(set_value)\n"
        "w.HBox([b, s])", -1);
    m7_run(window, 0, 1);
    /* Queue both before dispatch: the click's update arrives with the later edit still pending. */
    widget_click(window, 0, "Set");
    gtk_range_set_value(widget_scale(window, 0, "target", 1), 7);
    wait_widgets(window);
    GtkWidget *button = find_button(output_box(window, 0), "Set");
    g_assert_nonnull(button);
    g_assert_false(gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    g_assert_false(ioc_widgets_pending(window->widgets));
    add_code(window, "s.value, moves");
    m7_run(window, 1, 2);
    g_assert_cmpstr(preview(window, 1), ==, "(7, [4, 7])");
    widget_scale(window, 0, "target", 7);
    run_text(window, 1, "b.disabled = False\nb.on_click(lambda button: setattr(s, 'max', 5))");
    m7_finished(window, 1, 3);
    widget_click(window, 0, "Set");
    gtk_range_set_value(widget_scale(window, 0, "target", 7), 9);
    wait_widgets(window);
    widget_scale(window, 0, "target", 4);
    run_text(window, 1, "s.value, moves");
    m7_finished(window, 1, 4);
    g_assert_cmpstr(preview(window, 1), ==, "(4, [4, 7, 4])");
    m7_stop(window);
}

static void m7_julia(void)
{
    enum { SQUARE = 4, READBACK = 5 };
    IocWindow *window = open_window("tests/fixtures/m7-julia.ipynb");
    WAIT_UNTIL(texture_at(window, SQUARE, 0));
    g_assert_null(widget_part(output_box(window, SQUARE), GTK_TYPE_SCALE, NULL));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_autoptr(GBytes) offline = pixels(texture_at(window, SQUARE, 0));
    gint64 start = g_get_monotonic_time();
    m7_run_all(window, READBACK, 4);
    g_assert_nonnull(strstr(preview(window, READBACK), "side = 2, border = 3, total = 4"));
    yyjson_val *data = check_widget_view(window, SQUARE, 0, "display_data");
    g_assert_nonnull(yyjson_obj_get(data, "image/svg+xml"));
    g_autoptr(GBytes) four = widget_pixels(window, SQUARE, "2 × 2 · 1² + 3 = 4");
    g_assert_true(g_bytes_equal(offline, four));
    g_test_message("Julia Run All through decoded SVG: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    start = g_get_monotonic_time();
    slide(window, SQUARE, "n", 2, 7);
    g_autoptr(GBytes) border = widget_pixels(window, SQUARE, "7 × 7 · 6² + 13 = 49");
    g_assert_false(g_bytes_equal(four, border));
    g_test_message("Julia slider to decoded SVG: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    check_widget_view(window, SQUARE, 0, "display_data");
    check_unchanged(window, before);
    m7_run(window, READBACK, 5);
    g_assert_nonnull(strstr(preview(window, READBACK), "side = 7, border = 13, total = 49"));
    m7_stop(window);
}

static void m7_r(void)
{
    IocWindow *window = open_window("tests/fixtures/m7-r.ipynb");
    m7_run_all(window, 5, 4);
    WAIT_UNTIL(texture_at(window, 2, 0) && texture_at(window, 5, 0));
    g_assert_null(widget_part(output_box(window, 5), GTK_TYPE_SCALE, NULL));
    g_autoptr(GBytes) four = pixels(texture_at(window, 2, 0));
    g_autoptr(GBytes) fallback = pixels(texture_at(window, 5, 0));
    g_assert_true(g_bytes_equal(four, fallback));
    run_text(window, 2, "stairs(7)");
    m7_finished(window, 2, 5);
    WAIT_UNTIL(texture_at(window, 2, 0));
    g_autoptr(GBytes) updated = pixels(texture_at(window, 2, 0));
    g_assert_false(g_bytes_equal(four, updated));
    m7_stop(window);
}

static GtkWidget *widget_area(IocWindow *window, guint index)
{
    GtkWidget *area;
    WAIT_UNTIL(!ioc_result_pending(widget_result(window, index)) &&
               (area = widget_part(widget_result(window, index), GTK_TYPE_GL_AREA, NULL)) && gtk_widget_get_mapped(area));
    return area;
}

static GBytes *manipulate_pixels(IocWindow *window, gboolean surface)
{
    return surface ? mesh_pixels(widget_area(window, 0), 480) : widget_pixels(window, 0, NULL);
}

static void check_manipulate(IocWindow *window, const char *source, guint count, gboolean manual, gboolean surface)
{
    gint64 start = g_get_monotonic_time();
    run_text(window, 0, source);
    m7_finished(window, 0, count);
    yyjson_val *data = check_widget_view(window, 0, 0, "execute_result");
    g_assert_nonnull(yyjson_obj_get(data, surface ? IOC_MESH_MIME : "image/svg+xml"));
    g_assert_nonnull(yyjson_obj_get(data, "text/plain"));
    g_assert_cmpint(find_button(output_box(window, 0), "Update") != NULL, ==, manual);
    g_autoptr(GBytes) initial = manipulate_pixels(window, surface);
    g_test_message("%s initial plot: %.1f ms", surface ? "Plot3D" : "Plot", (g_get_monotonic_time() - start) / 1000.);
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    start = g_get_monotonic_time();
    slide(window, 0, "Frequency", 2, 4);
    if (surface)
        slide(window, 0, "Scale", 1.5, 2.5);
    if (manual) {
        g_autoptr(GBytes) staged = manipulate_pixels(window, surface);
        g_assert_true(g_bytes_equal(initial, staged));
        start = g_get_monotonic_time();
        widget_click(window, 0, "Update");
        wait_widgets(window);
    }
    g_autoptr(GBytes) updated = manipulate_pixels(window, surface);
    g_assert_false(g_bytes_equal(initial, updated));
    g_test_message("%s to rendered %s: %.1f ms", manual ? "Update" : "Slider", surface ? "mesh" : "SVG",
                   (g_get_monotonic_time() - start) / 1000.);
    check_widget_view(window, 0, 0, "execute_result");
    check_unchanged(window, before);
    run_text(window, 1, "Head[%]");
    m7_finished(window, 1, count + 1);
    g_assert_cmpstr(preview(window, 1), ==, "Manipulate");
}

static void m7_wolfram(void)
{
    IocWindow *window = with_kernel();
    add_code(window, "");
    action(window, "win.start");
    wait_idle(window);
    check_manipulate(window, "Manipulate[Plot[Sin[a x], {x, 0, 10}], {{a, 2, \"Frequency\"}, 0.1, 10, 0.1}, "
                             "ContinuousAction -> False]", 1, FALSE, FALSE);
    check_manipulate(window, "Manipulate[Plot[Sin[a x], {x, 0, 10}], {{a, 2, \"Frequency\"}, 0.1, 10, 0.1}, "
                             "ContinuousAction -> None]", 3, TRUE, FALSE);
    m7_stop(window);
}

static void m7_wolfram_3d(void)
{
    if (!gdk_display_prepare_gl(gdk_display_get_default(), NULL)) {
        g_test_skip("Use a GL display for live Plot3D");
        return;
    }
    IocWindow *window = with_kernel();
    add_code(window, "");
    action(window, "win.start");
    wait_idle(window);
    check_manipulate(window, "Manipulate[Plot3D[Sin[a x] Cos[b y], {x, -3, 3}, {y, -3, 3}], "
                             "{{a, 2, \"Frequency\"}, 1, 5, 1}, {{b, 1.5, \"Scale\"}, 0.5, 3, 0.5}, "
                             "ContinuousAction -> None]", 1, TRUE, TRUE);
    m7_stop(window);
}

static void m8_torus(IocWindow *window, guint index)
{
    GtkWidget *area = widget_area(window, index);
    GtkWidget *grip = gtk_widget_get_last_child(plot_panel(area));
    g_autoptr(GtkEventController) resize = controller_of(grip, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(resize, "drag-update", 0., 60.);
    g_autoptr(GBytes) home = mesh_pixels(area, 480);
    g_autoptr(GtkEventController) drag = controller_of(area, GTK_TYPE_GESTURE_DRAG);
    g_signal_emit_by_name(drag, "drag-begin", 0., 0.);
    g_signal_emit_by_name(drag, "drag-update", 63., 41.);
    g_assert_true(plot_wheel(area));
    g_autoptr(GBytes) moved = mesh_pixels(area, 480);
    g_assert_false(g_bytes_equal(home, moved));
    gint64 start = g_get_monotonic_time();
    slide(window, index, "Radius", 2, 4);
    area = widget_area(window, index);
    g_autoptr(GBytes) larger = mesh_pixels(area, 480);
    g_assert_cmpint(gtk_widget_get_height(area), ==, 400);
    g_assert_false(g_bytes_equal(larger, moved));
    g_test_message("Torus slider through rendered mesh: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    slide(window, index, "Radius", 4, 2);
    area = widget_area(window, index);
    g_autoptr(GBytes) returned = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(moved, returned));
    widget_click(window, index, "Reset");
    g_autoptr(GBytes) reset = mesh_pixels(area, 480);
    g_assert_true(g_bytes_equal(home, reset));
    widget_scale(window, index, "Radius", 2);
}

static void m9_producers(void)
{
    IocWindow *window = open_window("tests/fixtures/m9-producers.ipynb");
    const char *fallbacks[] = { "jl-prose", "r-string", "r-words", "r-vector", "r-matrix", "r-frame", NULL };
    guint rendered = 0, rejected = 0;
    g_autoptr(GBytes) rank = NULL;
    for (guint i = 0; i < ioc_notebook_count(window->book); i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        if (!ioc_cell_output_count(cell))
            continue;
        const char *id = ioc_cell_id(cell);
        yyjson_val *data = yyjson_obj_get(yyjson_arr_get_first(ioc_cell_outputs(cell)), "data");
        if (!yyjson_obj_get(data, "text/latex")) {
            g_assert_null(image_child(window, i, 0));
            continue;
        }
        WAIT_UNTIL(image_child(window, i, 0));
        GtkWidget *child = image_child(window, i, 0);
        if (g_strv_contains(fallbacks, id)) {
            if (g_str_equal(id, "r-matrix") || g_str_equal(id, "r-frame")) {
                g_assert_true(GTK_IS_BOX(child));
                GtkWidget *link = gtk_widget_get_last_child(child);
                g_assert_true(GTK_IS_BUTTON(link));
                g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(link)), ==, "View Table");
                child = gtk_widget_get_first_child(child);
            }
            g_assert_true(GTK_IS_LABEL(child));
            /* Julia embeds ANSI colour escapes in its plain representation. */
            const char *expected = g_str_equal(id, "jl-prose") ? "  A formula: x^2" :
                                   yyjson_get_str(yyjson_obj_get(data, "text/plain"));
            g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(child)), ==, expected);
            rejected++;
        } else {
            g_assert_true(GTK_IS_PICTURE(child));
            g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(child)), ==,
                            yyjson_get_str(yyjson_obj_get(data, "text/latex")));
            if (g_str_equal(id, "py-bundle"))
                rank = pixels(texture_at(window, i, 0));
            if (g_str_equal(id, "r-rank")) {
                g_autoptr(GBytes) other = pixels(texture_at(window, i, 0));
                g_assert_true(g_bytes_equal(rank, other));
            }
            rendered++;
        }
    }
    g_assert_cmpuint(rendered, ==, 14);
    g_assert_cmpuint(rejected, ==, 6);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void m9_notebook(void)
{
    gint64 start = g_get_monotonic_time();
    IocWindow *window = open_window(g_getenv("IOC_M9_NOTEBOOK"));
    g_autoptr(GPtrArray) saved = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    for (guint i = 0; i < ioc_notebook_count(window->book); i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        if (!ioc_cell_output_count(cell))
            continue;
        yyjson_val *data = yyjson_obj_get(yyjson_arr_get_first(ioc_cell_outputs(cell)), "data");
        if (yyjson_obj_get(data, "text/latex")) {
            WAIT_UNTIL(texture_at(window, i, 0));
            g_ptr_array_add(saved, pixels(texture_at(window, i, 0)));
        }
    }
    g_assert_cmpuint(saved->len, ==, 13);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_test_message("Offline through 13 decoded formulas: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    if (!kernel) {
        gtk_window_destroy(GTK_WINDOW(window));
        return;
    }
    start = g_get_monotonic_time();
    m7_run_all(window, 23, 17);
    guint n = 0;
    for (guint i = 0; i < ioc_notebook_count(window->book); i++) {
        IocCell *cell = ioc_notebook_cell(window->book, i);
        if (!g_str_equal(ioc_cell_kind(cell), "code"))
            continue;
        g_assert_cmpuint(ioc_cell_output_count(cell), ==, 1);
        yyjson_val *data = yyjson_obj_get(yyjson_arr_get_first(ioc_cell_outputs(cell)), "data");
        g_assert_nonnull(yyjson_obj_get(data, "text/plain"));
        if (!yyjson_obj_get(data, "text/latex")) {
            g_assert_null(image_child(window, i, 0));
            continue;
        }
        WAIT_UNTIL(texture_at(window, i, 0));
        g_autoptr(GBytes) live = pixels(texture_at(window, i, 0));
        g_assert_cmpuint(n, <, saved->len);
        g_assert_true(g_bytes_equal(live, g_ptr_array_index(saved, n)));
        n++;
    }
    g_assert_cmpuint(n, ==, saved->len);
    g_assert_cmpstr(preview(window, 18), ==, "Plus");
    g_test_message("Start kernel and Run All through 13 matching textures: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    m7_stop(window);
}

static GdkTexture *m10_column(GtkWidget *box, const char *first, const char *second)
{
    GtkWidget *top = gtk_widget_get_first_child(box);
    panel_texture(top, first);
    GtkWidget *middle = gtk_widget_get_next_sibling(top);
    panel_texture(middle, second);
    GtkWidget *plot = gtk_widget_get_next_sibling(middle);
    g_assert_true(plot == gtk_widget_get_last_child(box));
    return panel_texture(plot, NULL);
}

/* Both formulas and the graph must switch during the same main-loop turn. */
static gboolean m10_sine_changed(GtkWidget *box, GdkTexture *initial)
{
    gboolean changed = panel_texture(gtk_widget_get_last_child(box), NULL) != initial;
    m10_column(box, changed ? "$$3 \\cdot \\cos(3 \\cdot x)$$" : "$$\\cos(x)$$",
               changed ? "$$-\\frac{\\cos(3 \\cdot x)}{3}$$" : "$$-\\cos(x)$$");
    return changed;
}

static void m10_radio_last(IocWindow *window, guint index, const char *name, const char *label)
{
    GtkWidget *group = widget_input(window, index, name);
    g_assert_true(GTK_IS_BOX(group));
    GtkCheckButton *radio = GTK_CHECK_BUTTON(gtk_widget_get_last_child(group));
    g_assert_cmpstr(gtk_check_button_get_label(radio), ==, label);
    g_assert_false(gtk_check_button_get_active(radio));
    gtk_check_button_set_active(radio, TRUE);
    wait_widgets(window);
    g_assert_true(gtk_check_button_get_active(radio));
}

static void m10_numeric_choices(IocWindow *window, const char *path)
{
    /* Continue in the same licensed session, after the history check. */
    g_autoptr(IocNotebook) demo = ioc_notebook_open(path, NULL);
    g_assert_nonnull(demo);
    guint base = ioc_notebook_count(window->book);
    const guint cells[] = { 2, 4, 6 };
    for (guint i = 0; i < G_N_ELEMENTS(cells); i++) {
        IocCell *cell = ioc_notebook_cell(demo, cells[i]);
        g_assert_cmpstr(ioc_cell_kind(cell), ==, "code");
        ioc_editor_focus(window, base + i - 1);
        add_code(window, ioc_cell_source(cell)->str);
        m7_run(window, base + i, 9 + i);
        check_widget_view(window, base + i, 0, "execute_result");
    }
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    m10_choose_second(window, base, "a", "-3", "-0.5");
    panel_texture(widget_result(window, base), "$$y = -0.5 \\cdot x^{2}$$");
    guint wave = base + 1, order = base + 2;
    g_autoptr(GBytes) unit = widget_pixels(window, wave, NULL);
    m10_radio_last(window, wave, "Amplitude", "Double");
    g_autoptr(GBytes) doubled = widget_pixels(window, wave, NULL);
    g_assert_false(g_bytes_equal(unit, doubled));
    slide(window, wave, "Frequency", 1, 3);
    g_autoptr(GBytes) changed = widget_pixels(window, wave, NULL);
    g_assert_false(g_bytes_equal(doubled, changed));
    g_assert_cmpstr(widget_text(window, order), ==, "24");
    GtkDropDown *menu = m10_dropdown(widget_input(window, order, "Quantity"), 1, "Dozen");
    gtk_drop_down_set_selected(menu, 2);
    wait_widgets(window);
    m10_dropdown(GTK_WIDGET(menu), 2, "Two dozen");
    slide(window, order, "Unit price", 2, 2.5);
    m10_radio_last(window, order, "Delivery", "Courier");
    g_assert_cmpstr(widget_text(window, order), ==, "24");
    widget_click(window, order, "Update");
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, order), ==, "67.5");
    check_unchanged(window, before);
    g_test_message("Numeric choices: -0.5, mixed wave, manual total 24 → 67.5");
}

static void m10_notebook(void)
{
    enum { WAVE = 1, D = 4, CUBE = 5, SINE = 7, CUBIC = 8, INTEGRAL = 10, CHOICE = 12 };
    IocWindow *window = open_window(g_getenv("IOC_M10_NOTEBOOK"));
    g_autofree char *sine = g_strdup(preview(window, SINE));
    g_autofree char *cubic = g_strdup(preview(window, CUBIC));
    g_assert_nonnull(strstr(sine, "Antiderivative: -Cos[x]"));
    g_assert_nonnull(strstr(cubic, "Plot: (x - 3)^3"));
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    m7_run_all(window, CHOICE, 7);
    const guint panels[] = { WAVE, D, CUBE, SINE, CUBIC, INTEGRAL, CHOICE };
    for (guint i = 0; i < G_N_ELEMENTS(panels); i++)
        check_widget_view(window, panels[i], 0, "execute_result");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    g_autoptr(GBytes) wave = widget_pixels(window, WAVE, NULL);
    slide(window, WAVE, "Amplitude", 1, 2);
    slide(window, WAVE, "Frequency", 1, 3);
    slide(window, WAVE, "Phase", 0, 1);
    g_autoptr(GBytes) shifted = widget_pixels(window, WAVE, NULL);
    g_assert_false(g_bytes_equal(wave, shifted));
    slide(window, D, "a", -10, 3);
    slide(window, CUBE, "a", -10, 0);
    slide(window, INTEGRAL, "a", 1, 3);
    panel_texture(widget_result(window, D), "$$3 \\cdot \\cos(3 \\cdot x)$$");
    panel_texture(widget_result(window, CUBE), "$$x^{3}$$");
    panel_texture(widget_result(window, INTEGRAL), "$$-\\frac{\\cos(3 \\cdot x)}{3}$$");
    GtkWidget *box = widget_output(window, SINE);
    g_autoptr(GdkTexture) initial = g_object_ref(m10_column(box, "$$\\cos(x)$$", "$$-\\cos(x)$$"));
    gint64 start = g_get_monotonic_time();
    gtk_range_set_value(widget_scale(window, SINE, "a", 1), 3);
    WAIT_UNTIL(m10_sine_changed(box, initial) && !ioc_widgets_pending(window->widgets));
    g_test_message("Sine 1 → 3 through three ready records: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    g_autoptr(GBytes) one = pixels(initial);
    g_autoptr(GBytes) three = pixels(panel_texture(gtk_widget_get_last_child(box), NULL));
    g_assert_false(g_bytes_equal(one, three));
    slide(window, CUBIC, "a", -3, 0);
    GtkWidget *poly = widget_output(window, CUBIC);
    g_autoptr(GBytes) zero = pixels(m10_column(poly, "$$0$$", "$$x^{3}$$"));
    slide(window, CUBIC, "a", 0, 3);
    g_autoptr(GBytes) plus = pixels(m10_column(poly, "$$9$$", "$$27 + 27 \\cdot x + 9 \\cdot x^{2} + x^{3}$$"));
    g_assert_false(g_bytes_equal(zero, plus));
    g_assert_true(m10_sine_changed(box, initial));

    GtkDropDown *menu = m10_dropdown(widget_input(window, CHOICE, "f"), 0, "Sin");
    g_autoptr(GBytes) sin_curve = widget_pixels(window, CHOICE, NULL);
    gtk_drop_down_set_selected(menu, 1);
    WAIT_UNTIL(ioc_widgets_busy(window->widgets));
    gtk_drop_down_set_selected(menu, 2);
    wait_widgets(window);
    m10_dropdown(GTK_WIDGET(menu), 2, "Tan");
    g_autoptr(GBytes) tangent = widget_pixels(window, CHOICE, NULL);
    g_assert_false(g_bytes_equal(sin_curve, tangent));
    gtk_drop_down_set_selected(menu, 3); /* This producer requires a selection. */
    wait_widgets(window);
    m10_dropdown(GTK_WIDGET(menu), 2, "Tan");
    g_autoptr(GBytes) restored = widget_pixels(window, CHOICE, NULL);
    g_assert_true(g_bytes_equal(tangent, restored));
    check_unchanged(window, before);

    g_autofree char *dir = g_dir_make_tmp("iocaste-m10-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "live.ipynb", NULL);
    g_autoptr(IocNotebook) copy = ioc_notebook_snapshot(window->book);
    g_assert_true(ioc_notebook_save_as(copy, path, NULL));
    ioc_editor_focus(window, CHOICE);
    add_code(window, "{Head[%], $Line}");
    m7_run(window, CHOICE + 1, 8);
    g_assert_cmpstr(preview(window, CHOICE + 1), ==, "{Manipulate, 8}");
    if (g_getenv("IOC_M10_CHOICES"))
        m10_numeric_choices(window, g_getenv("IOC_M10_CHOICES"));
    m7_stop(window);

    IocWindow *offline = open_window(path);
    g_assert_cmpint(offline->phase, ==, IOC_OFF);
    g_assert_cmpstr(preview(offline, SINE), ==, sine);
    g_assert_cmpstr(preview(offline, CUBIC), ==, cubic);
    g_assert_null(widget_part(output_box(offline, CHOICE), GTK_TYPE_DROP_DOWN, NULL));
    g_assert_null(widget_part(output_box(offline, SINE), GTK_TYPE_SCALE, NULL));
    g_autofree char *html = ioc_report_html(copy, FALSE, NULL);
    g_assert_nonnull(html);
    g_assert_nonnull(strstr(html, sine));
    g_assert_nonnull(strstr(html, cubic));
    g_assert_null(strstr(html, "model_id"));
    check_unchanged(offline, before);
    gtk_window_destroy(GTK_WINDOW(offline));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void m8_notebook(void)
{
    enum { WAVES = 2, CURVE = 4, POLAR = 6, NUMBER = 8, EQUATION = 10, TORUS = 12, HISTORY = 14 };
    IocWindow *window = open_window(g_getenv("IOC_M8_NOTEBOOK"));
    WAIT_UNTIL(texture_at(window, WAVES, 0) && texture_at(window, EQUATION, 0));
    g_assert_null(widget_part(output_box(window, WAVES), GTK_TYPE_SCALE, NULL));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_autoptr(GBytes) offline = pixels(texture_at(window, EQUATION, 0));
    m7_run_all(window, HISTORY, 7);
    g_assert_cmpstr(preview(window, HISTORY), ==, "{Manipulate, 7}");
    for (guint i = WAVES; i <= TORUS; i += 2)
        check_widget_view(window, i, 0, "execute_result");
    g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
    g_autoptr(GBytes) initial = widget_pixels(window, WAVES, NULL);
    gint64 start = g_get_monotonic_time();
    slide(window, WAVES, "Sine", 1, 4);
    g_autoptr(GBytes) sine = widget_pixels(window, WAVES, NULL);
    g_test_message("Two-curve slider through decoded SVG: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    g_assert_false(g_bytes_equal(initial, sine));
    slide(window, WAVES, "Cosine", 2, 3);
    g_autoptr(GBytes) both = widget_pixels(window, WAVES, NULL);
    g_assert_false(g_bytes_equal(sine, both));
    /* Sweep back through a known endpoint while the kernel and SVG decoder
     * are still working. The previous picture must stay visible throughout. */
    slide(window, WAVES, "Sine", 4, 1);
    g_autoptr(GBytes) low = widget_pixels(window, WAVES, NULL);
    g_assert_false(g_bytes_equal(both, low));
    guint replacements = 0;
    GtkWidget *shown = widget_result(window, WAVES);
    gint64 last = g_get_monotonic_time();
    for (guint i = 0; i < 30; i++) {
        WAIT_UNTIL(g_get_monotonic_time() - last >= 20000);
        last = g_get_monotonic_time();
        GtkWidget *current = widget_result(window, WAVES);
        g_assert_nonnull(widget_part(current, GTK_TYPE_PICTURE, NULL));
        replacements += current != shown;
        shown = current;
        gtk_range_set_value(widget_scale(window, WAVES, "Sine", 1 + i / 10.), 1 + (i + 1) / 10.);
    }
    wait_widgets(window);
    g_autoptr(GBytes) final = widget_pixels(window, WAVES, NULL);
    g_assert_true(g_bytes_equal(both, final));
    g_test_message("Sweep: %u intermediate SVG replacements, final image %.1f ms after last edit",
                   replacements, (g_get_monotonic_time() - last) / 1000.);
    g_autoptr(GBytes) curve = widget_pixels(window, CURVE, NULL);
    slide(window, CURVE, "Ratio", 2, 3);
    g_autoptr(GBytes) changed = widget_pixels(window, CURVE, NULL);
    g_assert_false(g_bytes_equal(curve, changed));
    g_autoptr(GBytes) polar = widget_pixels(window, POLAR, NULL);
    slide(window, POLAR, "Lobes", 2, 5);
    g_autoptr(GBytes) waiting = widget_pixels(window, POLAR, NULL);
    g_assert_true(g_bytes_equal(polar, waiting));
    widget_click(window, POLAR, "Update");
    wait_widgets(window);
    g_autoptr(GBytes) lobes = widget_pixels(window, POLAR, NULL);
    g_assert_false(g_bytes_equal(polar, lobes));

    g_assert_cmpstr(widget_text(window, NUMBER), ==, "1");
    last = g_get_monotonic_time();
    for (guint i = 0; i < 80; i++) {
        WAIT_UNTIL(g_get_monotonic_time() - last >= 5000);
        last = g_get_monotonic_time();
        gtk_range_set_value(widget_scale(window, NUMBER, "Radicand", 1 + i / 10.), 1 + (i + 1) / 10.);
    }
    wait_widgets(window);
    g_assert_cmpstr(widget_text(window, NUMBER), ==, "3");
    g_test_message("Continuous scalar final value %.1f ms after last edit", (g_get_monotonic_time() - last) / 1000.);
    slide(window, NUMBER, "Radicand", 9, -1);
    g_assert_nonnull(strstr(widget_text(window, NUMBER), "EvaluationError"));
    slide(window, NUMBER, "Radicand", -1, 0);
    g_assert_cmpstr(widget_text(window, NUMBER), ==, "0");
    slide(window, NUMBER, "Radicand", 0, 4);
    g_assert_cmpstr(widget_text(window, NUMBER), ==, "2");

    g_autoptr(GBytes) formula = widget_pixels(window, EQUATION, "$$y = 2 \\cdot x^{2} + 1$$");
    g_assert_true(g_bytes_equal(formula, offline));
    start = g_get_monotonic_time();
    slide(window, EQUATION, "Coefficient", 2, 3);
    slide(window, EQUATION, "Offset", 1, -2);
    g_autoptr(GBytes) updated = widget_pixels(window, EQUATION, "$$y = 3 \\cdot x^{2} - 2$$");
    g_assert_false(g_bytes_equal(formula, updated));
    g_test_message("Two parameter edits through typeset equation: %.1f ms", (g_get_monotonic_time() - start) / 1000.);
    if (gdk_display_prepare_gl(gdk_display_get_default(), NULL))
        m8_torus(window, TORUS);
    else
        g_test_message("No GL display: checking torus bundle only");
    check_unchanged(window, before);
    action(window, "win.shutdown");
    GtkWidget *picture;
    WAIT_UNTIL(window->phase == IOC_OFF && (picture = widget_part(output_box(window, EQUATION), GTK_TYPE_PICTURE, NULL)));
    g_assert_null(widget_part(output_box(window, WAVES), GTK_TYPE_SCALE, NULL));
    g_autoptr(GBytes) restored = pixels(GDK_TEXTURE(gtk_picture_get_paintable(GTK_PICTURE(picture))));
    g_assert_true(g_bytes_equal(offline, restored));
    check_unchanged(window, before);
    gtk_window_destroy(GTK_WINDOW(window));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_autoptr(AdwApplication) application = adw_application_new(IOC_APP_ID, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    if (g_getenv("IOC_LOAD_FIXTURES")) {
        g_test_add_func("/probe/load", load_probe);
        return g_test_run();
    }
    kernel = g_getenv("IOC_LIVE_KERNEL");
    if (kernel && !*kernel)
        kernel = NULL;
    if (g_getenv("M5_REPLACE") && g_strcmp0(kernel, "python3") == 0) {
        g_test_add_func("/probe/replacements", replacement_probe);
        return g_test_run();
    }
    if (g_getenv("M6_PICKER")) {
        g_test_add_func("/m6/export-dialog", export_dialog);
        return g_test_run();
    }
    if (g_getenv("M4_NOTEBOOK") || live_probe("M4_LIVE")) {
        g_test_add_func("/m4/overlays", line_overlays);
        g_test_add_func("/m4/dense-path", dense_path);
        g_test_add_func("/m4/scenes", scene_controls);
        if (g_getenv("M4_NOTEBOOK"))
            g_test_add_func("/m4/notebook", overlay_notebook);
        return g_test_run();
    }
    if (g_getenv("M3_NOTEBOOK")) {
        g_test_add_func("/m3/notebook", m3_notebook);
        return g_test_run();
    }
    if (g_getenv("M25_NOTEBOOK")) {
        g_test_add_func("/m25/animation", m25_animation);
        return g_test_run();
    }
    if (g_getenv("M1_DIR")) {
        g_test_add_func("/m1/baseline", m1_baseline);
        return g_test_run();
    }
    if (kernel && g_getenv("IOC_M10_NOTEBOOK")) {
        g_test_add_func("/m10/notebook", m10_notebook);
        return g_test_run();
    }
    if (g_getenv("IOC_M9_NOTEBOOK")) {
        g_test_add_func("/m9/notebook", m9_notebook);
        return g_test_run();
    }
    if (kernel && g_getenv("IOC_M8_NOTEBOOK")) {
        g_test_add_func("/m8/notebook", m8_notebook);
        return g_test_run();
    }
    if (kernel && g_strcmp0(g_getenv("IOC_M7"), "1") == 0) {
        if (g_str_has_prefix(kernel, "python")) {
            g_test_add_func("/m7/python", m7_python);
            g_test_add_func("/m7/continuous-python", m7_continuous_python);
            g_test_add_func("/m7/python-lifecycle", m7_python_lifecycle);
            g_test_add_func("/m7/python-interrupt-batch", m7_python_interrupt_batch);
            g_test_add_func("/m7/python-fallbacks", m7_python_fallbacks);
            g_test_add_func("/m7/python-capture", m7_python_capture);
            g_test_add_func("/m7/python-registry", m7_python_registry);
            g_test_add_func("/m7/python-reading", m7_python_reading);
            g_test_add_func("/m7/python-queued-value", m7_python_queued_value);
            g_test_add_func("/m10/python-panel", m10_python_panel);
            g_test_add_func("/m10/python-pair", m10_python_pair);
            g_test_add_func("/m10/python-interact", m10_python_interact);
            g_test_add_func("/m10/python-selection", m10_python_selection);
            g_test_add_func("/m10/python-queued-index", m10_queued_index);
            g_test_add_func("/m10/python-selection-repair", m10_selection_repair);
            g_test_add_func("/m10/python-text-barriers", m10_text_barriers);
            g_test_add_func("/m10/python-choices", m10_python_choices);
            g_test_add_func("/m10/python-capture", m10_python_capture);
            if (g_strcmp0(g_getenv("IOC_M10_SCIENCE"), "1") == 0) {
                g_test_add_func("/m10/python-lab", m10_python_lab);
                g_test_add_func("/m10/python-palette", m10_python_palette);
            }
            if (g_getenv("IOC_M7_PROFILE"))
                g_test_add_func("/m7/profile", m7_profile);
        } else if (g_str_has_prefix(kernel, "julia")) {
            g_test_add_func("/m7/julia", m7_julia);
        } else if (g_str_equal(kernel, "ir") || g_str_equal(kernel, "rkernel")) {
            g_test_add_func("/m7/r-static", m7_r);
        } else if (g_str_equal(kernel, "lysithea")) {
            g_test_add_func("/m7/wolfram", m7_wolfram);
            g_test_add_func("/m7/wolfram-3d", m7_wolfram_3d);
        } else {
            g_error("No M7 suite for %s", kernel);
        }
        return g_test_run();
    }
    if (kernel) {
        g_test_add_func("/live/smoke", smoke);
        if (g_str_equal(kernel, "python3") || g_str_equal(kernel, "lysithea"))
            g_test_add_func("/live/assistance", assistance);
        if (g_str_equal(kernel, "python3")) {
            g_test_add_func("/live/python-assistance-stale", python_assistance_stale);
            g_test_add_func("/live/python-graphics", python_graphics);
            g_test_add_func("/live/python-math", python_math);
            g_test_add_func("/live/python-markdown", python_markdown);
            g_test_add_func("/live/python-lifecycle", python_lifecycle);
            g_test_add_func("/live/python-displays", python_displays);
            g_test_add_func("/live/python-save-running", python_save_running);
            g_test_add_func("/live/python-failure", python_failure);
            g_test_add_func("/live/python-idle-exit", python_idle_exit);
            g_test_add_func("/live/python-restart", python_restart);
            g_test_add_func("/live/python-windows", python_windows);
            g_test_add_func("/live/python-responsiveness", python_responsiveness);
        }
        return g_test_run();
    }
    g_test_add_func("/gui/offline-outputs", offline_outputs);
    g_test_add_func("/gui/offline-driver", offline_driver);
    g_test_add_func("/gui/output-marker", output_marker);
    g_test_add_func("/gui/cell-keys", cell_keys);
    g_test_add_func("/gui/saved-widget-state", m7_saved);
    g_test_add_func("/gui/clear-all", clear_all);
    g_test_add_func("/gui/saved-graphics", saved_graphics);
    g_test_add_func("/gui/m3-fallback", m3_fallback);
    g_test_add_func("/gui/saved-animation", saved_animation);
    g_test_add_func("/gui/image-fallbacks", image_fallbacks);
    g_test_add_func("/gui/grouped-graphics", grouped_graphics);
    g_test_add_func("/gui/grouped-fallback", grouped_fallback);
    g_test_add_func("/gui/grouped-refresh", grouped_refresh);
    g_test_add_data_func("/gui/preview-shorten", GINT_TO_POINTER(TRUE), preview_budget);
    g_test_add_data_func("/gui/preview-lengthen", GINT_TO_POINTER(FALSE), preview_budget);
    g_test_add_func("/gui/replacing-graphics", replacing_graphics);
    g_test_add_func("/gui/long-output", long_output);
    g_test_add_func("/gui/missing-kernel", missing_kernel);
    g_test_add_func("/gui/language-hints", language_hints);
    g_test_add_func("/gui/about", about);
    g_test_add_func("/gui/editing", editing);
    g_test_add_func("/gui/markdown-formatting", markdown_formatting);
    g_test_add_func("/gui/markdown-safety", markdown_safety);
    g_test_add_func("/gui/markdown-math", markdown_math);
    g_test_add_func("/gui/markdown-display-math", markdown_display_math);
    g_test_add_func("/gui/math-positions", math_positions);
    g_test_add_func("/gui/math-zoom", math_zoom);
    g_test_add_func("/gui/math-fallbacks", math_fallbacks);
    g_test_add_func("/gui/math-notation", math_notation);
    g_test_add_func("/gui/math-variables", math_variables);
    g_test_add_func("/gui/math-producers", m9_producers);
    g_test_add_func("/gui/markdown-limits", markdown_limits);
    g_test_add_func("/gui/markdown-preview", markdown_preview);
    g_test_add_func("/gui/markdown-insert", markdown_insert);
    g_test_add_func("/gui/markdown-attachments", markdown_attachments);
    g_test_add_func("/gui/markdown-delete", markdown_delete);
    g_test_add_func("/gui/offline-assistance", offline_assistance);
    g_test_add_func("/gui/delete-and-close", delete_and_close);
    g_test_add_func("/gui/save-and-reopen", save_and_reopen);
    g_test_add_func("/gui/save-race", save_race);
    g_test_add_func("/gui/failed-save", failed_save);
    g_test_add_func("/gui/clean-save-conflict", clean_save_conflict);
    g_test_add_func("/gui/save/lost-original", lost_original);
    g_test_add_func("/gui/save/unverifiable-original", unverifiable_original);
    g_test_add_data_func("/gui/save/read-only-conflict", NULL, read_only_conflict);
    g_test_add_data_func("/gui/save/refused-busy", GINT_TO_POINTER(1), read_only_conflict);
    g_test_add_func("/gui/save/leave-draft", leave_draft);
    g_test_add_func("/gui/save/discard-retry", discard_retry);
    g_test_add_func("/gui/save/blocked-save", blocked_save);
    g_test_add_func("/gui/save/competing-windows", competing_windows);
    g_test_add_func("/gui/delayed-edit", delayed_edit);
    g_test_add_func("/gui/delayed-open", delayed_open);
    g_test_add_func("/gui/recovery/checkpoint", recovery_checkpoint);
    g_test_add_func("/gui/recovery/copy", recovery_copy);
    g_test_add_func("/gui/recovery/warning", recovery_warning);
    g_test_add_func("/gui/recovery/quota", recovery_quota);
    g_test_add_func("/gui/failed-open", failed_open);
    g_test_add_func("/gui/cancel-picker", cancel_picker);
    g_test_add_func("/gui/read-only", read_only);
    g_test_add_func("/gui/progressive", progressive);
    return g_test_run();
}
