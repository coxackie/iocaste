/* Linked only into test-w5-recovery, the private editor driven by w5-run. */
#include "recovery.h"
#include <glib/gstdio.h>
#include <signal.h>
#include <unistd.h>

static AdwAlertDialog *alert(IocWindow *window)
{
    return ADW_ALERT_DIALOG(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(window)));
}

static gboolean click(GtkWidget *widget, const char *label)
{
    if (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label)) {
        g_signal_emit_by_name(widget, "clicked");
        return TRUE;
    }
    for (GtkWidget *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w))
        if (click(w, label))
            return TRUE;
    return FALSE;
}

static void respond(AdwAlertDialog *dialog, const char *response)
{
    const char *label = adw_alert_dialog_get_response_label(dialog, response);
    g_assert_nonnull(label);
    g_assert_true(click(GTK_WIDGET(dialog), label));
}

/* Only the probe links with --wrap=renameat2. Ignore draft publication and
 * the initial create-only Save As; cut the subsequent in-place Save. */
int __real_renameat2(int, const char *, int, const char *, unsigned);
int __wrap_renameat2(int from, const char *tmp, int to, const char *name, unsigned flags)
{
    const char *cut = g_getenv("W5_CUT");
    gboolean target = cut && !flags && g_str_equal(name, "original.ipynb");
    if (target && g_str_equal(cut, "before"))
        raise(SIGKILL);
    int result = __real_renameat2(from, tmp, to, name, flags);
    if (target && !result && g_str_equal(cut, "after"))
        raise(SIGKILL);
    return result;
}

static void crash(gpointer data)
{
    IocWindow *window = data;
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    g_assert_true(ioc_notebook_is_dirty(window->book));
    g_assert_null(alert(window));
    if (g_getenv("W5_CUT")) {
        ioc_window_save(window, NULL);
        return;
    }
    raise(SIGKILL); /* Only this editor, without close/dispose or a crash handler. */
}

/* w5-run bounds each editor launch, including GTK waits, inside Bubblewrap. */
#define WAIT(condition) do { while (!(condition)) g_main_context_iteration(NULL, TRUE); } while (0)

static gboolean exercise(gpointer data)
{
    const char *text = data;
    GtkApplication *app = GTK_APPLICATION(g_application_get_default());
    if (!app || !gtk_application_get_active_window(app))
        return G_SOURCE_CONTINUE;
    IocWindow *window = IOC_WINDOW(gtk_application_get_active_window(app));
    if (window->busy || window->build_source || !window->recovery || !gtk_widget_get_mapped(GTK_WIDGET(window)))
        return G_SOURCE_CONTINUE;
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_assert_cmpint(window->phase, ==, IOC_OFF);
    const char *origin = g_getenv("W5_ORIGINAL");
    guint last = origin ? 499 : 0;
    const char *seconds = g_getenv("W5_SECONDS");
    if (seconds) {
        g_assert_cmpuint(window->rows->len, ==, last + 1);
        ioc_editor_focus(window, last);
        GtkTextView *view = GTK_TEXT_VIEW(ioc_editor_input(window, last));
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
        if (origin) {
            gtk_text_buffer_set_text(buffer, "2 + 499x", -1);
            ioc_window_save(window, origin);
            WAIT(!window->busy);
        }
        g_assert_cmpstr(ioc_notebook_path(window->book), ==, origin);
        g_assert_false(ioc_window_needs_save(window));
        gtk_text_buffer_set_text(buffer, text, -1);
        g_assert_true(ioc_notebook_is_dirty(window->book));
        g_timeout_add_once(1000 * atoi(seconds), crash, window);
        return G_SOURCE_REMOVE;
    }

    WAIT(alert(window));
    const char *body = adw_alert_dialog_get_body(alert(window));
    g_assert_true(g_str_has_prefix(body, origin ? "original.ipynb" : "Untitled Notebook"));
    respond(alert(window), "recover");
    WAIT(!alert(window) && g_list_length(gtk_application_get_windows(app)) == 2);
    GList *windows = gtk_application_get_windows(app);
    IocWindow *copy = windows->data == window ? windows->next->data : windows->data;
    g_assert_true(copy->recovered);
    WAIT(!copy->build_source && gtk_widget_get_mapped(GTK_WIDGET(copy)));
    g_assert_cmpint(copy->phase, ==, IOC_OFF);
    g_assert_null(ioc_notebook_path(copy->book));
    g_assert_true(ioc_window_needs_save(copy));
    g_assert_false(ioc_recovery_can_reuse(copy));
    g_assert_cmpuint(copy->rows->len, ==, last + 1);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy->book, last))->str, ==, text);

    const char *edit = g_getenv("W5_REEDIT");
    if (edit) {
        const char *record = g_getenv("W5_RECORD");
        GStatBuf before, after;
        g_assert_cmpint(g_stat(record, &before), ==, 0);
        if (origin && g_file_test(origin, G_FILE_TEST_EXISTS)) {
            ioc_window_save(copy, origin); /* Occupied Save As must not rebase or retire the draft. */
            WAIT(!copy->busy && alert(copy));
            g_assert_cmpstr(adw_alert_dialog_get_heading(alert(copy)), ==, "Could Not Save Notebook");
            respond(alert(copy), "close");
            WAIT(!alert(copy));
            g_assert_true(copy->recovered);
            g_assert_null(ioc_notebook_path(copy->book));
            g_assert_true(ioc_window_needs_save(copy));
        }
        ioc_editor_focus(copy, last);
        GtkTextView *view = GTK_TEXT_VIEW(ioc_editor_input(copy, last));
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), edit, -1);
        WAIT(g_stat(record, &after) == 0 && after.st_ino != before.st_ino);
        crash(copy);
    }

    const char *destination = g_getenv("W5_SAVE_AS");
    if (destination) {
        ioc_window_save(copy, destination);
        WAIT(!copy->busy && ioc_recovery_can_reuse(copy));
        g_assert_false(ioc_window_needs_save(copy));
        g_assert_cmpstr(ioc_notebook_path(copy->book), ==, destination);
    }
    gtk_window_close(GTK_WINDOW(copy));
    if (!destination) {
        WAIT(alert(copy));
        g_assert_true(adw_alert_dialog_has_response(alert(copy), "save"));
        respond(alert(copy), "discard");
    }
    WAIT(g_list_length(gtk_application_get_windows(app)) == 1);
    gtk_window_close(GTK_WINDOW(window));
    return G_SOURCE_REMOVE;
}

__attribute__((constructor)) static void probe(void)
{
    const char *text = g_getenv("W5_TEXT");
    if (!text || g_strcmp0(g_getenv("XDG_RUNTIME_DIR"), "/run/user/0"))
        _exit(2);
    g_timeout_add(20, exercise, (gpointer)text);
}
