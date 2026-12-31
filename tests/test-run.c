/* build/broadway [--live python3] build/test-run */
#include "window.h"
#include "gui-wait.h"
#include "stations.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT(condition) GUI_WAIT(condition, 30, #condition)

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

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static GtkWidget *find_button(GtkWidget *widget, const char *label)
{
    if (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label))
        return widget;
    for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *button = find_button(c, label);
        if (button)
            return button;
    }
    return NULL;
}

static void respond(IocWindow *w, const char *response)
{
    WAIT(dialog(w));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    const char *label = adw_alert_dialog_get_response_label(alert, response);
    g_assert_nonnull(label);
    GtkWidget *button = find_button(GTK_WIDGET(alert), label);
    g_assert_nonnull(button);
    g_signal_emit_by_name(button, "clicked");
    WAIT(!dialog(w));
}

static IocWindow *open_window(void)
{
    IocWindow *w = ioc_window_new(app, NULL);
    WAIT(gtk_widget_get_mapped(GTK_WIDGET(w)) && enabled(w, "kernel"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    return w;
}

static void python(IocWindow *w)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", "python3"));
    g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, "python3");
    g_assert_true(enabled(w, "start"));
}

static GtkWidget *card(IocWindow *w, guint i)
{
    return g_ptr_array_index(w->rows, i);
}

static IocCell *cell(IocWindow *w, guint i)
{
    return ioc_notebook_cell(w->book, i);
}

static void idle(IocWindow *w)
{
    WAIT(ioc_execution_idle_session(w) || dialog(w));
    if (dialog(w))
        g_error("Unexpected dialog: %s", adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(w))));
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));
}

static void finish(IocWindow *w)
{
    action(w, "shutdown");
    WAIT(w->phase == IOC_OFF);
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void edit(IocWindow *w, guint i, const char *text)
{
    GtkTextView *view = GTK_TEXT_VIEW(ioc_editor_input(w, i));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), text, -1);
    g_assert_cmpstr(ioc_cell_source(cell(w, i))->str, ==, text);
}

static void insert(IocWindow *w, const char *kind, const char *text)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.insert", "s", kind));
    edit(w, w->selected, text);
}

static void check_count(IocWindow *w, guint i, guint64 expected)
{
    guint64 count;
    if (!expected) {
        g_assert_false(ioc_cell_execution_count(cell(w, i), &count));
        g_assert_cmpuint(ioc_cell_output_count(cell(w, i)), ==, 0);
        return;
    }
    g_assert_true(ioc_cell_execution_count(cell(w, i), &count));
    g_assert_cmpuint(count, ==, expected);
}

static void check_result(IocWindow *w, guint i, guint64 count, const char *text)
{
    check_count(w, i, count);
    yyjson_val *output = yyjson_arr_get_first(ioc_cell_outputs(cell(w, i)));
    yyjson_val *data = yyjson_obj_get(output, "data");
    g_assert_cmpstr(yyjson_get_str(yyjson_obj_get(data, "text/plain")), ==, text);
}

static void check_insert(IocWindow *w, guint i, IocCell *following)
{
    g_assert_cmpuint(w->selected, ==, i);
    g_assert_cmpstr(ioc_cell_kind(cell(w, i)), ==, "code");
    g_assert_cmpuint(ioc_cell_source(cell(w, i))->len, ==, 0);
    check_count(w, i, 0);
    g_assert_true(cell(w, i + 1) == following);
}

static void local_insert(void)
{
    IocWindow *w = open_window();
    g_assert_false(enabled(w, "run-insert"));
    g_assert_false(enabled(w, "run-selected"));
    g_assert_false(enabled(w, "repeat-selected"));
    g_assert_false(enabled(w, "restart-run-all"));
    g_assert_false(enabled(w, "restart-run-through"));
    insert(w, "raw", "1 / 0");
    insert(w, "code", "leave me here");
    IocCell *following = cell(w, 2);
    ioc_editor_select_range(w, 2, 1);
    action(w, "run-insert");
    check_insert(w, 2, following);
    insert(w, "markdown", "# Preview");
    GtkWidget *preview = g_object_get_data(G_OBJECT(card(w, 3)), "markdown-preview");
    g_assert_false(gtk_widget_get_visible(preview));
    ioc_editor_select_range(w, 4, 3);
    action(w, "run-insert");
    g_assert_true(gtk_widget_get_visible(preview));
    check_insert(w, 4, following);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void sparse_clear(void)
{
    IocWindow *w = open_window();
    insert(w, "raw", "first note");
    insert(w, "code", "gap");
    insert(w, "markdown", "second note");
    insert(w, "code", "last");
    for (guint i = 0; i <= 4; i += 2) {
        guint64 count = i + 1;
        g_assert_true(ioc_cell_set_execution(cell(w, i), &count,
            "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"saved\"}]", NULL));
        ioc_results_show(card(w, i), cell(w, i), NULL);
    }
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 3, 1);
    g_assert_false(enabled(w, "clear-selected"));  /* Only the gap has code. */

    gtk_bitset_remove_all(set);
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 4);
    ioc_editor_select_set(w, set, 4, 4);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", ""));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    action(w, "clear-selected");
    check_count(w, 0, 0);
    check_count(w, 2, 3);
    g_assert_cmpuint(ioc_cell_output_count(cell(w, 2)), ==, 1);
    check_count(w, 4, 0);
    gtk_window_destroy(GTK_WINDOW(w));
}

static IocWindow *range_window(void)
{
    static const char json[] =
        "{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"10\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Parent\"},"
        "{\"cell_type\":\"code\",\"metadata\":{\"editable\":false},\"source\":\"20\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"## Child\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"30\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"1 / 0\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\" \\n\\t\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"code\",\"metadata\":{\"jupyter\":{\"source_hidden\":true}},\"source\":\"40\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"## Sibling\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"50\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"1 / 0\\u0000\",\"outputs\":[],\"execution_count\":null},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Next\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"60\",\"outputs\":[],\"execution_count\":null}]}";
    IocWindow *w = open_window();
    IocNotebook *book = ioc_notebook_parse(json, sizeof json - 1, NULL);
    g_assert_nonnull(book);
    ioc_editor_reset(w, book);
    return w;
}

static void range_eligibility(void)
{
    IocWindow *w = range_window();
    g_assert_cmpuint(ioc_execution_runnable_count(w, 0, 13), ==, 0);  /* No partial scope while loading. */
    WAIT(!w->build_source);
    g_assert_cmpuint(ioc_execution_runnable_count(w, 0, 13), ==, 6);
    g_assert_false(enabled(w, "run-selected"));  /* Runnable code but no kernel selected. */
    g_assert_cmpuint(ioc_execution_runnable_count(w, 5, 7), ==, 0);  /* Raw and blank. */
    g_assert_cmpuint(ioc_execution_runnable_count(w, 10, 11), ==, 0);  /* Embedded NUL. */
    g_assert_cmpuint(ioc_execution_runnable_count(w, 4, 4), ==, 0);
    g_assert_cmpuint(ioc_execution_runnable_count(w, 5, 4), ==, 0);
    g_assert_cmpuint(ioc_execution_runnable_count(w, 0, 14), ==, 0);
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(w, 7)));
    ioc_editor_focus(w, 1);
    action(w, "fold-section");
    ioc_editor_focus(w, 0);
    g_assert_cmpuint(ioc_execution_runnable_count(w, 1, 11), ==, 4);
    ioc_execution_run_range(w, 1, 11);  /* Countable even without a kernel. */
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_false(ioc_execution_pending(w, card(w, 2)));
    g_assert_false(gtk_widget_get_visible(card(w, 4)));
    g_assert_cmpuint(w->selected, ==, 0);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void selected_eligibility(gconstpointer data)
{
    g_autofree char *kernels = g_build_filename(data, "kernels", NULL);
    g_autofree char *folder = g_build_filename(kernels, "ioc-run", NULL);
    g_autofree char *spec = g_build_filename(folder, "kernel.json", NULL);
    g_assert_cmpint(g_mkdir_with_parents(folder, 0700), ==, 0);
    g_assert_true(g_file_set_contents(spec, "{\"argv\":[\"not-started\"],\"language\":\"test\","
                                         "\"display_name\":\"Run\"}", -1, NULL));
    IocWindow *w = range_window();
    g_remove(spec);
    g_rmdir(folder);
    g_rmdir(kernels);

    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.kernel", "s", "ioc-run"));
    g_assert_true(enabled(w, "start"));
    g_assert_false(enabled(w, "run-selected"));  /* Still loading. */
    WAIT(!w->build_source);
    g_assert_true(enabled(w, "run-selected"));
    ioc_editor_focus(w, 6);
    g_assert_true(enabled(w, "run"));  /* Single-cell execution accepts blank code. */
    g_assert_false(enabled(w, "run-selected"));
    ioc_editor_focus(w, 10);
    g_assert_false(enabled(w, "run-selected"));  /* Embedded NUL. */

    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 1, 3);
    g_assert_true(enabled(w, "run"));  /* Markdown preview. */
    g_assert_false(enabled(w, "run-selected"));  /* Only the gap has code. */
    gtk_bitset_add(set, 5);  /* Raw. */
    gtk_bitset_add(set, 6);
    gtk_bitset_add(set, 10);
    ioc_editor_select_set(w, set, 10, 3);
    g_assert_false(enabled(w, "run-selected"));
    edit(w, 6, "42");  /* Non-active member, without a selection or focus change. */
    g_assert_true(enabled(w, "run-selected"));
    edit(w, 6, "");
    g_assert_false(enabled(w, "run-selected"));
    edit(w, 4, "43");
    g_assert_false(enabled(w, "run-selected"));
    g_assert_true(gtk_bitset_equals(w->selection, set));

    gtk_bitset_add(set, 2);  /* Protected code still runs. */
    ioc_editor_select_set(w, set, 10, 3);
    g_assert_true(enabled(w, "run-selected"));
    gtk_bitset_add(set, 7);  /* Hidden source also belongs in the snapshot. */
    ioc_editor_select_set(w, set, 10, 3);
    g_assert_true(enabled(w, "run-selected"));
    action(w, "reading");
    g_assert_false(enabled(w, "run-selected"));
    action(w, "reading");
    w->phase = IOC_STARTING;  /* Queue the real snapshot without starting a kernel. */
    ioc_editor_select_set(w, set, 10, 2);
    action(w, "run");
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->anchor, ==, 10);
    g_assert_cmpuint(w->selected, ==, 2);
    g_assert_true(ioc_execution_pending(w, card(w, 2)));
    g_assert_false(ioc_execution_pending(w, card(w, 7)));
    g_assert_false(enabled(w, "repeat-selected"));
    action(w, "run-selected");
    g_assert_true(enabled(w, "repeat-selected"));
    g_assert_true(enabled(w, "run-selected"));  /* Pending blocks Clear, not another Run. */
    g_assert_false(enabled(w, "clear-selected"));
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_cmpint(ioc_execution_pending(w, card(w, i)), ==, i == 2 || i == 7);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void ranges(void)
{
    IocWindow *w = range_window();
    python(w);
    g_assert_false(enabled(w, "run-below"));
    ioc_execution_run_range(w, 0, 1);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    WAIT(!w->build_source);
    g_assert_false(enabled(w, "run-above"));
    g_assert_false(enabled(w, "run-section"));
    ioc_editor_focus(w, 6);
    g_assert_false(enabled(w, "run-selected"));
    g_assert_false(enabled(w, "repeat-selected"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    ioc_editor_focus(w, 10);
    g_assert_false(enabled(w, "run-insert"));
    g_assert_false(enabled(w, "run"));
    ioc_editor_focus(w, 2);
    action(w, "run-above");
    idle(w);
    check_result(w, 0, 1, "10");
    check_count(w, 2, 0);
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(ioc_editor_input(w, 2))));
    g_assert_false(enabled(w, "complete"));
    g_assert_true(enabled(w, "run"));

    ioc_editor_focus(w, 4);
    g_assert_true(enabled(w, "complete"));
    action(w, "run-section");
    idle(w);
    check_result(w, 4, 2, "30");
    check_result(w, 7, 3, "40");
    check_count(w, 2, 0);
    check_count(w, 9, 0);
    ioc_editor_focus(w, 1);
    action(w, "fold-section");
    g_assert_false(gtk_widget_get_visible(card(w, 7)));
    action(w, "run-section");
    idle(w);
    check_result(w, 2, 4, "20");
    check_count(w, 4, 5);
    check_count(w, 7, 6);
    check_count(w, 9, 7);
    check_count(w, 12, 0);
    g_assert_false(gtk_widget_get_visible(card(w, 7)));
    action(w, "unfold-all");
    ioc_editor_focus(w, 9);
    action(w, "run-below");
    idle(w);
    check_count(w, 7, 6);
    check_count(w, 9, 8);
    check_count(w, 12, 9);
    check_count(w, 6, 0);
    check_count(w, 10, 0);
    action(w, "run-selected");
    g_assert_false(enabled(w, "clear-selected"));
    idle(w);
    check_count(w, 9, 10);
    action(w, "clear-selected");
    check_count(w, 9, 0);
    check_count(w, 12, 9);

    ioc_editor_focus(w, 1);
    action(w, "fold-section");
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 12);
    ioc_editor_select_set(w, set, 12, 0);
    g_assert_false(enabled(w, "run-section"));
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
    GtkWidget *visited = w->visited;
    ioc_execution_run_range(w, 3, 9);  /* Nested scope hidden by its parent, excluding cell index 9. */
    g_assert_true(ioc_execution_pending(w, card(w, 4)));
    g_assert_true(ioc_execution_pending(w, card(w, 7)));
    g_assert_false(ioc_execution_pending(w, card(w, 9)));
    idle(w);
    check_result(w, 4, 11, "30");
    check_result(w, 7, 12, "40");
    action(w, "repeat-selected");  /* Still the earlier selection, not the named range. */
    idle(w);
    check_result(w, 9, 13, "50");
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->anchor, ==, 12);
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_true(w->visited == visited);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(w)) == focus);
    g_assert_false(gtk_widget_get_visible(card(w, 4)));
    g_assert_false(gtk_widget_get_visible(card(w, 9)));
    finish(w);
}

static void stations(void)
{
    g_autofree char *json = stations_json();
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(book);
    g_assert_cmpuint(ioc_notebook_count(book), ==, 100);
    IocWindow *w = open_window();
    ioc_editor_reset(w, book);
    WAIT(!w->build_source);
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(w, 13)));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(ioc_editor_input(w, 13))));
    g_assert_false(gtk_widget_is_visible(g_object_get_data(G_OBJECT(card(w, 20)), "output")));
    action(w, "run");
    idle(w);
    check_count(w, 0, 1);
    ioc_editor_focus(w, 78);
    action(w, "fold-section");
    g_assert_false(gtk_widget_get_visible(card(w, 86)));
    action(w, "run-section");
    idle(w);
    g_assert_false(gtk_widget_get_visible(card(w, 86)));
    guint64 original = 1, executed = 1;
    for (guint i = 1; i < 100; i++) {
        if (!g_str_equal(ioc_cell_kind(cell(w, i)), "code"))
            continue;
        original++;
        check_count(w, i, i >= 78 && i < 89 ? ++executed : original);
    }
    g_assert_cmpuint(executed, ==, 8);
    check_result(w, 81, 3, "55.0");
    check_result(w, 82, 4, "(43, 77)");
    g_assert_cmpuint(ioc_cell_output_count(cell(w, 87)), ==, 0);
    yyjson_val *stream = yyjson_arr_get_first(ioc_cell_outputs(cell(w, 86)));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(stream, "text"), "S08 peak: 77 cm\n"));
    yyjson_val *display = yyjson_arr_get_first(ioc_cell_outputs(cell(w, 84)));
    g_assert_nonnull(yyjson_obj_get(yyjson_obj_get(display, "data"), "image/svg+xml"));
    finish(w);
}

static void selected_range(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "1 / 0");
    insert(w, "code", "40");
    insert(w, "markdown", "1 / 0");
    insert(w, "code", "42");
    insert(w, "code", "1 / 0");
    ioc_editor_focus(w, 1);
    action(w, "extend-down");
    action(w, "extend-down");
    guint first, end;
    ioc_editor_selection(w, &first, &end);
    g_assert_cmpuint(first, ==, 1);
    g_assert_cmpuint(end, ==, 4);
    action(w, "run-selected");
    g_assert_false(enabled(w, "clear-selected"));
    g_assert_false(enabled(w, "cut-cells"));
    g_assert_false(enabled(w, "delete"));
    g_assert_false(enabled(w, "convert"));
    idle(w);
    check_count(w, 0, 0);
    check_result(w, 1, 1, "40");
    check_result(w, 3, 2, "42");
    check_count(w, 4, 0);
    action(w, "clear-selected");
    check_count(w, 1, 0);
    check_count(w, 3, 0);
    g_assert_true(enabled(w, "repeat-selected"));
    action(w, "shutdown");
    WAIT(w->phase == IOC_OFF);
    g_assert_true(enabled(w, "repeat-selected"));
    /* Even identical persisted cell IDs in a replacement document are not handles. */
    g_autofree char *json = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(json);
    IocNotebook *copy = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(copy);
    ioc_editor_reset(w, copy);
    WAIT(!w->build_source);
    g_assert_true(enabled(w, "run-all"));
    g_assert_false(enabled(w, "repeat-selected"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void sparse_run(void)
{
    IocWindow *w = open_window();
    edit(w, 0, "40");
    insert(w, "code", "41");
    insert(w, "code", "42");
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 2);
    ioc_editor_select_set(w, set, 2, 2);
    python(w);
    g_assert_true(gtk_bitset_equals(w->selection, set));
    action(w, "run-selected");
    g_assert_false(ioc_execution_pending(w, card(w, 1)));
    g_assert_false(enabled(w, "clear-selected"));
    idle(w);
    check_result(w, 0, 1, "40");
    check_count(w, 1, 0);
    check_result(w, 2, 2, "42");

    /* A pending gap must neither block clearing nor be cleared itself. */
    ioc_editor_focus(w, 1);
    action(w, "run");
    ioc_editor_select_set(w, set, 2, 0);
    g_assert_true(ioc_execution_pending(w, card(w, 1)));
    action(w, "clear-selected");
    idle(w);
    check_count(w, 0, 0);
    check_result(w, 1, 3, "41");
    check_count(w, 2, 0);
    action(w, "run-all");
    idle(w);
    check_result(w, 0, 4, "40");
    check_result(w, 1, 5, "41");
    check_result(w, 2, 6, "42");

    /* Reverse the two members, then leave the gap active. Use current source
     * at repeat time, not the original source or a later in-flight edit. */
    ioc_editor_focus(w, 2);
    action(w, "move-up");
    action(w, "move-up");
    ioc_editor_focus(w, 2);
    edit(w, 0, "420");
    edit(w, 1, "400");
    action(w, "repeat-selected");
    g_assert_true(ioc_execution_pending(w, card(w, 0)));
    g_assert_true(ioc_execution_pending(w, card(w, 1)));
    g_assert_false(ioc_execution_pending(w, card(w, 2)));
    edit(w, 1, "401");
    idle(w);
    check_result(w, 0, 7, "420");
    check_result(w, 1, 8, "400");
    check_result(w, 2, 5, "41");
    g_assert_cmpuint(w->selected, ==, 2);
    edit(w, 1, " \t");
    g_assert_false(enabled(w, "repeat-selected"));
    edit(w, 1, "401");
    g_assert_true(enabled(w, "repeat-selected"));
    ioc_editor_focus(w, 1);
    g_autoptr(GtkWidget) removed = g_object_ref(card(w, 1));
    action(w, "delete");
    respond(w, "delete");
    g_assert_false(enabled(w, "repeat-selected"));
    action(w, "undo-cells");
    g_assert_true(card(w, 1) != removed);
    g_assert_false(enabled(w, "repeat-selected"));
    check_count(w, 0, 7);
    finish(w);
}

static void reading(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "import time\nx = 40\nprint('ready', flush=True)\ntime.sleep(60)");
    insert(w, "code", "x + 2");
    action(w, "run-all");
    GtkWidget *output = g_object_get_data(G_OBJECT(card(w, 0)), "output");
    WAIT(w->phase == IOC_BUSY && gtk_widget_get_first_child(output));
    action(w, "reading");
    g_assert_false(enabled(w, "run"));
    g_assert_true(gtk_widget_is_visible(w->interrupt));
    g_assert_true(gtk_widget_is_sensitive(w->interrupt));
    action(w, "interrupt");
    idle(w);
    g_assert_true(w->reading);
    g_assert_false(enabled(w, "run-all"));
    g_assert_false(enabled(w, "restart-run-through"));
    ioc_execution_run_range(w, 1, 2);
    g_assert_false(ioc_execution_pending(w, card(w, 1)));
    check_count(w, 1, 0);
    action(w, "reading");
    ioc_editor_focus(w, 1);
    action(w, "run");
    action(w, "reading");
    idle(w);
    check_result(w, 1, 2, "42");
    g_assert_false(enabled(w, "clear"));
    finish(w);
}

static void batches(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "x = 40");
    insert(w, "code", "x + 2");
    insert(w, "code", "1 / 0");
    insert(w, "code", "x = 0");
    insert(w, "code", "x + 3");
    insert(w, "raw", "last");
    IocCell *last = cell(w, 5);
    ioc_editor_focus(w, 0);
    action(w, "run-below");
    ioc_editor_focus(w, 1);
    g_assert_true(ioc_execution_pending(w, card(w, 1)));
    edit(w, 1, "x = 999");
    action(w, "move-up");
    ioc_editor_focus(w, 4);
    action(w, "run-insert");
    check_insert(w, 5, last);
    idle(w);
    check_count(w, 1, 1);
    check_result(w, 0, 2, "42");
    g_assert_cmpstr(ioc_cell_source(cell(w, 0))->str, ==, "x = 999");
    check_count(w, 2, 3);
    yyjson_val *error = yyjson_arr_get_first(ioc_cell_outputs(cell(w, 2)));
    g_assert_cmpstr(yyjson_get_str(yyjson_obj_get(error, "ename")), ==, "ZeroDivisionError");
    check_count(w, 3, 0);
    g_assert_nonnull(g_object_get_data(G_OBJECT(card(w, 3)), "run-skipped"));
    check_result(w, 4, 4, "43");
    g_assert_null(g_object_get_data(G_OBJECT(card(w, 4)), "run-skipped"));
    ioc_editor_focus(w, 3);
    action(w, "clear");
    g_assert_null(g_object_get_data(G_OBJECT(card(w, 3)), "run-skipped"));
    finish(w);
}

static void count_only(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "x = 2");
    action(w, "run");
    edit(w, 0, "x = 3");
    action(w, "run");
    edit(w, 0, "x = 4");
    idle(w);
    check_count(w, 0, 2);
    g_assert_cmpuint(ioc_cell_output_count(cell(w, 0)), ==, 0);
    GtkLabel *status = g_object_get_data(G_OBJECT(card(w, 0)), "status");
    g_assert_cmpstr(g_object_get_data(G_OBJECT(card(w, 0)), "output-source"), ==, "x = 3");
    g_assert_nonnull(strstr(gtk_label_get_text(status), "earlier source"));
    edit(w, 0, "x = 3");
    g_assert_cmpstr(gtk_label_get_text(status), ==, "");
    edit(w, 0, "x = 4");
    g_assert_nonnull(strstr(gtk_label_get_text(status), "earlier source"));
    action(w, "clear");
    g_assert_null(g_object_get_data(G_OBJECT(card(w, 0)), "output-source"));
    g_assert_cmpstr(gtk_label_get_text(status), ==, "");
    edit(w, 0, "x");
    action(w, "run");
    idle(w);
    check_result(w, 0, 3, "3");
    finish(w);
}

static void forget_display(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "from IPython.display import display\n"
               "h = display({'text/plain': 'old'}, raw=True, display_id='retired')");
    action(w, "run");
    idle(w);
    check_result(w, 0, 1, "old");
    g_autoptr(GtkWidget) old = g_object_ref(card(w, 0));
    action(w, "delete");
    respond(w, "delete");
    action(w, "undo-cells");
    g_assert_true(card(w, 0) != old);
    check_result(w, 0, 1, "old");
    insert(w, "code", "h.update({'text/plain': 'late'}, raw=True)");
    action(w, "run");
    idle(w);
    check_result(w, 0, 1, "old");
    check_count(w, 1, 2);
    action(w, "clear-selected");
    check_count(w, 1, 0);
    check_result(w, 0, 1, "old");
    finish(w);
}

static void restart_run(IocWindow *w, const char *name, const char *response)
{
    action(w, name);
    WAIT(dialog(w));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    g_assert_cmpstr(adw_alert_dialog_get_default_response(alert), ==, "cancel");
    g_assert_cmpstr(adw_alert_dialog_get_close_response(alert), ==, "cancel");
    respond(w, response);
}

static void restart(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "old = True");
    action(w, "run");
    idle(w);
    g_autoptr(CylleneSession) old = g_object_ref(ioc_execution_idle_session(w));
    edit(w, 0, "runs = globals().get('runs', 0) + 1\n('old' in globals(), runs)");
    insert(w, "code", "runs + 41");
    restart_run(w, "restart-run-all", "cancel");
    g_assert_true(ioc_execution_idle_session(w) == old);
    check_count(w, 0, 1);
    check_count(w, 1, 0);

    /* Neither an active request nor an older queued snapshot may follow the restart. */
    insert(w, "code", "import time; time.sleep(10)");
    action(w, "run");
    edit(w, 2, "old = True");
    action(w, "run");
    edit(w, 2, "  ");
    restart_run(w, "restart-run-all", "restart");
    WAIT(w->phase == IOC_STARTING);
    g_assert_false(enabled(w, "run-all"));
    g_assert_true(ioc_execution_pending(w, card(w, 1)));
    edit(w, 1, "runs + 99");
    idle(w);
    g_assert_true(ioc_execution_idle_session(w) != old);
    check_result(w, 0, 1, "(False, 1)");
    check_result(w, 1, 2, "42");
    check_count(w, 2, 0);
    edit(w, 2, "('old' in globals(), runs)");
    action(w, "run");
    idle(w);
    check_result(w, 2, 3, "(False, 1)");
    finish(w);
}

static void restart_through(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "x = 40");
    insert(w, "raw", "1 / 0");
    insert(w, "code", " \t");
    insert(w, "code", "x + 1");
    insert(w, "code", "1 / 0");
    g_assert_false(enabled(w, "restart-run-through"));
    action(w, "start");
    idle(w);
    g_autoptr(CylleneSession) old = g_object_ref(ioc_execution_idle_session(w));
    ioc_editor_focus(w, 3);
    restart_run(w, "restart-run-through", "cancel");
    g_assert_true(ioc_execution_idle_session(w) == old);

    /* A replacement at the same index must not inherit the confirmation. */
    action(w, "restart-run-through");
    WAIT(dialog(w));
    ioc_execution_run_range(w, 0, 1);
    g_assert_true(ioc_execution_idle_session(w) == old);
    g_assert_true(ioc_notebook_remove(w->book, 3));
    IocCell *replacement = ioc_notebook_insert(w->book, 3, "code");
    g_assert_nonnull(replacement);
    g_assert_true(ioc_cell_set_source(replacement, "x + 2", -1, NULL));
    ioc_editor_splice(w, 3, 1, 1, FALSE);
    ioc_editor_focus(w, 3);
    respond(w, "restart");
    g_assert_true(ioc_execution_idle_session(w) == old);
    check_count(w, 0, 0);

    /* An otherwise valid target cannot authorize restarting another session. */
    action(w, "restart-run-through");
    WAIT(dialog(w));
    ioc_execution_stop(w, TRUE);
    WAIT(ioc_execution_idle_session(w) && ioc_execution_idle_session(w) != old);
    g_autoptr(CylleneSession) current = g_object_ref(ioc_execution_idle_session(w));
    respond(w, "restart");
    g_assert_true(ioc_execution_idle_session(w) == current);

    ioc_editor_select_range(w, 4, 3);  /* Active endpoint, not the selection's upper bound. */
    restart_run(w, "restart-run-through", "restart");
    WAIT(w->phase == IOC_STARTING);
    g_assert_false(enabled(w, "restart-run-through"));
    ioc_execution_run_range(w, 4, 5);
    for (guint i = 0; i < 5; i++)
        g_assert_cmpint(ioc_execution_pending(w, card(w, i)), ==, i == 0 || i == 3);
    edit(w, 3, "x + 99");
    idle(w);
    g_assert_true(ioc_execution_idle_session(w) != current);
    check_count(w, 0, 1);
    check_count(w, 2, 0);
    check_result(w, 3, 2, "42");
    check_count(w, 4, 0);
    finish(w);
}

static void cancel_restart(void)
{
    IocWindow *w = open_window();
    python(w);
    edit(w, 0, "leaked = True");
    for (guint i = 0; i < 4; i++) {
        action(w, "start");
        idle(w);
        if (!i) {
            edit(w, 0, "import time; time.sleep(10)");
            action(w, "run");
            edit(w, 0, "leaked = True");
        }
        restart_run(w, i == 2 ? "restart-run-through" : "restart-run-all", "restart");
        if (i)
            WAIT(w->phase == IOC_STARTING);
        else
            g_assert_cmpint(w->phase, ==, IOC_STOPPING);
        action(w, i == 3 ? "restart" : "interrupt");
        if (i != 3)
            WAIT(w->phase == IOC_OFF);
        g_assert_false(ioc_execution_pending(w, card(w, 0)));
        GtkLabel *status = g_object_get_data(G_OBJECT(card(w, 0)), "status");
        g_assert_cmpstr(gtk_label_get_text(status), ==, "");
        check_count(w, 0, 0);
    }
    idle(w);
    edit(w, 0, "'leaked' in globals()");
    action(w, "run");
    idle(w);
    check_result(w, 0, 1, "False");
    finish(w);
}

static void failed_restart(gconstpointer name)
{
    IocWindow *w = open_window();
    python(w);
    action(w, "start");
    idle(w);
    edit(w, 0, "leaked = True");
    /* Save As changes the next launch directory, not the running kernel's cwd. */
    g_autofree char *dir = g_dir_make_tmp("iocaste-run-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "missing.ipynb", NULL);
    ioc_window_save(w, path);
    WAIT(!w->busy);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    restart_run(w, name, "restart");
    WAIT(w->phase == IOC_OFF && dialog(w));
    g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog(w))), ==, "Could Not Start Kernel");
    respond(w, "close");
    g_assert_false(ioc_execution_pending(w, card(w, 0)));
    check_count(w, 0, 0);
    g_assert_cmpint(g_mkdir(dir, 0700), ==, 0);
    action(w, "start");
    idle(w);
    check_count(w, 0, 0);
    finish(w);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_autofree char *data = NULL;
    if (!g_getenv("IOC_LIVE_KERNEL")) {
        data = g_dir_make_tmp("iocaste-run-XXXXXX", NULL);
        g_assert_nonnull(data);
        g_setenv("JUPYTER_PATH", data, TRUE);
        g_test_add_data_func("/run/selected-eligibility", data, selected_eligibility);
    }
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/run/local-insert", local_insert);
    g_test_add_func("/run/sparse-clear", sparse_clear);
    g_test_add_func("/run/range-eligibility", range_eligibility);
    if (g_strcmp0(g_getenv("IOC_LIVE_KERNEL"), "python3") == 0) {
        g_test_add_func("/run/python-ranges", ranges);
        g_test_add_func("/run/python-stations", stations);
        g_test_add_func("/run/python-selection", selected_range);
        g_test_add_func("/run/python-sparse", sparse_run);
        g_test_add_func("/run/python-batches", batches);
        g_test_add_func("/run/python-count-only", count_only);
        g_test_add_func("/run/python-reading", reading);
        g_test_add_func("/run/python-forget", forget_display);
        g_test_add_func("/run/python-restart", restart);
        g_test_add_func("/run/python-restart-through", restart_through);
        g_test_add_func("/run/python-cancel-restart", cancel_restart);
        g_test_add_data_func("/run/python-failed-restart", "restart-run-all", failed_restart);
        g_test_add_data_func("/run/python-failed-through", "restart-run-through", failed_restart);
    }
    int result = g_test_run();
    if (data)
        g_rmdir(data);
    return result;
}
