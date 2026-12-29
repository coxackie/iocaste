/* python3 -B tests/broadway.py --live python3 build/m11/test-table-live
 * Requires a trusted python3 kernel with pandas and ipywidgets 8. */
#include "control.h"
#include "table.h"
#include "widgets.h"

#include <string.h>

enum { FRAME = 1, SCHEMA = 3, CSV = 5, WIDGET = 7 };

#define WAIT(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static void dismiss(IocWindow *w)
{
    g_assert_true(adw_dialog_close(dialog(w)));
    WAIT(!dialog(w));
}

static IocWindow *open_window(GtkApplication *app, const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    IocWindow *w = ioc_window_new(app, file);
    WAIT(!w->busy && !w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_assert_null(dialog(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, "python3");
    g_assert_cmpuint(w->rows->len, >, WIDGET);
    return w;
}

static void action(IocWindow *w, const char *name)
{
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), name));
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
}

static void idle(IocWindow *w)
{
    WAIT(dialog(w) || (ioc_execution_idle_session(w) && !ioc_widgets_pending(w->widgets)));
    if (ADW_IS_ALERT_DIALOG(dialog(w)))
        g_error("Kernel: %s", adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(w))));
    g_assert_null(dialog(w));
}

static GtkWidget *find(GtkWidget *root, GType type, const char *name)
{
    if (G_TYPE_CHECK_INSTANCE_TYPE(root, type) && (!name ||
        (GTK_IS_LABEL(root) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), name)) ||
        (GTK_IS_BUTTON(root) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name)) ||
        (GTK_IS_BOX(root) && gtk_widget_has_css_class(root, name))))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *match = find(c, type, name);
        if (match)
            return match;
    }
    return NULL;
}

static void representation(IocWindow *w, guint index, const char *name)
{
    ioc_editor_focus(w, index);
    action(w, "output-options");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Output Options");
    GtkDropDown *drop = GTK_DROP_DOWN(find(GTK_WIDGET(dialog(w)), GTK_TYPE_DROP_DOWN, NULL));
    g_assert_nonnull(drop);
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(drop)));
    GListModel *names = gtk_drop_down_get_model(drop);
    guint n = g_list_model_get_n_items(names);
    guint i = 0;
    while (i < n && g_strcmp0(gtk_string_list_get_string(GTK_STRING_LIST(names), i), name))
        i++;
    if (i == n)
        g_error("Missing representation '%s' for %s", name, ioc_cell_id(ioc_notebook_cell(w->book, index)));
    gtk_drop_down_set_selected(drop, i);
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, i);
    dismiss(w);
}

static GtkWidget *widget_output(IocWindow *w)
{
    GtkWidget *output = g_object_get_data(g_ptr_array_index(w->rows, WIDGET), "output");
    g_assert_nonnull(output);
    return output;
}

static GtkRange *stops(IocWindow *w, guint expected)
{
    g_assert_null(dialog(w));
    GtkWidget *label = find(widget_output(w), GTK_TYPE_LABEL, "Stops");
    g_assert_nonnull(label);
    GtkWidget *scale = gtk_widget_get_next_sibling(label);
    g_assert_true(GTK_IS_SCALE(scale));
    g_assert_true(gtk_widget_is_sensitive(scale));
    g_assert_false(ioc_control_continuous(gtk_widget_get_parent(scale)));
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, expected);
    return GTK_RANGE(scale);
}

/* At one stop both birds and total are 2. Check the bound cell, not just
 * any label with the expected number somewhere in the dialog. */
static GtkLabel *total_label(GtkWidget *root, guint row)
{
    if (GTK_IS_LABEL(root) && GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(root), "row")) == row &&
        GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(root), "column")) == 2)
        return GTK_LABEL(root);
    for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
        GtkLabel *match = total_label(c, row);
        if (match)
            return match;
    }
    return NULL;
}

static void walk(IocWindow *w, guint rows, const char *site, const char *total)
{
    idle(w);
    stops(w, rows);
    GtkWidget *box = find(widget_output(w), GTK_TYPE_BOX, "widget-output");
    g_assert_nonnull(box);
    GtkWidget *button = find(box, GTK_TYPE_BUTTON, "View Table");
    g_assert_nonnull(button);
    g_assert_true(gtk_widget_is_visible(button));
    g_assert_true(gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    GtkWidget *grid;
    WAIT((grid = find(GTK_WIDGET(dialog(w)), GTK_TYPE_COLUMN_VIEW, NULL)) && gtk_widget_get_width(grid) > 0);
    GtkColumnView *view = GTK_COLUMN_VIEW(grid);
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(gtk_column_view_get_model(view))), ==, rows);
    g_autoptr(GtkColumnViewColumn) column = g_list_model_get_item(gtk_column_view_get_columns(view), 2);
    g_assert_nonnull(column);
    g_assert_cmpstr(gtk_column_view_column_get_title(column), ==, "total");
    g_assert_nonnull(find(grid, GTK_TYPE_LABEL, site));
    GtkLabel *value = total_label(grid, rows);
    g_assert_nonnull(value);
    g_assert_cmpstr(gtk_label_get_text(value), ==, total);
    dismiss(w);
}

static void unchanged(IocWindow *w, const char *before)
{
    IocCell *cell = ioc_notebook_cell(w->book, WIDGET);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 4);
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, 1);
    yyjson_val *data = yyjson_obj_get(yyjson_arr_get_first(ioc_cell_outputs(cell)), "data");
    yyjson_val *view = yyjson_obj_get(data, "application/vnd.jupyter.widget-view+json");
    g_assert_true(yyjson_is_str(yyjson_obj_get(view, "model_id")));
    g_assert_null(yyjson_obj_get(data, IOC_TABLE_MIME));
    g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(after);
    g_assert_true(g_str_equal(before, after));
}

static void tables(void)
{
    if (g_strcmp0(g_getenv("IOC_LIVE_KERNEL"), "python3") || g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Use tests/broadway.py --live python3 with pandas and ipywidgets 8");
        return;
    }
    /* Broadway owns the disposable profile, including IPython startup and history. */
    g_autofree char *dir = g_strdup(g_getenv("XDG_RUNTIME_DIR"));
    g_assert_nonnull(dir);
    g_assert_cmpstr(dir, ==, g_getenv("JUPYTER_RUNTIME_DIR"));
    g_autofree char *base = g_path_get_basename(dir);
    g_assert_true(g_str_has_prefix(base, "iocaste-display-"));
    g_autofree char *ipython = g_build_filename(dir, "ipython", NULL);
    g_setenv("IPYTHONDIR", ipython, TRUE);
    g_setenv("JUPYTER_CONFIG_DIR", dir, TRUE);
    g_setenv("JUPYTER_DATA_DIR", dir, TRUE);
    g_setenv("HOME", dir, TRUE);
    g_setenv("PYTHONNOUSERSITE", "1", TRUE);
    g_setenv("PYTHONDONTWRITEBYTECODE", "1", TRUE);
    g_unsetenv("PYTHONPATH");

    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    GtkApplication *app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    IocWindow *w = open_window(app, "tests/fixtures/tables-python.ipynb");
    WAIT(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "kernel"));
    action(w, "run-all");
    idle(w);
    g_autofree char *before = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(before);
    g_assert_null(strstr(before, "application/vnd.jupyter.widget-state+json"));
    representation(w, FRAME, "Table Preview (HTML)");
    representation(w, SCHEMA, "Table");
    representation(w, CSV, "CSV Table");

    ioc_editor_focus(w, WIDGET);
    walk(w, 2, "Pier", "14");
    unchanged(w, before);
    gtk_range_set_value(stops(w, 2), 4);
    walk(w, 4, "Dunes", "41");
    unchanged(w, before);

    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    ioc_window_save(w, path);
    WAIT(!w->busy);
    g_assert_null(dialog(w));
    g_assert_cmpstr(ioc_notebook_path(w->book), ==, path);
    g_assert_false(ioc_window_needs_save(w));
    gtk_range_set_value(stops(w, 4), 1);
    walk(w, 1, "Lagoon", "2");
    unchanged(w, before);
    g_assert_false(ioc_window_needs_save(w));
    action(w, "shutdown");
    WAIT(w->phase == IOC_OFF);
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));

    w = open_window(app, path);
    unchanged(w, before);
    g_assert_null(w->widgets);
    g_assert_null(find(widget_output(w), GTK_TYPE_SCALE, NULL));
    g_assert_null(find(widget_output(w), GTK_TYPE_BUTTON, "View Table"));
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/tables/python-live", tables);
    return g_test_run();
}
