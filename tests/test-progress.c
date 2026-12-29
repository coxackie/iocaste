/* python3 -B tests/broadway.py [--live python3] build/w6-a/test-progress */
#include "window.h"
#include "quick-bar.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND; \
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
        g_error("win.%s disabled in phase %d at cell %u", name, w->phase, w->selected);
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
}

static GtkWidget *card(IocWindow *w, guint index)
{
    g_assert_cmpuint(index, <, w->rows->len);
    return g_ptr_array_index(w->rows, index);
}

static const char *label(GtkWidget *card, const char *key)
{
    GtkLabel *widget = g_object_get_data(G_OBJECT(card), key);
    return widget ? gtk_label_get_text(widget) : NULL;
}

static GtkOverlay *slot(GtkWidget *card)
{
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    GtkWidget *rail = g_object_get_data(G_OBJECT(card), "input-rail");
    GtkWidget *row = gtk_widget_get_parent(input);
    GtkWidget *first = gtk_widget_get_first_child(row);
    g_assert_true(GTK_IS_OVERLAY(first));
    g_assert_true(gtk_widget_get_next_sibling(first) == rail);
    g_assert_true(gtk_widget_get_next_sibling(rail) == input);
    return GTK_OVERLAY(first);
}

static GtkWidget *mark(GtkWidget *card)
{
    GtkOverlay *overlay = slot(card);
    GtkWidget *last = gtk_widget_get_last_child(GTK_WIDGET(overlay));
    return last == gtk_overlay_get_child(overlay) ? NULL : last;
}

static void queued(GtkWidget *card)
{
    GtkWidget *clock = mark(card);
    g_assert_true(GTK_IS_IMAGE(clock));
    g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(clock)), ==, "preferences-system-time-symbolic");
    g_assert_cmpstr(label(card, "status"), ==, "Queued");
}

static gboolean starting(IocWindow *w)
{
    GtkWidget *selector = gtk_menu_button_get_child(GTK_MENU_BUTTON(w->kernel_button));
    g_assert_true(GTK_IS_LABEL(gtk_widget_get_last_child(selector)));
    GtkWidget *spinner = gtk_widget_get_first_child(gtk_widget_get_first_child(selector));
    g_assert_true(ADW_IS_SPINNER(spinner));
    return gtk_widget_get_visible(spinner);
}

static void focused(IocWindow *w, guint index)
{
    g_assert_cmpuint(w->selected, ==, index);
    g_assert_cmpuint(w->anchor, ==, index);
    g_assert_true(gtk_widget_get_visible(card(w, index)));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), card(w, index)));
}

static void edit(IocWindow *w, guint index, const char *text)
{
    GtkTextView *view = GTK_TEXT_VIEW(ioc_editor_input(w, index));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), text, -1);
}

static IocWindow *open_book(IocNotebook *book)
{
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(gtk_widget_get_mapped(GTK_WIDGET(w)) && !w->build_source && enabled(w, "kernel"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_false(enabled(w, "go-running"));
    g_assert_false(enabled(w, "go-failed"));
    return w;
}

static IocWindow *python(IocNotebook *book)
{
    IocWindow *w = open_book(book);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", "python3"));
    g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, "python3");
    return w;
}

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static void idle(IocWindow *w)
{
    WAIT(ioc_execution_idle_session(w) || dialog(w));
    if (dialog(w))
        g_error("Unexpected dialog: %s", adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(w))));
    g_assert_false(enabled(w, "go-running"));
    g_assert_false(starting(w));
    g_assert_cmpstr(adw_window_title_get_subtitle(w->title), ==, "Idle");
}

static void finish(IocWindow *w)
{
    action(w, "shutdown");
    WAIT(w->phase == IOC_OFF);
    g_assert_false(enabled(w, "go-running"));
    g_assert_false(enabled(w, "go-failed"));
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void kernel_choices(void)
{
    const char *ids[] = { "ioc-single", "ioc-a", "ioc-b", "ioc-one", "ioc-two", "ioc-version" };
    const char *names[] = { "Sample 3 (Backend)", "Shared (Test)", "Shared (Test)",
                            "Example (One)", "Example (Two)", "Example (Test) 1.13" };
    const char *expected[] = { "Sample 3", "Shared (Test) · ioc-a", "Shared (Test) · ioc-b",
                               "Example (One)", "Example (Two)", "Example (Test) 1.13" };
    g_autofree char *dir = g_build_filename(g_getenv("JUPYTER_PATH"), "kernels", NULL);
    for (guint i = 0; i < G_N_ELEMENTS(ids); i++) {
        g_autofree char *folder = g_build_filename(dir, ids[i], NULL);
        g_autofree char *path = g_build_filename(folder, "kernel.json", NULL);
        g_autofree char *json = g_strdup_printf("{\"argv\":[\"not-started\"],\"language\":\"test\","
                                               "\"display_name\":\"%s\"}", names[i]);
        g_assert_cmpint(g_mkdir_with_parents(folder, 0700), ==, 0);
        g_assert_true(g_file_set_contents(path, json, -1, NULL));
    }
    IocWindow *w = open_book(ioc_notebook_new());
    GMenuModel *menu = gtk_menu_button_get_menu_model(GTK_MENU_BUTTON(w->kernel_button));
    GtkWidget *selector = gtk_menu_button_get_child(GTK_MENU_BUTTON(w->kernel_button));
    GtkLabel *selected = GTK_LABEL(gtk_widget_get_last_child(selector));
    guint found = 0;
    for (int i = 0; i < g_menu_model_get_n_items(menu); i++) {
        g_autoptr(GMenuModel) choices = g_menu_model_get_item_link(menu, i, G_MENU_LINK_SECTION);
        if (!choices)
            continue;
        for (int j = 0; j < g_menu_model_get_n_items(choices); j++) {
            g_autofree char *id = NULL, *title = NULL;
            if (!g_menu_model_get_item_attribute(choices, j, G_MENU_ATTRIBUTE_TARGET, "s", &id))
                continue;
            for (guint k = 0; k < G_N_ELEMENTS(ids); k++) {
                if (!g_str_equal(id, ids[k]))
                    continue;
                g_assert_true(g_menu_model_get_item_attribute(choices, j, G_MENU_ATTRIBUTE_LABEL, "s", &title));
                g_assert_cmpstr(title, ==, expected[k]);
                g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", id));
                g_assert_cmpstr(gtk_label_get_text(selected), ==, expected[k]);
                g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, id);
                const char *tip = gtk_widget_get_tooltip_text(w->kernel_button);
                g_assert_nonnull(strstr(tip, names[k]));
                g_assert_nonnull(strstr(tip, id));
                g_autofree char *json = ioc_notebook_serialize(w->book, NULL);
                g_assert_nonnull(strstr(json, names[k]));
                found |= 1u << k;
            }
        }
    }
    g_assert_cmpuint(found, ==, (1u << G_N_ELEMENTS(ids)) - 1);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", ""));
    g_assert_cmpstr(gtk_label_get_text(selected), ==, "Select Kernel");
    g_assert_null(strstr(gtk_widget_get_tooltip_text(w->kernel_button), "ioc-"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
    for (guint i = 0; i < G_N_ELEMENTS(ids); i++) {
        g_autofree char *folder = g_build_filename(dir, ids[i], NULL);
        g_autofree char *path = g_build_filename(folder, "kernel.json", NULL);
        g_remove(path);
        g_rmdir(folder);
    }
    g_rmdir(dir);
}

static void offline(void)
{
    IocNotebook *book = ioc_notebook_new();
    guint64 count = 7;
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), &count,
        "[{\"output_type\":\"error\",\"ename\":\"Failure\",\"evalue\":\"saved\",\"traceback\":[]}]", NULL));
    g_assert_nonnull(ioc_notebook_insert(book, 1, "code"));
    IocWindow *w = open_book(book);
    g_assert_null(label(card(w, 0), "elapsed"));
    g_assert_false(starting(w));
    GtkWidget *first = card(w, 0);
    GtkOverlay *overlay = slot(first);
    GtkWidget *button = gtk_overlay_get_child(overlay);
    g_assert_true(GTK_IS_BUTTON(button));
    g_assert_true(gtk_widget_has_css_class(button, "cell-run"));
    g_assert_true(gtk_widget_get_visible(button));
    g_assert_false(gtk_widget_get_focus_on_click(button));
    g_assert_false(gtk_widget_is_sensitive(button));
    g_assert_true(gtk_widget_get_has_tooltip(button));
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Run Cell");
    g_assert_null(mark(first));
    int shown, hidden;
    gtk_widget_measure(GTK_WIDGET(overlay), GTK_ORIENTATION_HORIZONTAL, -1, &shown, NULL, NULL, NULL);
    ioc_editor_focus(w, 1);
    g_assert_false(gtk_widget_get_visible(button));
    gtk_widget_measure(GTK_WIDGET(overlay), GTK_ORIENTATION_HORIZONTAL, -1, &hidden, NULL, NULL, NULL);
    g_assert_cmpint(shown, ==, hidden);
    gtk_widget_add_css_class(first, "cell-hover");
    g_assert_true(gtk_widget_get_visible(button));
    g_signal_emit_by_name(button, "clicked");  /* No available kernel. */
    focused(w, 1);
    action(w, "reading");
    g_assert_false(gtk_widget_get_visible(button));
    action(w, "reading");
    gtk_widget_remove_css_class(first, "cell-hover");
    g_assert_false(gtk_widget_get_visible(button));
    g_action_group_activate_action(G_ACTION_GROUP(w), "go-failed", NULL);
    g_action_group_activate_action(G_ACTION_GROUP(w), "go-running", NULL);
    focused(w, 1);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void saved_count(void)
{
    IocNotebook *book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_cell(book, 0);
    guint64 count = 1000;
    g_assert_true(ioc_cell_set_source(cell, "x = 4", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, &count, "[]", NULL));
    IocWindow *w = open_book(book);
    GtkWidget *setup = card(w, 0);
    g_assert_cmpstr(label(setup, "status"), ==, "");
    g_assert_null(g_object_get_data(G_OBJECT(setup), "output-source"));
    edit(w, 0, "x = 5");
    g_assert_cmpstr(label(setup, "status"), ==, "Count from earlier source");
    g_assert_cmpstr(label(setup, "prompt"), ==, "[1000]");
    edit(w, 0, "x = 4");
    g_assert_cmpstr(label(setup, "status"), ==, "");
    action(w, "clear");
    edit(w, 0, "x = 5");
    g_assert_cmpstr(label(setup, "status"), ==, "");
    g_assert_false(ioc_cell_execution_count(cell, &count));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void folded(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 0, "markdown"), "# Batch", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 1), "import time; time.sleep(2); 40", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 2, "code"), "1 / 0", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 3, "code"), "41", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 4, "markdown"), "# Next", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 5, "code"), "42", -1, NULL));
    IocWindow *w = python(book);
    GtkWidget *slow = card(w, 1), *error = card(w, 2), *skipped = card(w, 3);
    action(w, "fold-section");
    action(w, "run-section");
    g_assert_cmpint(w->phase, ==, IOC_STARTING);
    g_assert_true(starting(w));
    g_assert_false(gtk_widget_get_visible(slow));
    queued(slow);
    queued(error);
    g_assert_null(label(slow, "elapsed"));
    g_assert_true(gtk_widget_get_has_tooltip(GTK_WIDGET(w->title)));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(w->title));
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GObject) controller = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_CLICK(controller))
            g_signal_emit_by_name(controller, "released", 1, 1., 1.);
    }
    focused(w, 1);

    /* Move the future failure and then the active request. Neither the
     * execution order nor the two jumps should follow their old indices. */
    ioc_editor_focus(w, 2);
    action(w, "move-down");
    WAIT(w->phase == IOC_BUSY);
    ioc_editor_focus(w, 1);
    action(w, "move-down");
    g_assert_true(card(w, 1) == skipped && card(w, 2) == slow && card(w, 3) == error);
    action(w, "fold-section");
    action(w, "go-running");
    focused(w, 2);
    action(w, "fold-section");
    ioc_editor_focus(w, 5);
    action(w, "run");  /* An independent batch survives the error. */
    guint64 revision = ioc_notebook_revision(book);
    g_assert_cmpstr(label(slow, "elapsed"), ==, "0 s");
    WAIT(g_strcmp0(label(slow, "elapsed"), "0 s"));
    g_assert_nonnull(label(slow, "elapsed"));
    g_assert_cmpstr(label(slow, "status"), ==, "Running…");
    g_assert_true(ADW_IS_SPINNER(mark(slow)));
    g_assert_false(starting(w));
    queued(skipped);
    gtk_test_accessible_assert_property(slow, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                        "No execution count, 0 outputs, Running…");
    g_assert_nonnull(strstr(adw_window_title_get_subtitle(w->title), label(slow, "elapsed")));
    g_assert_nonnull(strstr(adw_window_title_get_subtitle(w->title), "3 queued"));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_null(label(error, "elapsed"));
    focused(w, 5);
    idle(w);
    g_assert_false(gtk_widget_get_has_tooltip(GTK_WIDGET(w->title)));
    focused(w, 5);
    g_assert_false(gtk_widget_get_visible(error));
    g_assert_cmpstr(label(skipped, "status"), ==, "Skipped");
    GtkButton *fold = g_object_get_data(G_OBJECT(card(w, 0)), "outline-expand");
    g_assert_cmpstr(gtk_button_get_label(fold), ==, "Show 3 folded cells · 1 failed");
    g_assert_null(label(skipped, "elapsed"));
    g_assert_null(mark(skipped));
    g_assert_null(mark(slow));
    g_assert_cmpstr(label(skipped, "input-rail"), ==, "[ ]");
    g_assert_cmpstr(label(card(w, 5), "input-rail"), ==, "[3]");
    action(w, "go-failed");
    focused(w, 3);
    g_assert_cmpstr(label(error, "input-rail"), ==, "[2]");
    g_assert_nonnull(label(error, "elapsed"));
    g_assert_true(g_str_has_suffix(label(slow, "elapsed"), " s"));
    g_assert_cmpfloat(g_strtod(label(slow, "elapsed"), NULL), >=, 2.0);
    g_assert_cmpstr(label(slow, "status"), ==, "");
    GtkWidget *status = g_object_get_data(G_OBJECT(slow), "status");
    g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(status)));
    GtkWidget *rail = g_object_get_data(G_OBJECT(slow), "input-rail");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(rail), ==, "Execution 1");
    GtkWidget *out = g_object_get_data(G_OBJECT(slow), "output-rail");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(out), ==, "1 output");
    gtk_test_accessible_assert_property(slow, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Execution 1, 1 output");

    action(w, "move-up");
    ioc_editor_focus(w, 5);
    action(w, "go-failed");
    focused(w, 2);
    edit(w, 2, "42");
    g_assert_cmpstr(label(error, "status"), ==, "Output from earlier source");
    g_assert_true(GTK_IS_IMAGE(mark(error)));
    g_assert_true(gtk_widget_has_css_class(mark(error), "error"));
    g_assert_false(gtk_widget_get_can_target(mark(error)));
    GtkWidget *retry = gtk_overlay_get_child(slot(error));
    g_assert_true(gtk_widget_is_visible(retry) && gtk_widget_is_sensitive(retry));
    g_signal_emit_by_name(retry, "clicked");
    g_assert_true(ADW_IS_SPINNER(mark(error)));
    g_assert_false(enabled(w, "go-failed"));
    idle(w);
    g_assert_false(enabled(w, "go-failed"));
    g_assert_cmpstr(label(error, "status"), ==, "");
    g_assert_null(mark(error));
    action(w, "clear");
    g_assert_null(label(error, "elapsed"));
    finish(w);
}

static GtkWidget *find_text(GtkWidget *widget, const char *text)
{
    if ((GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), text)) ||
        (GTK_IS_LABEL(widget) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text)))
        return widget;
    for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *match = find_text(c, text);
        if (match)
            return match;
    }
    return NULL;
}

static void outcomes(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 0, "markdown"), "# Batch", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 1), "x = 1", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 2, "code"), "1 // x", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 3, "code"), "print(x)", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 4, "code"), "saved = x", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 5, "markdown"), "# Next", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 6, "code"), "42", -1, NULL));
    IocWindow *w = python(book);
    action(w, "run-section");
    idle(w);
    GtkWidget *failed = card(w, 2), *plot = card(w, 3), *setup = card(w, 4);
    GtkWidget *output = g_object_get_data(G_OBJECT(failed), "output");
    g_autofree char *before = ioc_cell_outputs_json(ioc_notebook_cell(book, 3));
    ioc_editor_focus(w, 2);
    action(w, "toggle-outputs");
    edit(w, 1, "x = 0");
    action(w, "fold-section");
    action(w, "run-section");
    ioc_editor_focus(w, 6);
    action(w, "run");
    idle(w);
    focused(w, 6);
    g_assert_false(gtk_widget_get_visible(failed));
    g_assert_false(gtk_widget_is_visible(output));
    g_assert_nonnull(find_text(GTK_WIDGET(w->overlay), "Failed at 3 · 2 skipped"));
    g_assert_cmpstr(label(card(w, 6), "input-rail"), ==, "[7]");
    g_assert_cmpstr(label(plot, "input-rail"), ==, "[3]");
    g_assert_cmpstr(label(setup, "input-rail"), ==, "[4]");
    g_autofree char *after = ioc_cell_outputs_json(ioc_notebook_cell(book, 3));
    g_assert_cmpstr(after, ==, before);
    g_assert_cmpstr(label(plot, "status"), ==, "Skipped · Previous output");
    g_assert_cmpstr(label(setup, "status"), ==, "Skipped · Previous execution");
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_null(strstr(json, "run-skipped"));
    guint64 revision = ioc_notebook_revision(book);
    GtkWidget *jump = find_text(GTK_WIDGET(w->overlay), "Go to Cell");
    g_assert_true(GTK_IS_BUTTON(jump));
    g_signal_emit_by_name(jump, "clicked");
    focused(w, 2);
    g_assert_true(gtk_widget_is_visible(output));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_cmpint(w->phase, ==, IOC_IDLE);
    action(w, "toggle-outputs");
    action(w, "go-back");
    focused(w, 6);
    action(w, "go-failed");
    focused(w, 2);
    g_assert_true(gtk_widget_is_visible(output));
    ioc_editor_focus(w, 3);
    action(w, "run");
    g_assert_nonnull(g_object_get_data(G_OBJECT(plot), "run-skipped"));
    g_assert_cmpstr(label(plot, "status"), ==, "Running…");
    idle(w);
    g_assert_null(g_object_get_data(G_OBJECT(plot), "run-skipped"));
    g_assert_cmpstr(label(plot, "status"), ==, "");
    ioc_editor_focus(w, 4);
    action(w, "clear");
    g_assert_null(g_object_get_data(G_OBJECT(setup), "run-skipped"));
    g_assert_cmpstr(label(setup, "status"), ==, "");
    finish(w);
}

static gboolean keep_toast(GSignalInvocationHint *hint, guint n, const GValue *values, gpointer data)
{
    (void)hint;
    (void)n;
    AdwToast **toast = data;
    *toast = g_value_dup_object(values);
    return FALSE;
}

static void invalidate(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_nonnull(ioc_notebook_insert(book, 1, "code"));
    IocWindow *w = python(book);
    edit(w, 0, "1 / 0");
    edit(w, 1, "2 / 0");
    action(w, "run");
    ioc_editor_focus(w, 1);
    action(w, "run");
    idle(w);
    ioc_editor_focus(w, 0);
    action(w, "reading");
    action(w, "go-failed");
    focused(w, 1);
    action(w, "reading");
    g_autoptr(AdwToast) retired_toast = NULL;
    g_signal_add_emission_hook(g_signal_lookup("dismissed", ADW_TYPE_TOAST), 0, keep_toast, &retired_toast, NULL);
    action(w, "clear-selected");
    g_assert_nonnull(retired_toast);
    g_assert_cmpstr(adw_toast_get_title(retired_toast), ==, "Failed at 2 · 0 skipped");
    g_assert_false(enabled(w, "go-failed"));
    g_assert_null(label(card(w, 1), "elapsed"));
    g_assert_null(mark(card(w, 1)));
    g_assert_true(GTK_IS_IMAGE(mark(card(w, 0))));
    g_assert_nonnull(label(card(w, 0), "elapsed"));

    /* The error reply arrives after a replacement has already been queued
     * for the same card. It must not leave a stale failure target. */
    action(w, "run");
    edit(w, 1, "42");
    action(w, "run");
    idle(w);
    g_assert_cmpstr(label(card(w, 1), "input-rail"), ==, "[4]");
    g_assert_null(mark(card(w, 1)));
    g_assert_false(enabled(w, "go-failed"));

    ioc_editor_focus(w, 0);
    action(w, "run");
    idle(w);
    g_assert_true(enabled(w, "go-failed"));
    ioc_editor_focus(w, 1);
    g_signal_emit_by_name(retired_toast, "button-clicked");
    focused(w, 1);
    action(w, "move-up");
    focused(w, 0);
    g_assert_nonnull(find_text(GTK_WIDGET(w->overlay), "Failed at 2 · 0 skipped"));
    GtkWidget *jump = find_text(GTK_WIDGET(w->overlay), "Go to Cell");
    g_assert_true(GTK_IS_BUTTON(jump));
    g_signal_emit_by_name(jump, "clicked");
    focused(w, 1);
    action(w, "move-up");
    g_autoptr(GtkWidget) retired = g_object_ref(card(w, 0));
    action(w, "delete");
    WAIT(dialog(w));
    const char *text = adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog(w)), "delete");
    GtkWidget *button = find_text(GTK_WIDGET(dialog(w)), text);
    g_assert_nonnull(button);
    g_signal_emit_by_name(button, "clicked");
    WAIT(!dialog(w));
    g_assert_cmpuint(w->rows->len, ==, 1);
    g_assert_false(enabled(w, "go-failed"));
    action(w, "undo-cells");
    g_assert_true(card(w, 0) != retired);
    g_assert_false(enabled(w, "go-failed"));
    g_assert_null(label(card(w, 0), "elapsed"));
    finish(w);
}

static void nested_failures(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 0, "markdown"), "# Outer", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 1, "markdown"), "## Inner", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 2), "1 / 0", -1, NULL));
    IocWindow *w = python(book);
    ioc_editor_focus(w, 1);
    action(w, "fold-section");
    ioc_editor_focus(w, 0);
    action(w, "fold-section");
    GtkButton *outer = g_object_get_data(G_OBJECT(card(w, 0)), "outline-expand");
    GtkButton *inner = g_object_get_data(G_OBJECT(card(w, 1)), "outline-expand");
    for (guint i = 0; i < 2; i++) {
        edit(w, 2, "1 / 0");
        action(w, "run-section");
        idle(w);
        focused(w, 0);
        g_assert_cmpstr(gtk_button_get_label(outer), ==, "Show 2 folded cells · 1 failed");
        g_assert_cmpstr(gtk_button_get_label(inner), ==, "Show 1 folded cell · 1 failed");
        if (!i) {
            edit(w, 2, "42");
            action(w, "run-section");
            idle(w);
        } else {
            action(w, "clear-all");
            WAIT(dialog(w));
            const char *text = adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog(w)), "clear");
            g_signal_emit_by_name(find_text(GTK_WIDGET(dialog(w)), text), "clicked");
            WAIT(!dialog(w));
        }
        g_assert_cmpstr(gtk_button_get_label(outer), ==, "Show 2 folded cells");
        g_assert_cmpstr(gtk_button_get_label(inner), ==, "Show 1 folded cell");
        g_assert_false(gtk_widget_get_visible(card(w, 2)));
    }
    finish(w);
}

static void skipped_retry(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_nonnull(ioc_notebook_insert(book, 1, "code"));
    IocWindow *w = python(book);
    GtkWidget *retry = card(w, 1);
    edit(w, 1, "1 / 0");
    ioc_editor_focus(w, 1);
    action(w, "run");
    idle(w);
    g_autofree char *elapsed = g_strdup(label(retry, "elapsed"));
    g_assert_nonnull(elapsed);
    edit(w, 1, "42");
    edit(w, 0, "import time\ntry:\n    print('ready', flush=True)\n    time.sleep(30)\nexcept KeyboardInterrupt: pass");
    ioc_editor_focus(w, 0);
    action(w, "run-all");
    queued(retry);
    GtkWidget *caption = g_object_get_data(G_OBJECT(retry), "elapsed");
    g_assert_false(caption && gtk_widget_get_visible(caption));
    g_assert_false(enabled(w, "go-failed"));
    WAIT(enabled(w, "toggle-outputs"));
    GtkWidget *trash = gtk_widget_get_last_child(w->quick_bar);
    g_assert_cmpstr(gtk_button_get_icon_name(GTK_BUTTON(trash)), ==, "user-trash-symbolic");
    w->hover_card = card(w, 0);
    ioc_quick_bar_update(w, TRUE);
    g_assert_false(gtk_widget_get_sensitive(trash));  /* Active, selected. */
    w->hover_card = retry;
    ioc_quick_bar_update(w, TRUE);
    g_assert_false(gtk_widget_get_sensitive(trash));  /* Queued, not selected. */
    action(w, "interrupt");
    idle(w);
    g_assert_true(gtk_widget_get_sensitive(trash));
    ioc_quick_bar_clear(w);
    g_assert_cmpstr(label(retry, "elapsed"), ==, elapsed);
    g_assert_true(gtk_widget_get_visible(g_object_get_data(G_OBJECT(retry), "elapsed")));
    g_assert_true(gtk_widget_has_css_class(mark(retry), "error"));
    g_assert_cmpstr(label(retry, "status"), ==, "Output from earlier source");
    g_assert_null(g_object_get_data(G_OBJECT(retry), "run-skipped"));
    action(w, "go-failed");
    focused(w, 1);

    /* A new error supersedes the navigation target, not the skipped result. */
    edit(w, 0, "2 / 0");
    action(w, "run-all");
    queued(retry);
    idle(w);
    g_assert_cmpstr(label(retry, "input-rail"), ==, "[1]");
    g_assert_cmpstr(label(retry, "status"), ==, "Skipped · Output from earlier source");
    g_assert_cmpstr(label(retry, "elapsed"), ==, elapsed);
    g_assert_true(gtk_widget_has_css_class(mark(retry), "error"));
    action(w, "go-failed");
    focused(w, 0);
    action(w, "clear");
    g_assert_false(enabled(w, "go-failed"));
    finish(w);
}

static void stream(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_nonnull(ioc_notebook_insert(book, 1, "code"));
    g_assert_nonnull(ioc_notebook_insert(book, 2, "raw"));
    IocWindow *w = python(book);
    edit(w, 0, "import time\nprint('first', flush=True)\ntime.sleep(1.5)\nprint('last')");
    ioc_editor_focus(w, 2);
    g_assert_false(enabled(w, "run"));
    GtkWidget *first = card(w, 0);
    GtkWidget *run = gtk_overlay_get_child(slot(first));
    g_signal_emit_by_name(run, "clicked");  /* A hidden button must not act. */
    focused(w, 2);
    gtk_widget_add_css_class(first, "cell-hover");
    g_assert_true(gtk_widget_is_visible(run) && gtk_widget_is_sensitive(run));
    g_signal_emit_by_name(run, "clicked");
    gtk_widget_remove_css_class(first, "cell-hover");
    focused(w, 0);
    queued(first);
    g_assert_false(gtk_widget_get_visible(run));
    WAIT(enabled(w, "toggle-outputs"));
    g_assert_cmpint(w->phase, ==, IOC_BUSY);
    GtkWidget *spinner = mark(first);
    g_assert_true(ADW_IS_SPINNER(spinner));
    g_assert_false(enabled(w, "output-options"));
    action(w, "toggle-outputs");
    GtkWidget *out = g_object_get_data(G_OBJECT(card(w, 0)), "output");
    g_assert_false(gtk_widget_is_visible(out));
    g_assert_true(mark(first) == spinner);
    idle(w);
    g_assert_null(mark(first));
    g_assert_true(gtk_widget_is_visible(run));
    g_assert_false(gtk_widget_is_visible(out));
    g_assert_true(enabled(w, "output-options"));
    action(w, "toggle-outputs");
    g_assert_true(gtk_widget_is_visible(out));
    g_autofree char *json = ioc_cell_outputs_json(ioc_notebook_cell(w->book, 0));
    g_assert_nonnull(strstr(json, "first"));
    g_assert_nonnull(strstr(json, "last"));

    ioc_editor_focus(w, 1);
    edit(w, 1, "print('ready', flush=True)\ntime.sleep(60)");
    action(w, "run");
    WAIT(enabled(w, "toggle-outputs"));
    GtkWidget *second = card(w, 1);
    g_assert_true(mark(second) == spinner);
    action(w, "run");  /* Discarding a repeat must not clear the active indicator. */
    g_assert_true(mark(second) == spinner);
    action(w, "reading");
    action(w, "interrupt");
    g_assert_cmpint(w->phase, ==, IOC_INTERRUPTING);
    g_assert_true(mark(second) == spinner);
    g_assert_cmpstr(label(second, "status"), ==, "Interrupting…");
    idle(w);
    g_assert_false(ADW_IS_SPINNER(mark(second)));
    g_assert_false(gtk_widget_get_visible(gtk_overlay_get_child(slot(second))));
    action(w, "reading");
    finish(w);
}

static void restart(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_nonnull(ioc_notebook_insert(book, 1, "code"));
    IocWindow *w = python(book);
    edit(w, 0, "1 / 0");
    action(w, "run");
    idle(w);
    ioc_editor_focus(w, 1);
    edit(w, 1, "import time; time.sleep(60); 1 / 0");
    action(w, "run");
    g_assert_true(enabled(w, "go-failed"));
    g_assert_true(enabled(w, "go-running"));
    GtkWidget *active = card(w, 1);
    g_assert_cmpstr(label(active, "elapsed"), ==, "0 s");
    WAIT(g_strcmp0(label(active, "elapsed"), "0 s"));
    action(w, "restart");
    g_assert_true(starting(w));
    g_assert_null(mark(active));
    g_assert_false(enabled(w, "go-running"));
    g_assert_false(enabled(w, "go-failed"));
    g_assert_null(label(active, "elapsed"));
    idle(w);
    g_assert_false(enabled(w, "go-failed"));
    edit(w, 1, "42");
    action(w, "run");
    idle(w);
    g_assert_cmpstr(label(active, "input-rail"), ==, "[1]");
    g_assert_false(enabled(w, "go-failed"));
    finish(w);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    g_autofree char *data = NULL;
    if (!g_getenv("IOC_LIVE_KERNEL")) {
        data = g_dir_make_tmp("iocaste-choices-XXXXXX", NULL);
        g_assert_nonnull(data);
        g_setenv("JUPYTER_PATH", data, TRUE);
        g_test_add_func("/progress/kernel-choices", kernel_choices);
    }
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/progress/offline", offline);
    g_test_add_func("/progress/saved-count", saved_count);
    if (g_strcmp0(g_getenv("IOC_LIVE_KERNEL"), "python3") == 0) {
        g_test_add_func("/progress/python-folded", folded);
        g_test_add_func("/progress/python-outcomes", outcomes);
        g_test_add_func("/progress/python-invalidate", invalidate);
        g_test_add_func("/progress/python-skipped-retry", skipped_retry);
        g_test_add_func("/progress/python-nested-failures", nested_failures);
        g_test_add_func("/progress/python-restart", restart);
        g_test_add_func("/progress/python-stream", stream);
    }
    int result = g_test_run();
    if (data)
        g_rmdir(data);
    return result;
}
