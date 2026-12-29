/* python3 -B tests/broadway.py [--live python3] build/w6-c/test-interaction */
#include "interaction.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static gboolean enabled(IocWindow *w, const char *name)
{
    g_assert_true(g_action_group_has_action(G_ACTION_GROUP(w), name));
    return g_action_group_get_action_enabled(G_ACTION_GROUP(w), name);
}

static void action(IocWindow *w, const char *name)
{
    if (!enabled(w, name))
        g_error("win.%s disabled in phase %d", name, w->phase);
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
}

static IocWindow *open_window(void)
{
    IocWindow *w = ioc_window_new(app, NULL);
    WAIT(gtk_widget_get_mapped(GTK_WIDGET(w)) && enabled(w, "kernel"));
    return w;
}

static void unused_input(CylleneSession *session, CylleneInput *input, CylleneInputEvent event, gpointer data)
{
    (void)session;
    (void)input;
    (void)event;
    (void)data;
    g_assert_not_reached();
}

static void check_policy(IocWindow *w, gboolean interactive)
{
    CylleneExecution options = {0};
    CylleneRunPolicy policy = ioc_interaction_policy(w, &options, unused_input);
    g_assert_cmpuint(policy.struct_size, ==, sizeof policy);
    g_assert_true(policy.on_input == (interactive ? unused_input : NULL));
    g_assert_cmpuint(policy.input_timeout_ms, ==, interactive ? 120000 : 0);
    g_assert_cmpuint(options.timeout_ms, ==, interactive ? 300000 : 0);
    g_assert_false(policy.no_history);
}

static void policy(void)
{
    IocWindow *w = open_window();
    IocWindow *other = open_window();
    check_policy(w, FALSE);
    g_assert_false(enabled(w, "history"));
    action(w, "allow-input");
    check_policy(w, TRUE);
    check_policy(other, FALSE);
    action(w, "reading");
    check_policy(w, FALSE);
    g_assert_false(enabled(w, "allow-input"));
    g_assert_false(enabled(w, "history"));
    action(w, "reading");
    check_policy(w, TRUE);
    ioc_editor_reset(w, ioc_notebook_new());
    check_policy(w, FALSE);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(other));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void masked(void)
{
    GtkSettings *settings = gtk_settings_get_default();
    g_object_set(settings, "gtk-entry-password-hint-timeout", 600u, NULL);
    g_assert_null(ioc_interaction_entry_new(TRUE));
    g_object_set(settings, "gtk-entry-password-hint-timeout", 0u, NULL);
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    GtkWidget *entry = ioc_interaction_entry_new(TRUE);
    g_assert_true(GTK_IS_PASSWORD_ENTRY(entry));
    gtk_window_set_child(window, entry);
    gtk_window_present(window);
    WAIT(gtk_widget_get_mapped(entry));
    GtkEditable *editable = GTK_EDITABLE(entry);
    GtkText *text = GTK_TEXT(gtk_editable_get_delegate(editable));
    g_assert_false(gtk_password_entry_get_show_peek_icon(GTK_PASSWORD_ENTRY(entry)));
    g_assert_true(GTK_IS_PASSWORD_ENTRY_BUFFER(gtk_text_get_buffer(text)));
    g_assert_false(gtk_editable_get_enable_undo(GTK_EDITABLE(text)));
    g_assert_true(gtk_text_get_input_hints(text) & GTK_INPUT_HINT_PRIVATE);
    g_assert_cmpint(gtk_text_get_input_purpose(text), ==, GTK_INPUT_PURPOSE_PASSWORD);
    GdkClipboard *clipboard = gtk_widget_get_clipboard(entry);
    GdkClipboard *primary = gtk_widget_get_primary_clipboard(entry);
    gdk_clipboard_set_text(clipboard, "unchanged");
    gdk_clipboard_set_text(primary, "unchanged");
    g_autoptr(GdkContentProvider) before = g_object_ref(gdk_clipboard_get_content(clipboard));
    g_autofree char *secret = g_uuid_string_random();
    gtk_editable_set_text(editable, secret);
    gtk_editable_select_region(editable, 0, -1);
    gtk_widget_activate_action(GTK_WIDGET(text), "misc.toggle-visibility", NULL);
    g_assert_false(gtk_text_get_visibility(text));
    gtk_widget_activate_action(GTK_WIDGET(text), "clipboard.copy", NULL);
    gtk_widget_activate_action(GTK_WIDGET(text), "clipboard.cut", NULL);
    g_assert_true(gdk_clipboard_get_content(clipboard) == before);
    g_assert_true(g_str_equal(gtk_editable_get_text(editable), secret));
    GdkContentProvider *selection = gdk_clipboard_get_content(primary);
    if (selection) {
        g_auto(GValue) value = G_VALUE_INIT;
        g_value_init(&value, G_TYPE_STRING);
        if (gdk_content_provider_get_value(selection, &value, NULL))
            g_assert_null(strstr(g_value_get_string(&value), secret));
    }
    GtkAccessibleTextInterface *iface = GTK_ACCESSIBLE_TEXT_GET_IFACE(text);
    g_autoptr(GBytes) bytes = iface->get_contents(GTK_ACCESSIBLE_TEXT(text), 0, G_MAXUINT);
    g_assert_null(memmem(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes), secret, strlen(secret)));
    gtk_editable_set_text(editable, "");
    gtk_widget_activate_action(GTK_WIDGET(text), "text.undo", NULL);
    g_assert_false(*gtk_editable_get_text(editable));
    gtk_window_destroy(window);
}

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static GtkWidget *find(GtkWidget *widget, GType type, const char *label)
{
    if (!widget)
        return NULL;
    if (g_type_is_a(G_OBJECT_TYPE(widget), type) && (!label ||
        (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label)) ||
        (GTK_IS_LABEL(widget) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), label))))
        return widget;
    for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *match = find(c, type, label);
        if (match)
            return match;
    }
    return NULL;
}

static GtkWidget *control(IocWindow *w, GType type, const char *label)
{
    return find(GTK_WIDGET(dialog(w)), type, label);
}

static GtkWidget *button(IocWindow *w, const char *name)
{
    GtkWidget *button = control(w, GTK_TYPE_BUTTON, name);
    g_assert_nonnull(button);
    return button;
}

static GtkTextBuffer *editor(IocWindow *w)
{
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, w->selected)));
}

static void run(IocWindow *w, const char *code)
{
    gtk_text_buffer_set_text(editor(w), code, -1);
    action(w, "run");
    g_assert_false(enabled(w, "history"));
}

static void idle(IocWindow *w, CylleneSession *session)
{
    WAIT(ioc_execution_idle_session(w) || w->phase == IOC_OFF);
    g_assert_true(ioc_execution_idle_session(w) == session);
    WAIT(!dialog(w));
}

static void output_contains(IocWindow *w, const char *marker)
{
    g_autofree char *out = ioc_cell_outputs_json(ioc_notebook_cell(w->book, 0));
    g_assert_nonnull(strstr(out, marker));
}

static void reply(GtkWidget *entry, const char *value)
{
    g_autoptr(GtkWidget) hold = g_object_ref(entry);
    gtk_editable_set_text(GTK_EDITABLE(entry), value);
    g_signal_emit_by_name(entry, "activate");
    g_assert_false(*gtk_editable_get_text(GTK_EDITABLE(entry)));
}

static void prompts(IocWindow *w, CylleneSession *session)
{
    run(w, "input('disabled')");
    idle(w, session);
    output_contains(w, "StdinNotImplementedError");
    g_assert_cmpuint(cyllene_session_observations(session), ==, 0);
    action(w, "allow-input");
    gtk_text_buffer_set_text(editor(w), "import getpass\nfirst = input('<b>literal</b>')\n"
        "empty = input('empty')\nsize = len(getpass.getpass('hidden'))\n(len(first), len(empty), size)", -1);
    action(w, "run-next");
    WAIT(control(w, GTK_TYPE_ENTRY, NULL));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_nonnull(control(w, GTK_TYPE_LABEL, "Kernel: python3 · Cell 1"));
    GtkWidget *prompt = control(w, GTK_TYPE_LABEL, "<b>literal</b>");
    g_assert_nonnull(prompt);
    g_assert_false(gtk_label_get_use_markup(GTK_LABEL(prompt)));
    g_assert_false(enabled(w, "history"));
    g_autoptr(GtkWidget) old = g_object_ref(control(w, GTK_TYPE_ENTRY, NULL));
    reply(old, "invalid\nline");
    g_assert_true(gtk_widget_get_sensitive(old));
    reply(old, "π🌱");
    WAIT(control(w, GTK_TYPE_LABEL, "empty"));
    g_signal_emit_by_name(old, "activate");
    reply(control(w, GTK_TYPE_ENTRY, NULL), "");
    WAIT(control(w, GTK_TYPE_PASSWORD_ENTRY, NULL));
    GtkWidget *entry = control(w, GTK_TYPE_PASSWORD_ENTRY, NULL);
    g_autofree char *secret = g_uuid_string_random();
    reply(entry, secret);
    idle(w, session);
    output_contains(w, "(2, 0, 36)");
    g_autofree char *json = ioc_notebook_serialize(w->book, NULL);
    g_assert_null(strstr(json, secret));
    g_assert_null(strstr(json, "π🌱"));
    g_assert_cmpuint(cyllene_session_observations(session), ==, CYLLENE_OBSERVED_INPUT | CYLLENE_OBSERVED_PASSWORD);
    ioc_editor_focus(w, 0);
}

typedef enum { DISMISS, READING, HIDE } CancelMethod;

static void cancellation(IocWindow *w, CylleneSession *session, CancelMethod method)
{
    run(w, "getpass.getpass('dismiss')");
    WAIT(control(w, GTK_TYPE_PASSWORD_ENTRY, NULL));
    g_autoptr(GtkWidget) entry = g_object_ref(control(w, GTK_TYPE_PASSWORD_ENTRY, NULL));
    g_autofree char *secret = g_uuid_string_random();
    gtk_editable_set_text(GTK_EDITABLE(entry), secret);
    gint64 start = g_get_monotonic_time();
    if (method == READING)
        action(w, "reading");
    else if (method == HIDE)
        gtk_widget_set_visible(GTK_WIDGET(w), FALSE);
    else
        adw_dialog_close(dialog(w));
    g_assert_false(*gtk_editable_get_text(GTK_EDITABLE(entry)));
    g_signal_emit_by_name(entry, "activate");
    idle(w, session);
    g_assert_cmpint(g_get_monotonic_time() - start, <, 6 * G_TIME_SPAN_SECOND);
    output_contains(w, "KeyboardInterrupt");
    g_autofree char *json = ioc_notebook_serialize(w->book, NULL);
    g_assert_null(strstr(json, secret));
    if (method == HIDE) {
        gtk_window_present(GTK_WINDOW(w));
        WAIT(gtk_widget_get_mapped(GTK_WIDGET(w)));
    } else if (method == READING) {
        g_assert_true(w->reading);
        g_assert_false(enabled(w, "history"));
        action(w, "reading");
    }
    run(w, "6 * 7");
    idle(w, session);
    output_contains(w, "42");
}

static void stop_queue(void)
{
    GMainContext *context = g_main_context_default();
    g_assert_true(g_main_context_acquire(context));
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 1, "code"), "score += 1", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 2, "code"), "score += 10", -1, NULL));
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)) && enabled(w, "kernel"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", "python3"));
    action(w, "allow-input");
    action(w, "start");
    WAIT(ioc_execution_idle_session(w));
    g_autoptr(CylleneSession) session = g_object_ref(ioc_execution_idle_session(w));
    GtkWidget *ask = g_ptr_array_index(w->rows, 0), *tail = g_ptr_array_index(w->rows, 1);
    GtkWidget *independent = g_ptr_array_index(w->rows, 2);
    g_autoptr(AdwDialog) old = NULL;
    enum { CAUGHT, UNCAUGHT, AUTOMATIC, LOST };
    for (int mode = CAUGHT; mode <= LOST; mode++) {
        const char *code = mode == UNCAUGHT ? "score = 0\ninput('Dummy only')" :
            mode == LOST ? "score = 0\ntry: input('Dummy only')\nexcept KeyboardInterrupt: import os; os._exit(1)" :
            "score = 0\ntry: input('Dummy only')\nexcept KeyboardInterrupt: print('caught')";
        ioc_editor_focus(w, 0);
        gtk_text_buffer_set_text(editor(w), code, -1);
        ioc_editor_select_range(w, 0, 1);
        action(w, "run-selected");
        ioc_editor_focus(w, 2);
        action(w, "run");
        WAIT(control(w, GTK_TYPE_ENTRY, NULL));
        if (old)
            g_signal_emit_by_name(old, "close-attempt");
        g_assert_true(ioc_execution_pending(w, tail));
        g_assert_true(ioc_execution_pending(w, independent));
        g_set_object(&old, dialog(w));
        if (mode == AUTOMATIC) {
            action(w, "reading");
            g_assert_cmpint(w->phase, ==, IOC_BUSY);
            g_assert_true(ioc_execution_pending(w, tail));
            g_assert_true(ioc_execution_pending(w, independent));
        } else {
            if (mode == CAUGHT)
                adw_dialog_close(dialog(w));
            else
                g_signal_emit_by_name(button(w, "_Interrupt and Stop Queue"), "clicked");
            g_assert_cmpint(w->phase, ==, IOC_INTERRUPTING);
            g_assert_false(ioc_execution_pending(w, tail));
            g_assert_false(ioc_execution_pending(w, independent));
            g_assert_null(g_object_get_data(G_OBJECT(tail), "run-skipped"));
            g_assert_false(enabled(w, "run"));
            g_assert_false(enabled(w, "interrupt"));
            g_assert_true(g_str_has_prefix(adw_window_title_get_subtitle(w->title), "Interrupting…"));
            GtkLabel *status = g_object_get_data(G_OBJECT(ask), "status");
            g_assert_cmpstr(gtk_label_get_text(status), ==, "Interrupting…");
        }
        if (mode == LOST) {
            WAIT(w->phase == IOC_OFF && ADW_IS_ALERT_DIALOG(dialog(w)));
            g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog(w))), ==, "Could Not Run Cell");
            adw_dialog_close(dialog(w));
            WAIT(!dialog(w));
            output_contains(w, "11"); /* Retain the previous committed result. */
            break;
        }
        idle(w, session);
        output_contains(w, mode == UNCAUGHT ? "KeyboardInterrupt" : "caught");
        g_assert_cmpint(enabled(w, "go-failed"), ==, mode == UNCAUGHT);
        if (mode == AUTOMATIC)
            action(w, "reading");
        ioc_editor_focus(w, 0);
        run(w, "print(score)");
        idle(w, session);
        yyjson_val *stream = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(book, 0)));
        g_assert_true(yyjson_equals_str(yyjson_obj_get(stream, "text"), mode == AUTOMATIC ? "11\n" : "0\n"));
    }
    ioc_editor_focus(w, 0);
    run(w, "6 * 7");
    WAIT(ioc_execution_idle_session(w));
    g_assert_true(ioc_execution_idle_session(w) != session);
    output_contains(w, "42");
    action(w, "shutdown");
    WAIT(w->phase == IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
    g_main_context_release(context);
}

static GtkDropDown *history(IocWindow *w)
{
    action(w, "history");
    g_assert_false(gtk_widget_get_sensitive(button(w, "_Insert")));
    g_signal_emit_by_name(button(w, "_Load Recent"), "clicked");
    GtkDropDown *choices = GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
    WAIT(gtk_widget_get_visible(GTK_WIDGET(choices)));
    g_assert_cmpuint(gtk_drop_down_get_selected(choices), ==, 0); /* Prompt, not history. */
    g_assert_false(gtk_widget_get_sensitive(button(w, "_Insert")));
    return choices;
}

static void recent(IocWindow *w, CylleneSession *session)
{
    action(w, "allow-input");
    const char *code = "# <b>literal</b>\n6 * 7";
    run(w, code);
    idle(w, session);
    action(w, "history");
    g_signal_emit_by_name(button(w, "_Cancel"), "clicked");
    WAIT(!dialog(w));
    g_assert_true(ioc_execution_idle_session(w) == session);
    g_assert_false(cyllene_session_observations(session) & CYLLENE_OBSERVED_HISTORY_TAIL);

    /* An outstanding finish must not populate the next view. */
    action(w, "history");
    g_signal_emit_by_name(button(w, "_Load Recent"), "clicked");
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    GtkTextBuffer *target = editor(w);
    gtk_text_buffer_set_text(target, "π-🍎", -1);
    GtkTextIter from, to;
    gtk_text_buffer_get_iter_at_offset(target, &from, 1);
    gtk_text_buffer_get_iter_at_offset(target, &to, 2);
    gtk_text_buffer_select_range(target, &from, &to);
    guint64 revision = ioc_notebook_revision(w->book);
    GtkDropDown *choices = history(w);
    g_assert_true(cyllene_session_observations(session) & CYLLENE_OBSERVED_HISTORY_TAIL);
    GListModel *model = gtk_drop_down_get_model(choices);
    gtk_drop_down_set_selected(choices, g_list_model_get_n_items(model) - 1);
    GtkTextView *preview = GTK_TEXT_VIEW(control(w, GTK_TYPE_TEXT_VIEW, NULL));
    g_assert_false(gtk_text_view_get_editable(preview));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(preview);
    gtk_text_buffer_get_bounds(buffer, &from, &to);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &from, &to, TRUE);
    g_assert_true(g_str_equal(text, code));
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    GtkWidget *insert = button(w, "_Insert");
    g_assert_true(gtk_widget_get_sensitive(insert));
    g_signal_emit_by_name(insert, "clicked");
    WAIT(!dialog(w));
    g_assert_true(ioc_execution_idle_session(w) == session);
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "π# <b>literal</b>\n6 * 7🍎");
    gtk_text_buffer_undo(target);
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "π-🍎");

    choices = history(w);
    gtk_drop_down_set_selected(choices, 1);
    g_autoptr(GtkWidget) stale = g_object_ref(button(w, "_Insert"));
    gtk_text_buffer_set_text(target, "changed", -1);
    WAIT(!dialog(w));
    g_signal_emit_by_name(stale, "clicked");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "changed");
    choices = history(w);
    gtk_drop_down_set_selected(choices, 1);
    g_autoptr(GtkWidget) previous = g_object_ref(button(w, "_Insert"));
    ioc_execution_stop(w, TRUE);
    WAIT(!dialog(w) && ioc_execution_idle_session(w) && ioc_execution_idle_session(w) != session);
    g_assert_cmpuint(cyllene_session_observations(ioc_execution_idle_session(w)), ==, 0);
    g_signal_emit_by_name(previous, "clicked");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "changed");
}

static void live(void)
{
    /* Directly emitted GTK signals run between iterations in this harness.
     * Real key/button handlers already own the submission context. */
    GMainContext *context = g_main_context_default();
    g_assert_true(g_main_context_acquire(context));
    IocWindow *w = open_window();
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", "python3"));
    g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, "python3");
    run(w, "str(get_ipython().history_manager.hist_file) == ':memory:'");
    WAIT(ioc_execution_idle_session(w));
    output_contains(w, "True"); /* Never request a real user's history. */
    g_autoptr(CylleneSession) session = g_object_ref(ioc_execution_idle_session(w));
    prompts(w, session);
    cancellation(w, session, DISMISS);
    cancellation(w, session, READING);
    cancellation(w, session, HIDE);
    /* A prompt arriving after the mode switch must never be presented. */
    run(w, "input('late')");
    action(w, "reading");
    idle(w, session);
    output_contains(w, "KeyboardInterrupt");
    action(w, "reading");
    recent(w, session);
    action(w, "allow-input");
    run(w, "import getpass\n_ = getpass.getpass('stop')");
    WAIT(control(w, GTK_TYPE_PASSWORD_ENTRY, NULL));
    g_autoptr(GtkWidget) entry = g_object_ref(control(w, GTK_TYPE_PASSWORD_ENTRY, NULL));
    gtk_editable_set_text(GTK_EDITABLE(entry), "not submitted");
    ioc_execution_stop(w, FALSE);
    g_assert_false(*gtk_editable_get_text(GTK_EDITABLE(entry)));
    WAIT(w->phase == IOC_OFF && !dialog(w));
    g_assert_false(enabled(w, "history"));
    gtk_window_destroy(GTK_WINDOW(w));
    g_main_context_release(context);
}

/* Broadway owns and removes this private directory. Use the installed spec,
 * not a temporary registration or the user's IPython startup/history files. */
static void private_profile(void)
{
    g_autofree char *dir = g_strdup(g_getenv("XDG_RUNTIME_DIR"));
    g_assert_nonnull(dir);
    g_assert_cmpstr(dir, ==, g_getenv("JUPYTER_RUNTIME_DIR"));
    g_autofree char *base = g_path_get_basename(dir);
    g_assert_true(g_str_has_prefix(base, "iocaste-display-"));
    g_autofree char *ipython = g_build_filename(dir, "ipython", NULL);
    g_autofree char *profile = g_build_filename(ipython, "profile_default", NULL);
    g_assert_cmpint(g_mkdir_with_parents(profile, 0700), ==, 0);
    g_autofree char *config = g_build_filename(profile, "ipython_config.py", NULL);
    g_assert_true(g_file_set_contents(config, "get_config().HistoryManager.hist_file = ':memory:'\n", -1, NULL));
    g_setenv("IPYTHONDIR", ipython, TRUE);
    g_setenv("JUPYTER_CONFIG_DIR", dir, TRUE);
    g_setenv("JUPYTER_DATA_DIR", dir, TRUE);
    g_setenv("HOME", dir, TRUE);
    g_setenv("PYTHONNOUSERSITE", "1", TRUE);
    g_setenv("PYTHONDONTWRITEBYTECODE", "1", TRUE);
    g_unsetenv("PYTHONPATH");
    g_unsetenv("JUPYTER_PATH");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    gboolean python = !g_strcmp0(g_getenv("IOC_LIVE_KERNEL"), "python3");
    if (python)
        private_profile();
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/interaction/policy", policy);
    g_test_add_func("/interaction/masked", masked);
    if (python) {
        g_test_add_func("/interaction/python", live);
        g_test_add_func("/interaction/python-stop-queue", stop_queue);
    }
    return g_test_run();
}
