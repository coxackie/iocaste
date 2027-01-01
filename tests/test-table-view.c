#include "table-view.h"
#include "gui-wait.h"
#include "test-tools.h"

#include <adwaita.h>
#include <string.h>

#define WAIT(condition) GUI_WAIT(condition, 6, #condition)

static IocTable *sample(void)
{
    IocTable *table = g_new0(IocTable, 1);
    table->kind = IOC_TABLE_RESOURCE;
    table->rows = 4;
    table->columns = 3;
    table->titles[0] = g_strdup("Item");
    table->titles[1] = g_strdup("Amount");
    table->titles[2] = g_strdup("Description");
    const char *data[] = { "pear", "10", "a,b", "kiwi", "2", "", "apple", "2.0", "x\ty", "plum", NULL, "<b>&" };
    table->cells = g_new0(IocTableCell, G_N_ELEMENTS(data));
    for (guint i = 0; i < G_N_ELEMENTS(data); i++) {
        table->cells[i].text = g_strdup(data[i]);
        table->cells[i].type = !data[i] ? IOC_TABLE_NULL : i % 3 == 1 ? IOC_TABLE_NUMBER : IOC_TABLE_TEXT;
    }
    return table;
}

static GtkWidget *find(GtkWidget *widget, GType type, const char *text)
{
    if (G_TYPE_CHECK_INSTANCE_TYPE(widget, type) && (!text ||
        (GTK_IS_LABEL(widget) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text)) ||
        (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), text)) ||
        (GTK_IS_MENU_BUTTON(widget) && !g_strcmp0(gtk_menu_button_get_label(GTK_MENU_BUTTON(widget)), text))))
        return widget;
    for (GtkWidget *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *result = find(w, type, text);
        if (result)
            return result;
    }
    return NULL;
}

static GtkWindow *show(IocTable *table)
{
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_decorated(window, FALSE);
    gtk_window_set_default_size(window, 360, 300);
    GtkWidget *panel = ioc_table_view_new(table);
    gtk_window_set_child(window, panel);
    gtk_window_present(window);
    WAIT(gtk_widget_get_width(panel) > 0);
    int minimum;
    gtk_widget_measure(panel, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
    g_assert_cmpint(minimum, <=, 360);
    g_assert_cmpint(gtk_widget_get_width(panel), <=, 360);
    g_assert_cmpint(gtk_widget_get_height(panel), <=, 300);
    return window;
}

static GtkColumnView *grid(GtkWindow *window)
{
    return GTK_COLUMN_VIEW(find(gtk_window_get_child(window), GTK_TYPE_COLUMN_VIEW, NULL));
}

static void check_value(GtkWindow *window, const char *expected)
{
    GtkTextView *view = GTK_TEXT_VIEW(find(gtk_window_get_child(window), GTK_TYPE_TEXT_VIEW, NULL));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    g_assert_cmpstr(text, ==, expected);
}

static void clipboard(GtkWidget *widget, const char *expected)
{
    GdkClipboard *clipboard = gtk_widget_get_clipboard(widget);
    g_auto(GValue) value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(gdk_clipboard_get_content(clipboard), &value, NULL));
    g_assert_cmpstr(g_value_get_string(&value), ==, expected);
}

static void ctrl_c(GtkWidget *view)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(view);
    g_autoptr(GtkShortcutTrigger) trigger = gtk_keyval_trigger_new(GDK_KEY_c, GDK_CONTROL_MASK);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(c))
            continue;
        for (guint j = 0; j < g_list_model_get_n_items(G_LIST_MODEL(c)); j++) {
            g_autoptr(GtkShortcut) shortcut = g_list_model_get_item(G_LIST_MODEL(c), j);
            if (gtk_shortcut_trigger_equal(trigger, gtk_shortcut_get_trigger(shortcut))) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(shortcut),
                    GTK_SHORTCUT_ACTION_EXCLUSIVE, view, gtk_shortcut_get_arguments(shortcut)));
                return;
            }
        }
    }
    g_error("No local Ctrl+C");
}

static void released(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, gboolean *done)
{
    (void)keys;
    (void)code;
    (void)state;
    if (key == GDK_KEY_VoidSymbol)
        *done = TRUE;
}

/* control-pointer targets surface 1. Closing its WebSocket can also stall
 * later allocation frames, so give this case its own disposable display. */
static void isolated_pointer(void)
{
    g_autofree char *broadway = test_tool("broadway");
    g_autofree char *program = test_tool("test-table-view");
    g_autoptr(GSubprocess) child = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE, NULL,
        broadway, program, "-p", "/table-view/subprocess/clicks", NULL);
    g_assert_nonnull(child);
    g_assert_true(g_subprocess_wait_check(child, NULL, NULL));
}

static void pointer(void)
{
    if (g_strcmp0(g_getenv("GDK_BACKEND"), "broadway") || g_strcmp0(g_getenv("BROADWAY_DISPLAY"), ":42")) {
        g_test_skip("Requires the private Broadway display");
        return;
    }
    GtkWindow *window = show(sample());
    gtk_test_widget_wait_for_draw(GTK_WIDGET(window));
    gboolean done = FALSE;
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-released", G_CALLBACK(released), &done);
    gtk_widget_add_controller(GTK_WIDGET(window), keys);
    g_autofree char *tool = test_tool("control-pointer");
    g_autoptr(GSubprocess) driver = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE, NULL, tool, NULL);
    g_assert_nonnull(driver);
    GOutputStream *stream = g_subprocess_get_stdin_pipe(driver);
    const char *cells[] = { "10", "apple", "plum", "Item", "Amount" };
    const guint mods[] = { 0, GDK_CONTROL_MASK, GDK_SHIFT_MASK, 0, 0 };
    GtkSelectionModel *selection = gtk_column_view_get_model(grid(window));
    g_autoptr(GObject) kiwi = g_list_model_get_item(G_LIST_MODEL(selection), 1);
    g_autoptr(GObject) apple = g_list_model_get_item(G_LIST_MODEL(selection), 2);
    for (guint i = 0; i < G_N_ELEMENTS(cells); i++) {
        GtkWidget *cell = find(GTK_WIDGET(grid(window)), GTK_TYPE_LABEL, cells[i]);
        g_assert_nonnull(cell);
        graphene_rect_t box;
        g_assert_true(gtk_widget_compute_bounds(cell, GTK_WIDGET(window), &box));
        int x = box.origin.x + box.size.width / 2, y = box.origin.y + box.size.height / 2;
        done = FALSE;
        g_assert_true(g_output_stream_printf(stream, NULL, NULL, NULL, "click %d %d %u\n", x, y, mods[i]));
        WAIT(done);
        if (i >= 3) {
            /* Item orders apple before kiwi; the equal numeric keys must
             * restore their supplied order even after actual header clicks. */
            g_autoptr(GObject) first = g_list_model_get_item(G_LIST_MODEL(selection), 0);
            g_assert_true(first == (i == 3 ? apple : kiwi));
            continue;
        }
        check_value(window, cells[i]);
        g_autoptr(GtkBitset) set = gtk_selection_model_get_selection(selection);
        g_assert_cmpuint(gtk_bitset_get_size(set), ==, i ? 2 : 1);
        g_assert_true(gtk_bitset_contains(set, i == 2 ? 3 : 0));
        if (i)
            g_assert_true(gtk_bitset_contains(set, 2));
    }
    g_assert_true(g_output_stream_close(stream, NULL, NULL));
    g_assert_true(g_subprocess_wait_check(driver, NULL, NULL));
    gtk_window_destroy(window);
}

static void sort_copy(void)
{
    GtkWindow *window = show(sample());
    GtkWidget *panel = gtk_window_get_child(window);
    GtkColumnView *view = grid(window);
    GtkSelectionModel *selection = gtk_column_view_get_model(view);
    g_assert_true(GTK_IS_MULTI_SELECTION(selection));
    const char *warning = gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(panel)));
    g_assert_nonnull(strstr(warning, "4 rows supplied"));
    g_assert_nonnull(strstr(warning, "partial or rounded"));
    g_assert_nonnull(find(panel, GTK_TYPE_MENU_BUTTON, "Sort"));
    GtkMenuButton *range = GTK_MENU_BUTTON(find(panel, GTK_TYPE_MENU_BUTTON, "Copy Rows"));
    g_assert_false(gtk_widget_get_sensitive(GTK_WIDGET(range)));
    g_autoptr(GPtrArray) original = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < 4; i++)
        g_ptr_array_add(original, g_list_model_get_item(G_LIST_MODEL(selection), i));
    gtk_selection_model_select_item(selection, 0, TRUE);
    gtk_selection_model_select_item(selection, 2, FALSE);
    g_assert_true(gtk_widget_get_sensitive(GTK_WIDGET(range)));
    g_autoptr(GtkColumnViewColumn) column = g_list_model_get_item(gtk_column_view_get_columns(view), 0);
    g_assert_true(gtk_column_view_column_get_resizable(column));
    gtk_column_view_sort_by_column(view, column, GTK_SORT_ASCENDING);
    const int keys[] = { 2, -2, 0 };
    const guint order[][4] = { {1, 2, 0, 3}, {3, 0, 1, 2}, {0, 1, 2, 3} };
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        g_assert_true(gtk_widget_activate_action(panel, "table.sort", "i", keys[i]));
        for (guint j = 0; j < 4; j++) {
            g_autoptr(GObject) item = g_list_model_get_item(G_LIST_MODEL(selection), j);
            guint source = order[i][j];
            g_assert_true(item == original->pdata[source]);
            g_assert_cmpint(gtk_selection_model_is_selected(selection, j), ==, source == 0 || source == 2);
        }
        if (!i) {
            ctrl_c(GTK_WIDGET(view));
            clipboard(panel, "apple\t2.0\t\"x\ty\"\npear\t10\ta,b");
            GtkWidget *popup = GTK_WIDGET(gtk_menu_button_get_popover(range));
            GtkSpinButton *first = GTK_SPIN_BUTTON(find(popup, GTK_TYPE_SPIN_BUTTON, NULL));
            gtk_spin_button_set_value(first, 2);
            g_signal_emit_by_name(find(popup, GTK_TYPE_BUTTON, "Copy CSV"), "clicked");
            clipboard(panel, "2.0,x\ty\n10,\"a,b\"");
            g_signal_emit_by_name(find(popup, GTK_TYPE_BUTTON, "Copy TSV"), "clicked");
            clipboard(panel, "2.0\t\"x\ty\"\n10\ta,b");
        }
    }
    gtk_window_destroy(window);
}

static void focus_value(void)
{
    IocTable *table = sample();
    g_autofree char *long_text = g_strnfill(16000, 'a');
    g_free(table->titles[0]);
    table->titles[0] = g_strnfill(120, 'N');
    g_free(table->cells[0].text);
    table->cells[0].text = g_strdup_printf("<b>%s</b>\nβ", long_text);
    GtkWindow *window = show(table);
    GtkWidget *panel = gtk_window_get_child(window);
    GtkWidget *view = GTK_WIDGET(grid(window));
    gtk_test_accessible_assert_role(view, GTK_ACCESSIBLE_ROLE_TREE_GRID);
    gtk_test_accessible_assert_property(view, GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Control+C");
    g_assert_null(find(view, GTK_TYPE_LABEL, table->cells[0].text));
    GtkWidget *amount = find(view, GTK_TYPE_LABEL, "10");
    gtk_test_accessible_assert_role(gtk_widget_get_parent(amount), GTK_ACCESSIBLE_ROLE_GRID_CELL);
    g_assert_true(gtk_widget_grab_focus(gtk_widget_get_parent(amount)));
    check_value(window, "10");
    g_assert_true(gtk_widget_child_focus(view, GTK_DIR_LEFT));
    check_value(window, table->cells[0].text);
    GtkWidget *label = gtk_widget_get_first_child(gtk_window_get_focus(window));
    gtk_test_accessible_assert_property(label, GTK_ACCESSIBLE_PROPERTY_LABEL, table->cells[0].text);
    gtk_test_accessible_assert_property(label, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Text");
    g_autofree char *caption = g_strdup_printf("Source row 1 · Column 1 · Text · %s", table->titles[0]);
    g_assert_nonnull(find(panel, GTK_TYPE_LABEL, caption));
    g_assert_false(gtk_label_get_use_markup(GTK_LABEL(label)));
    ctrl_c(view);
    clipboard(panel, table->cells[0].text);
    GtkWidget *copy = find(panel, GTK_TYPE_BUTTON, "Copy Value");
    g_assert_true(gtk_widget_grab_focus(gtk_widget_get_parent(find(view, GTK_TYPE_LABEL, "Null"))));
    check_value(window, "Null");
    gtk_test_accessible_assert_property(find(view, GTK_TYPE_LABEL, "Null"), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "JSON null");
    g_assert_false(gtk_widget_get_sensitive(copy));
    ctrl_c(view);
    clipboard(panel, table->cells[0].text);
    g_assert_true(gtk_widget_grab_focus(gtk_widget_get_parent(find(view, GTK_TYPE_LABEL, "Empty string"))));
    check_value(window, "Empty string");
    gtk_test_accessible_assert_property(find(view, GTK_TYPE_LABEL, "Empty string"), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Empty text");
    g_assert_true(gtk_widget_get_sensitive(copy));
    g_signal_emit_by_name(copy, "clicked");
    clipboard(panel, "");
    gtk_window_destroy(window);
}

static void preview_limits(void)
{
    IocTable *table = g_new0(IocTable, 1);
    table->rows = 1;
    table->columns = 2;
    g_autofree char *prefix = g_strnfill(63, 'x');
    table->titles[0] = g_strconcat(prefix, "λ", NULL);
    table->titles[1] = g_strconcat(table->titles[0], "字", NULL);
    table->cells = g_new0(IocTableCell, 2);
    table->cells[0] = (IocTableCell){ g_strconcat(table->titles[0], prefix, "🌱", NULL), IOC_TABLE_TEXT };
    table->cells[1] = (IocTableCell){ g_strconcat(table->cells[0].text, "字", NULL), IOC_TABLE_TEXT };

    GtkWindow *window = show(table);
    GtkColumnView *view = grid(window);
    GListModel *columns = gtk_column_view_get_columns(view);
    g_autoptr(GtkColumnViewColumn) first = g_list_model_get_item(columns, 0);
    g_autoptr(GtkColumnViewColumn) second = g_list_model_get_item(columns, 1);
    g_autofree char *title = g_strconcat(table->titles[0], "…", NULL);
    g_assert_cmpstr(gtk_column_view_column_get_title(first), ==, table->titles[0]);
    g_assert_cmpstr(gtk_column_view_column_get_title(second), ==, title);
    g_assert_nonnull(find(GTK_WIDGET(view), GTK_TYPE_LABEL, table->cells[0].text));
    g_autofree char *shortened = g_strconcat(table->cells[0].text, "…", NULL);
    GtkWidget *label = find(GTK_WIDGET(view), GTK_TYPE_LABEL, shortened);
    g_assert_nonnull(label);
    gtk_test_accessible_assert_property(label, GTK_ACCESSIBLE_PROPERTY_LABEL, table->cells[1].text);
    g_assert_true(gtk_widget_grab_focus(gtk_widget_get_parent(label)));
    check_value(window, table->cells[1].text);
    gtk_window_destroy(window);
}

static void html(void)
{
    IocTable *table = sample();
    table->kind = IOC_TABLE_HTML;
    table->caption = g_strdup("<b>Untrusted caption</b>");
    table->footer = g_strdup("65 rows × 2 columns. Note: results exclude samples taken after noon on the final day.");
    GtkWindow *window = show(table);
    GtkWidget *panel = gtk_window_get_child(window);
    const char *warning = gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(panel)));
    g_assert_nonnull(strstr(warning, "Producer preview"));
    g_assert_null(strstr(warning, "rows supplied"));
    g_assert_null(find(panel, GTK_TYPE_MENU_BUTTON, "Sort"));
    g_assert_false(gtk_widget_activate_action(panel, "table.sort", "i", 1));
    g_autoptr(GtkColumnViewColumn) column = g_list_model_get_item(gtk_column_view_get_columns(grid(window)), 0);
    g_assert_null(gtk_column_view_column_get_sorter(column));
    const char *literals[] = { table->caption, table->footer, "<b>&" };
    for (guint i = 0; i < G_N_ELEMENTS(literals); i++) {
        GtkWidget *label = find(panel, GTK_TYPE_LABEL, literals[i]);
        g_assert_nonnull(label);
        g_assert_false(gtk_label_get_use_markup(GTK_LABEL(label)));
        if (i < 2) {
            g_assert_true(gtk_label_get_selectable(GTK_LABEL(label)));
            g_assert_cmpstr(gtk_widget_get_tooltip_text(label), ==, literals[i]);
        }
    }
    gtk_window_destroy(window);
}

static void remount(void)
{
    AdwStyleManager *manager = adw_style_manager_get_default();
    AdwColorScheme prior = adw_style_manager_get_color_scheme(manager);
    adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
    IocTable *empty = g_new0(IocTable, 1);
    empty->columns = 1;
    empty->titles[0] = g_strdup("Unpopulated");
    GtkWindow *window = show(empty);
    GtkWidget *panel = gtk_window_get_child(window);
    g_assert_cmpuint(g_list_model_get_n_items(gtk_column_view_get_columns(grid(window))), ==, 1);
    g_assert_false(gtk_widget_get_sensitive(find(panel, GTK_TYPE_BUTTON, "Copy Value")));
    g_assert_false(gtk_widget_get_sensitive(find(panel, GTK_TYPE_MENU_BUTTON, "Copy Rows")));
    g_object_add_weak_pointer(G_OBJECT(panel), (gpointer *)&panel);
    gtk_window_set_child(window, ioc_table_view_new(sample()));
    WAIT(!panel);
    panel = gtk_window_get_child(window);
    gtk_widget_set_visible(panel, FALSE);
    adw_style_manager_set_color_scheme(manager, ADW_COLOR_SCHEME_FORCE_DARK);
    gtk_widget_set_visible(panel, TRUE);
    gtk_window_set_default_size(window, 360, 480);
    WAIT(gtk_widget_get_height(panel) >= 480);
    GtkWidget *label = find(GTK_WIDGET(grid(window)), GTK_TYPE_LABEL, "kiwi");
    g_assert_true(gtk_widget_grab_focus(gtk_widget_get_parent(label)));
    check_value(window, "kiwi");
    gtk_window_destroy(window);
    adw_style_manager_set_color_scheme(manager, prior);
}

static void fit_columns(void)
{
    IocTable *table = sample();
    g_free(table->cells[11].text);
    table->cells[11].text = g_strnfill(1024, 'W');
    GtkWindow *window = show(table);
    GtkColumnView *view = grid(window);
    GListModel *columns = gtk_column_view_get_columns(view);
    g_autoptr(GtkColumnViewColumn) first = g_list_model_get_item(columns, 0);
    g_autoptr(GtkColumnViewColumn) last = g_list_model_get_item(columns, 2);
    int compact = gtk_column_view_column_get_fixed_width(first);
    int wide = gtk_column_view_column_get_fixed_width(last);
    g_assert_cmpint(compact, >, 0);
    g_assert_cmpint(compact, <, 132);
    g_assert_cmpint(wide, >, compact);
    g_assert_cmpint(wide, <=, 360);
    g_assert_false(gtk_column_view_column_get_expand(last));
    g_assert_true(gtk_column_view_column_get_resizable(first));
    gtk_column_view_column_set_fixed_width(first, compact + 25);
    gtk_column_view_sort_by_column(view, last, GTK_SORT_DESCENDING);
    g_assert_cmpint(gtk_column_view_column_get_fixed_width(first), ==, compact + 25);
    gtk_window_destroy(window);
}

static void recycle(void)
{
    IocTable *table = g_new0(IocTable, 1);
    table->rows = IOC_TABLE_MAX_ROWS;
    table->columns = 4;
    table->cells = g_new0(IocTableCell, table->rows * table->columns);
    for (guint i = 0; i < table->rows * table->columns; i++)
        table->cells[i] = (IocTableCell){ g_strdup_printf("item %u", i), IOC_TABLE_TEXT };
    GtkWindow *window = show(table);
    GtkColumnView *view = grid(window);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_widget_get_parent(GTK_WIDGET(view)));
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(scroll), *v = gtk_scrolled_window_get_vadjustment(scroll);
    g_assert_cmpfloat(gtk_adjustment_get_upper(h), >, gtk_adjustment_get_page_size(h));
    g_assert_cmpfloat(gtk_adjustment_get_upper(v), >, gtk_adjustment_get_page_size(v));
    g_assert_null(find(GTK_WIDGET(view), GTK_TYPE_LABEL, "item 8191"));
    g_autoptr(GtkColumnViewColumn) column = g_list_model_get_item(gtk_column_view_get_columns(view), 3);
    gtk_column_view_scroll_to(view, table->rows - 1, column, GTK_LIST_SCROLL_FOCUS | GTK_LIST_SCROLL_SELECT, NULL);
    WAIT(gtk_adjustment_get_value(h) > 0 && gtk_adjustment_get_value(v) > 0);
    check_value(window, "item 8191");
    ctrl_c(GTK_WIDGET(view));
    clipboard(GTK_WIDGET(view), "item 8191");
    g_autoptr(GtkSelectionModel) selection = g_object_ref(gtk_column_view_get_model(view));
    gpointer weak = view;
    g_object_add_weak_pointer(G_OBJECT(view), &weak);
    gtk_window_destroy(window);
    WAIT(!weak);
    gtk_selection_model_unselect_all(selection);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    adw_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/table-view/pointer", isolated_pointer);
    g_test_add_func("/table-view/subprocess/clicks", pointer);
    g_test_add_func("/table-view/sort-copy", sort_copy);
    g_test_add_func("/table-view/focus-value", focus_value);
    g_test_add_func("/table-view/preview-limits", preview_limits);
    g_test_add_func("/table-view/html", html);
    g_test_add_func("/table-view/remount", remount);
    g_test_add_func("/table-view/recycle", recycle);
    g_test_add_func("/table-view/fit-columns", fit_columns);
    return g_test_run();
}
