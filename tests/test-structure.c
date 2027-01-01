/* Offline: build/broadway build/test-structure */
#include "window.h"
#include "recovery.h"
#include "gui-wait.h"
#include "test-tools.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 8, #condition)

static const char sample[] =
    "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
    "{\"id\":\"a\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Notes\"},"
    "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"first()\",\"outputs\":[],\"execution_count\":null},"
    "{\"id\":\"c\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"a🌍β\",\"execution_count\":7,"
    "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"saved\\n\"}]},"
    "{\"id\":\"d\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"last()\",\"outputs\":[],\"execution_count\":null},"
    "{\"id\":\"e\",\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"end\"}]}";

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static gboolean enabled(IocWindow *w, const char *name)
{
    if (!g_action_group_has_action(G_ACTION_GROUP(w), name))
        g_error("Missing win.%s", name);
    return g_action_group_get_action_enabled(G_ACTION_GROUP(w), name);
}

static IocWindow *open_book(const char *json)
{
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new(app, NULL);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(w)) && !w->busy);
    ioc_editor_reset(w, book);
    WAIT_UNTIL(!w->build_source);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_null(dialog(w));
    return w;
}

static void action(IocWindow *w, const char *name)
{
    g_assert_null(dialog(w));
    if (!enabled(w, name))
        g_error("win.%s disabled at cell %u", name, w->selected);
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
}

static void convert(IocWindow *w, const char *kind)
{
    g_assert_true(enabled(w, "convert"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.convert", "s", kind));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
}

static IocCell *cell(IocWindow *w, guint i)
{
    return ioc_notebook_cell(w->book, i);
}

static GtkTextBuffer *buffer(IocWindow *w, guint i)
{
    GtkWidget *input = ioc_editor_input(w, i);
    g_assert_true(GTK_IS_TEXT_VIEW(input));
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
}

typedef struct {
    IocCell *cell;
    GtkTextBuffer *buffer;
} Row;

static Row row(IocWindow *w, guint i)
{
    return (Row){ cell(w, i), buffer(w, i) };
}

static void same_row(IocWindow *w, guint i, Row before)
{
    g_assert_true(cell(w, i) == before.cell);
    g_assert_true(buffer(w, i) == before.buffer);
}

/* Single-letter fixture IDs in display order; '+' is a fresh ID, even after Cut. */
static void order(IocWindow *w, const char *ids)
{
    g_assert_null(dialog(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_cmpuint(ioc_notebook_count(w->book), ==, strlen(ids));
    g_assert_cmpuint(w->rows->len, ==, strlen(ids));
    for (guint i = 0; ids[i]; i++) {
        const char *id = ioc_cell_id(cell(w, i));
        g_assert_nonnull(id);
        if (ids[i] == '+') {
            g_assert_cmpstr(id, !=, "");
            if (strlen(id) == 1)
                g_assert_null(strchr("abcde", *id));
            for (guint j = 0; j < i; j++)
                g_assert_cmpstr(id, !=, ioc_cell_id(cell(w, j)));
        } else {
            char expected[] = { ids[i], 0 };
            g_assert_cmpstr(id, ==, expected);
        }
        GtkWidget *card = g_ptr_array_index(w->rows, i);
        GtkWidget *row = gtk_widget_get_parent(card);
        g_assert_true(gtk_widget_get_parent(row) == GTK_WIDGET(w->column));
        g_assert_true(gtk_widget_get_last_child(row) == card);
        GtkWidget *previous = i ? gtk_widget_get_parent(g_ptr_array_index(w->rows, i - 1)) : NULL;
        g_assert_true(gtk_widget_get_prev_sibling(row) == previous);
        GtkWidget *number = gtk_widget_get_prev_sibling(card);
        if (w->cell_numbers && !w->reading) {
            char expected[16];
            g_snprintf(expected, sizeof expected, "%u", i + 1);
            g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(number)), ==, expected);
        } else
            g_assert_null(number);
        g_assert_false(ioc_execution_pending(w, card));
        GtkTextBuffer *text = buffer(w, i);
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(text, &start, &end);
        g_autofree char *actual = gtk_text_buffer_get_text(text, &start, &end, TRUE);
        g_assert_cmpstr(actual, ==, ioc_cell_source(cell(w, i))->str);
    }
}

static void content(IocWindow *w, guint i, const char *kind, const char *source)
{
    g_assert_cmpstr(ioc_cell_kind(cell(w, i)), ==, kind);
    g_assert_cmpstr(ioc_cell_source(cell(w, i))->str, ==, source);
}

static void saved_result(IocWindow *w, guint i)
{
    content(w, i, "code", "a🌍β");
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell(w, i), &count));
    g_assert_cmpuint(count, ==, 7);
    g_assert_cmpuint(ioc_cell_output_count(cell(w, i)), ==, 1);
    yyjson_val *stream = yyjson_arr_get_first(ioc_cell_outputs(cell(w, i)));
    g_assert_cmpstr(yyjson_get_str(yyjson_obj_get(stream, "text")), ==, "saved\n");
}

static void no_result(IocWindow *w, guint i)
{
    guint64 count;
    g_assert_false(ioc_cell_execution_count(cell(w, i), &count));
    g_assert_cmpuint(ioc_cell_output_count(cell(w, i)), ==, 0);
}

static void selection(IocWindow *w, guint first, guint end)
{
    guint a, b;
    ioc_editor_selection(w, &a, &b);
    g_assert_cmpuint(a, ==, first);
    g_assert_cmpuint(b, ==, end);
}

static void assert_set(IocWindow *w, const GtkBitset *expected, guint anchor, guint last)
{
    g_assert_true(gtk_bitset_equals(w->selection, expected));
    g_assert_cmpuint(w->anchor, ==, anchor);
    g_assert_cmpuint(w->selected, ==, last);
    selection(w, gtk_bitset_get_minimum(expected), gtk_bitset_get_maximum(expected) + 1);
}

static void assert_clipboard(IocWindow *w, const char *expected)
{
    GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(w));
    g_auto(GValue) value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(gdk_clipboard_get_content(clipboard), &value, NULL));
    g_assert_cmpstr(g_value_get_string(&value), ==, expected);
}

static GtkWidget *find_button(GtkWidget *widget, const char *label)
{
    if (GTK_IS_BUTTON(widget) && (label ? !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label)
                                        : gtk_widget_has_css_class(widget, "destructive-action")))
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
    WAIT_UNTIL(dialog(w));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    const char *label = NULL;
    if (response) {
        label = adw_alert_dialog_get_response_label(alert, response);
        g_assert_nonnull(label);
    } else {
        /* A transform must not discard the old result before confirmation. */
        saved_result(w, 2);
    }
    GtkWidget *button = find_button(GTK_WIDGET(alert), label);
    g_assert_nonnull(button);
    g_signal_emit_by_name(button, "clicked");
    WAIT_UNTIL(!dialog(w));
}

static void collect_menu(GMenuModel *menu, GHashTable *items)
{
    for (int i = 0; menu && i < g_menu_model_get_n_items(menu); i++) {
        g_autofree char *name = NULL;
        if (g_menu_model_get_item_attribute(menu, i, G_MENU_ATTRIBUTE_ACTION, "s", &name)) {
            g_autoptr(GVariant) target = g_menu_model_get_item_attribute_value(menu, i, G_MENU_ATTRIBUTE_TARGET, NULL);
            g_hash_table_add(items, g_action_print_detailed_name(name, target));
        }
        g_autoptr(GMenuLinkIter) links = g_menu_model_iterate_item_links(menu, i);
        while (g_menu_link_iter_next(links)) {
            g_autoptr(GMenuModel) child = g_menu_link_iter_get_value(links);
            collect_menu(child, items);
        }
    }
}

static void collect_menus(GtkWidget *widget, GHashTable *items)
{
    if (GTK_IS_MENU_BUTTON(widget))
        collect_menu(gtk_menu_button_get_menu_model(GTK_MENU_BUTTON(widget)), items);
    for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c))
        collect_menus(c, items);
}

static void menus(void)
{
    IocWindow *w = open_book(sample);
    g_autoptr(GHashTable) items = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    collect_menus(GTK_WIDGET(w), items);
    const char *names[] = {
        "win.previous", "win.next", "win.move-up", "win.move-down", "win.delete",
        "win.undo-cells", "win.redo-cells", "win.copy-cells", "win.cut-cells", "win.paste-cells",
        "win.duplicate", "win.split", "win.merge", "win.convert::code", "win.convert::raw", "win.convert::markdown",
    };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        if (!g_hash_table_contains(items, names[i]))
            g_error("Missing menu item for %s", names[i]);
    }
    const GVariantType *type = g_action_group_get_action_parameter_type(G_ACTION_GROUP(w), "convert");
    g_assert_nonnull(type);
    g_assert_true(g_variant_type_equal(type, G_VARIANT_TYPE_STRING));
    g_assert_false(enabled(w, "undo-cells"));
    g_assert_false(enabled(w, "redo-cells"));
    g_assert_false(enabled(w, "merge"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void navigation(void)
{
    IocWindow *w = open_book(sample);
    selection(w, 0, 1);
    g_assert_false(enabled(w, "previous"));
    g_assert_false(enabled(w, "extend-up"));
    action(w, "next");
    selection(w, 1, 2);
    action(w, "extend-down");
    selection(w, 1, 3);
    g_assert_true(enabled(w, "merge"));
    action(w, "extend-down");
    selection(w, 1, 4);
    action(w, "extend-up");
    selection(w, 1, 3);
    action(w, "extend-down");
    action(w, "next");
    selection(w, 4, 5);
    g_assert_false(enabled(w, "next"));
    g_assert_false(enabled(w, "extend-down"));
    action(w, "previous");
    action(w, "extend-up");
    selection(w, 2, 4);
    action(w, "previous");
    selection(w, 1, 2);
    order(w, "abcde");
    g_assert_false(ioc_notebook_is_dirty(w->book));
    g_assert_false(enabled(w, "undo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void early_select_all(void)
{
    IocWindow *w = open_book(sample);
    const guint n = 48;
    g_autoptr(GtkBitset) old = gtk_bitset_new_range(0, 2);
    g_autoptr(GtkBitset) all = gtk_bitset_new_range(0, n);
    for (guint i = 0; i < 3; i++) {
        IocNotebook *book = ioc_notebook_new();
        for (guint j = 1; j < n; j++)
            g_assert_nonnull(ioc_notebook_insert(book, j, "raw"));
        ioc_editor_reset(w, book);
        ioc_editor_select_range(w, 1, 0);
        action(w, "select-cells");
        g_assert_cmpuint(w->rows->len, ==, 2);
        assert_set(w, old, 1, 0);
        WAIT_UNTIL(w->rows->len > 2);
        g_assert_cmpuint(w->rows->len, <, n);
        assert_set(w, old, 1, 0);
        if (i == 1)
            ioc_editor_focus(w, 2);
        if (i == 2)
            g_assert_true(ioc_cell_set_source(cell(w, n - 1), "changed", -1, NULL));
        WAIT_UNTIL(!w->build_source);
        g_assert_cmpuint(w->rows->len, ==, n);
        if (!i)
            assert_set(w, all, 0, n - 1);
        else if (i == 1)
            selection(w, 2, 3);
        else
            assert_set(w, old, 1, 0);
    }
    gtk_window_destroy(GTK_WINDOW(w));
}

static void markdown_redo(void)
{
    IocWindow *w = open_book(sample);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.insert", "s", "markdown"));
    IocCell *inserted = cell(w, 1);
    action(w, "undo-cells");
    action(w, "redo-cells");
    g_assert_true(cell(w, 1) == inserted);
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
    g_assert_true(focus == ioc_editor_input(w, 1));
    g_assert_true(gtk_widget_is_visible(focus));
    g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(focus)));
    g_signal_emit_by_name(focus, "insert-at-cursor", "x");
    content(w, 1, "markdown", "x");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void input_timeout(void *data)
{
    g_error("No Broadway acknowledgement for %s", (const char *)data);
}

static void send_input(IocWindow *w, GSubprocess *driver, GMainLoop *loop, const char *event,
                       double x, double y, GdkModifierType state)
{
    double dx, dy;
    gtk_native_get_surface_transform(GTK_NATIVE(w), &dx, &dy);
    GOutputStream *stream = g_subprocess_get_stdin_pipe(driver);
    g_assert_true(g_output_stream_printf(stream, NULL, NULL, NULL, "%s %d %d %u\n",
                                         event, (int)(dx + x), (int)(dy + y), state));
    guint timeout = g_timeout_add_once(5000, input_timeout, (gpointer)event);
    g_main_loop_run(loop);
    g_source_remove(timeout);
}

static void click_at(IocWindow *w, GSubprocess *driver, GMainLoop *loop, GtkWidget *target, GdkModifierType state)
{
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(target, GTK_WIDGET(w), &bounds));
    send_input(w, driver, loop, "click", bounds.origin.x + MIN(24, bounds.size.width / 2),
               bounds.origin.y + bounds.size.height / 2, state);
}

static void pointer_zoom(IocWindow *w, GSubprocess *driver, GMainLoop *loop)
{
    graphene_rect_t view, card;
    g_assert_true(gtk_widget_compute_bounds(w->scroll, GTK_WIDGET(w), &view));
    g_assert_true(gtk_widget_compute_bounds(g_ptr_array_index(w->rows, 1), GTK_WIDGET(w), &card));
    double x = card.origin.x + card.size.width / 2, y = card.origin.y + card.size.height / 2;
    double left = view.origin.x + 24, right = view.origin.x + view.size.width - 24;
    g_assert_cmpfloat(left, <, card.origin.x);
    g_assert_cmpfloat(right, >, card.origin.x + card.size.width);
    g_assert_cmpfloat(y, >, view.origin.y);
    g_assert_cmpfloat(y, <, view.origin.y + view.size.height);

    /* Scroll down before sending an upward event so we do not start the
     * scroller's kinetic overshoot at the top of the notebook. */
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    double before = gtk_adjustment_get_value(adj);
    g_assert_cmpfloat(gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj), >, before);
    send_input(w, driver, loop, "down", left, y, 0);
    WAIT_UNTIL(gtk_adjustment_get_value(adj) > before);
    g_assert_cmpuint(w->zoom, ==, 100);
    send_input(w, driver, loop, "up", x, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, ==, 100);
    g_assert_true(enabled(w, "zoom-in"));
    send_input(w, driver, loop, "up", left, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, >, 100);
    g_assert_true(enabled(w, "zoom-out"));
    g_assert_true(enabled(w, "zoom-reset"));
    send_input(w, driver, loop, "down", right, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, ==, 100);

    send_input(w, driver, loop, "=", x, y, GDK_CONTROL_MASK);
    guint first = w->zoom;
    g_assert_cmpuint(first, >, 100);
    send_input(w, driver, loop, "+", x, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, >, first);
    /* The input-only driver doesn't acknowledge frames. Flush the layout
     * before targeting the scaled fourth editor. */
    GtkWidget *window = GTK_WIDGET(w);
    gtk_widget_allocate(window, gtk_widget_get_width(window), gtk_widget_get_height(window), -1, NULL);
    click_at(w, driver, loop, ioc_editor_input(w, 3), 0);
    selection(w, 3, 4);
    g_assert_true(w->hover_card == g_ptr_array_index(w->rows, 3));
    send_input(w, driver, loop, "-", x, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, ==, first);
    send_input(w, driver, loop, "0", x, y, GDK_CONTROL_MASK);
    g_assert_cmpuint(w->zoom, ==, 100);
}

static void pointer_selection(void)
{
    IocWindow *w = open_book(sample);
    g_autoptr(GVariant) numbers = g_action_group_get_action_state(G_ACTION_GROUP(w), "cell-numbers");
    action(w, "cell-numbers");
    g_autoptr(GVariant) toggled = g_action_group_get_action_state(G_ACTION_GROUP(w), "cell-numbers");
    g_assert_cmpint(g_variant_get_boolean(toggled), !=, g_variant_get_boolean(numbers));

    /* Leave space on both sides of the clamp and below the five sample cards. */
    gtk_widget_set_size_request(GTK_WIDGET(w), 1500, -1);
    gtk_widget_set_margin_bottom(g_ptr_array_index(w->rows, 4), 800);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(w));

    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(keys, "key-released", G_CALLBACK(g_main_loop_quit), loop);
    gtk_widget_add_controller(GTK_WIDGET(w), keys);
    g_autofree char *tool = test_tool("control-pointer");
    g_autoptr(GSubprocess) driver = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE, NULL, tool, NULL);
    g_assert_nonnull(driver);
    GtkWidget *card = g_ptr_array_index(w->rows, 2);
    GtkWidget *rail = g_object_get_data(G_OBJECT(card), "input-rail");
    GtkWidget *out = g_object_get_data(G_OBJECT(card), "output-rail");
    GtkWidget *preview = g_object_get_data(G_OBJECT(g_ptr_array_index(w->rows, 0)), "markdown-preview");

    click_at(w, driver, loop, gtk_widget_get_prev_sibling(card), 0);
    selection(w, 2, 3);
    click_at(w, driver, loop, ioc_editor_input(w, 1), 0);
    selection(w, 1, 2);
    click_at(w, driver, loop, rail, GDK_SHIFT_MASK);
    selection(w, 1, 3);
    click_at(w, driver, loop, preview, GDK_SHIFT_MASK);
    selection(w, 0, 2);
    click_at(w, driver, loop, out, GDK_SHIFT_MASK);
    selection(w, 1, 3);
    click_at(w, driver, loop, ioc_editor_input(w, 1), 0);
    selection(w, 1, 2);
    click_at(w, driver, loop, ioc_editor_input(w, 2), GDK_SHIFT_MASK);
    selection(w, 1, 3);
    g_assert_false(gtk_text_buffer_get_has_selection(buffer(w, 2)));
    click_at(w, driver, loop, ioc_editor_input(w, 4), GDK_SHIFT_MASK);
    selection(w, 1, 5);
    click_at(w, driver, loop, ioc_editor_input(w, 4), 0);
    selection(w, 4, 5);

    /* Add a range without replacing the previous selection or filling the gap. */
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(4, 1);
    click_at(w, driver, loop, preview, GDK_CONTROL_MASK);
    gtk_bitset_add(set, 0);
    assert_set(w, set, 0, 0);
    click_at(w, driver, loop, rail, GDK_CONTROL_MASK | GDK_SHIFT_MASK);
    gtk_bitset_add_range(set, 1, 2);
    assert_set(w, set, 0, 2);
    click_at(w, driver, loop, preview, GDK_CONTROL_MASK);
    gtk_bitset_remove(set, 0);
    assert_set(w, set, 2, 2);

    /* Within the active editor Shift still extends a text selection. */
    ioc_editor_focus(w, 1);
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer(w, 1), &end);
    gtk_text_buffer_place_cursor(buffer(w, 1), &end);
    click_at(w, driver, loop, ioc_editor_input(w, 1), GDK_SHIFT_MASK);
    selection(w, 1, 2);
    g_assert_true(gtk_text_buffer_get_has_selection(buffer(w, 1)));
    pointer_zoom(w, driver, loop);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    g_assert_true(g_output_stream_close(g_subprocess_get_stdin_pipe(driver), NULL, NULL));
    g_assert_true(g_subprocess_wait_check(driver, NULL, NULL));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void moves(void)
{
    IocWindow *w = open_book(sample);
    action(w, "cell-numbers");
    order(w, "abcde");
    Row heading = row(w, 0), middle = row(w, 2), tail = row(w, 4);
    ioc_editor_select_range(w, 3, 1);
    selection(w, 1, 4);
    action(w, "move-up");
    selection(w, 0, 3);
    order(w, "bcdae");
    same_row(w, 1, middle);
    same_row(w, 3, heading);
    same_row(w, 4, tail);
    g_assert_false(enabled(w, "move-up"));
    action(w, "move-down");
    selection(w, 1, 4);
    order(w, "abcde");
    action(w, "move-down");
    selection(w, 2, 5);
    order(w, "aebcd");
    g_assert_false(enabled(w, "move-down"));
    same_row(w, 1, tail);
    same_row(w, 3, middle);
    action(w, "undo-cells");
    order(w, "abcde");
    same_row(w, 2, middle);
    same_row(w, 4, tail);
    action(w, "redo-cells");
    order(w, "aebcd");
    saved_result(w, 3);
    same_row(w, 3, middle);
    g_assert_false(enabled(w, "redo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void delete_edit(void)
{
    IocWindow *w = open_book(sample);
    action(w, "cell-numbers");
    Row heading = row(w, 0), following = row(w, 3);
    ioc_editor_focus(w, 1);
    action(w, "delete");
    respond(w, "cancel");
    order(w, "abcde");
    g_assert_false(enabled(w, "undo-cells"));
    ioc_editor_select_range(w, 1, 2);
    action(w, "delete");
    respond(w, "delete");
    order(w, "ade");
    same_row(w, 1, following);
    ioc_editor_focus(w, 1);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(following.buffer, &start);
    gtk_text_buffer_insert(following.buffer, &start, "# edit\n", -1);
    action(w, "undo-cells");
    order(w, "abcde");
    same_row(w, 0, heading);
    same_row(w, 3, following);
    content(w, 3, "code", "# edit\nlast()");
    saved_result(w, 2);
    g_assert_true(ioc_notebook_is_dirty(w->book));
    gtk_text_buffer_undo(following.buffer);
    content(w, 3, "code", "last()");
    g_assert_false(ioc_notebook_is_dirty(w->book));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void delete_save_as(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-structure-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "deleted.ipynb", NULL);
    IocWindow *w = open_book(sample);
    Row tail = row(w, 4);
    ioc_editor_focus(w, 2);
    action(w, "delete");
    respond(w, "delete");
    order(w, "abde");
    ioc_window_save(w, path);
    WAIT_UNTIL(!w->busy);
    g_assert_cmpstr(ioc_notebook_path(w->book), ==, path);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    same_row(w, 3, tail);
    action(w, "undo-cells");
    order(w, "abcde");
    same_row(w, 4, tail);
    saved_result(w, 2);
    g_assert_true(ioc_notebook_is_dirty(w->book));
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    g_assert_nonnull(disk);
    g_assert_cmpuint(ioc_notebook_count(disk), ==, 4);
    g_assert_cmpstr(ioc_cell_id(ioc_notebook_cell(disk, 2)), ==, "d");
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void paste(IocWindow *w)
{
    guint before = ioc_notebook_count(w->book);
    WAIT_UNTIL(enabled(w, "paste-cells"));
    action(w, "paste-cells");
    WAIT_UNTIL(dialog(w) || ioc_notebook_count(w->book) != before);
}

static void clipboard(void)
{
    IocWindow *source = open_book(sample);
    IocWindow *w = open_book(sample);
    Row following = row(w, 3);
    ioc_editor_select_range(source, 2, 0);
    action(source, "copy-cells");
    order(source, "abcde");
    g_assert_false(ioc_notebook_is_dirty(source->book));
    g_assert_false(enabled(source, "undo-cells"));
    ioc_editor_select_range(w, 2, 1);
    paste(w);
    order(w, "abc+++de");
    content(w, 3, "markdown", "# Notes");
    content(w, 4, "code", "first()");
    saved_result(w, 5);
    same_row(w, 6, following);
    action(w, "undo-cells");
    order(w, "abcde");
    same_row(w, 3, following);
    ioc_editor_select_range(w, 1, 2);
    action(w, "cut-cells");
    order(w, "ade");
    g_assert_false(enabled(w, "redo-cells"));
    same_row(w, 1, following);
    ioc_editor_focus(w, 1);
    paste(w);
    order(w, "ad++e");
    content(w, 2, "code", "first()");
    saved_result(w, 3);
    action(w, "undo-cells");
    order(w, "ade");
    action(w, "undo-cells");
    order(w, "abcde");
    saved_result(w, 2);
    same_row(w, 3, following);
    gtk_window_destroy(GTK_WINDOW(source));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void duplicate(void)
{
    IocWindow *w = open_book(sample);
    Row following = row(w, 2);
    ioc_editor_select_range(w, 0, 1);
    action(w, "duplicate");
    order(w, "ab++cde");
    content(w, 2, "markdown", "# Notes");
    content(w, 3, "code", "first()");
    same_row(w, 4, following);
    action(w, "undo-cells");
    order(w, "abcde");
    g_assert_false(ioc_notebook_is_dirty(w->book));
    action(w, "redo-cells");
    order(w, "ab++cde");
    same_row(w, 4, following);
    saved_result(w, 4);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void disjoint_actions(void)
{
    IocWindow *w = open_book(sample);
    Row gap = row(w, 2), tail = row(w, 4);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 3);
    gtk_bitset_add(set, 1);
    ioc_editor_select_set(w, set, 3, 1);
    const char *disabled[] = { "move-up", "move-down", "merge", "convert", "split" };
    for (guint i = 0; i < G_N_ELEMENTS(disabled); i++)
        g_assert_false(enabled(w, disabled[i]));
    action(w, "duplicate");
    order(w, "abcd++e");
    selection(w, 4, 6);
    content(w, 4, "code", "first()");
    content(w, 5, "code", "last()");
    same_row(w, 2, gap);
    same_row(w, 6, tail);
    action(w, "undo-cells");
    assert_set(w, set, 3, 1);
    action(w, "redo-cells");
    order(w, "abcd++e");
    action(w, "undo-cells");
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.insert-above", "s", "markdown"));
    order(w, "a+bcde");
    content(w, 1, "markdown", "");
    selection(w, 1, 2);
    same_row(w, 3, gap);
    action(w, "undo-cells");
    assert_set(w, set, 3, 1);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.insert", "s", "raw"));
    order(w, "abcd+e");
    content(w, 4, "raw", "");
    action(w, "undo-cells");
    assert_set(w, set, 3, 1);
    action(w, "extend-down");
    selection(w, 2, 4);
    g_assert_true(enabled(w, "merge"));
    g_assert_true(enabled(w, "move-up"));
    same_row(w, 2, gap);
    same_row(w, 4, tail);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void disjoint_clipboard(void)
{
    IocWindow *source = open_book(sample);
    IocWindow *w = open_book(sample);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 4);
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 2);
    ioc_editor_select_set(source, set, 2, 0);
    action(source, "copy-cells");
    assert_clipboard(source, "# Notes\na🌍β\nend");
    g_assert_false(enabled(source, "undo-cells"));
    g_autoptr(GtkBitset) dest = gtk_bitset_new_empty();
    gtk_bitset_add(dest, 1);
    gtk_bitset_add(dest, 3);
    ioc_editor_select_set(w, dest, 3, 1);
    paste(w);
    order(w, "abcd+++e");
    content(w, 4, "markdown", "# Notes");
    saved_result(w, 5);
    content(w, 6, "raw", "end");
    action(w, "undo-cells");
    assert_set(w, dest, 3, 1);
    Row gap = row(w, 2);
    action(w, "cut-cells");
    order(w, "ace");
    same_row(w, 1, gap);
    assert_clipboard(w, "first()\nlast()");
    action(w, "undo-cells");
    order(w, "abcde");
    assert_set(w, dest, 3, 1);
    same_row(w, 2, gap);
    gtk_text_buffer_set_text(gap.buffer, "unrelated", -1);
    action(w, "redo-cells");
    order(w, "ace");
    same_row(w, 1, gap);
    content(w, 1, "code", "unrelated");
    assert_clipboard(w, "first()\nlast()");
    paste(w);
    order(w, "ac++e");
    content(w, 2, "code", "first()");
    content(w, 3, "code", "last()");
    gtk_window_destroy(GTK_WINDOW(source));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void disjoint_delete(void)
{
    IocWindow *w = open_book(sample);
    Row gap = row(w, 1), tail = row(w, 4);
    IocCell *result = cell(w, 2);
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(2, 2);
    gtk_bitset_add(set, 0);
    ioc_editor_select_set(w, set, 3, 0);
    action(w, "delete");
    g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog(w))), ==, "Delete 3 Cells?");
    respond(w, "cancel");
    order(w, "abcde");
    g_assert_false(enabled(w, "undo-cells"));
    action(w, "delete");
    gtk_text_buffer_set_text(buffer(w, 2), "late paste", -1);
    ioc_editor_focus(w, 1);
    respond(w, "delete");
    order(w, "be");
    same_row(w, 0, gap);
    same_row(w, 1, tail);
    gtk_text_buffer_set_text(gap.buffer, "gap edit", -1);
    action(w, "undo-cells");
    order(w, "abcde");
    assert_set(w, set, 3, 0);
    g_assert_false(enabled(w, "undo-cells"));
    g_assert_true(cell(w, 2) == result);
    content(w, 2, "code", "late paste");
    GtkWidget *card = g_ptr_array_index(w->rows, 2);
    GtkLabel *status = g_object_get_data(G_OBJECT(card), "status");
    g_assert_cmpstr(gtk_label_get_text(status), ==, "Output from earlier source");
    gtk_text_buffer_set_text(buffer(w, 3), "newest", -1);
    action(w, "redo-cells");
    respond(w, "cancel");
    order(w, "abcde");
    action(w, "redo-cells");
    gtk_text_buffer_set_text(buffer(w, 3), "newer still", -1);
    respond(w, "redo");
    order(w, "abcde");
    action(w, "redo-cells");
    respond(w, "redo");
    order(w, "be");
    action(w, "undo-cells");
    assert_set(w, set, 3, 0);
    same_row(w, 1, gap);
    same_row(w, 4, tail);
    content(w, 1, "code", "gap edit");
    content(w, 3, "code", "newer still");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void disjoint_numbering(void)
{
    IocWindow *w = open_book(sample);
    action(w, "cell-numbers");
    ioc_editor_select_range(w, 0, 4);
    action(w, "duplicate");
    order(w, "abcde+++++");
    Row gap = row(w, 3);
    GtkWidget *card = w->rows->pdata[3];
    GtkLabel *number = GTK_LABEL(gtk_widget_get_prev_sibling(card));
    g_assert_cmpint(gtk_label_get_width_chars(number), ==, 2);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 2);
    gtk_bitset_add(set, 6);
    ioc_editor_select_set(w, set, 2, 6);
    action(w, "delete");
    respond(w, "delete");
    order(w, "abde++++");
    same_row(w, 2, gap);
    g_assert_cmpint(gtk_label_get_width_chars(number), ==, 1);
    gtk_test_accessible_assert_property(card, GTK_ACCESSIBLE_PROPERTY_LABEL, "Code cell 3 of 8");
    gtk_test_accessible_assert_property(ioc_editor_input(w, 2), GTK_ACCESSIBLE_PROPERTY_LABEL, "Code cell 3 of 8");
    action(w, "undo-cells");
    order(w, "abcde+++++");
    same_row(w, 3, gap);
    g_assert_cmpint(gtk_label_get_width_chars(number), ==, 2);
    gtk_test_accessible_assert_property(card, GTK_ACCESSIBLE_PROPERTY_LABEL, "Code cell 4 of 10");
    gtk_test_accessible_assert_property(ioc_editor_input(w, 3), GTK_ACCESSIBLE_PROPERTY_LABEL, "Code cell 4 of 10");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void noncode_outputs(void)
{
    const char json[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"x\",\"outputs\":[{\"custom\":-0}]},"
        "{\"id\":\"b\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"y\",\"outputs\":[{}],\"execution_count\":7}]}";
    IocWindow *w = open_book(json);
    for (guint i = 0; i < 2; i++) {
        GtkTextBuffer *text = buffer(w, i);
        gtk_text_buffer_insert_at_cursor(text, "!", -1);
        g_assert_null(g_object_get_data(G_OBJECT(w->rows->pdata[i]), "output-source"));
        g_assert_null(ioc_cell_outputs(cell(w, i)));
        g_assert_cmpuint(ioc_cell_output_count(cell(w, i)), ==, 0);
        gtk_text_buffer_undo(text);
        g_assert_false(ioc_notebook_is_dirty(w->book));
    }
    for (guint i = 0; i < 2; i++) {
        gtk_text_buffer_redo(buffer(w, i));
        g_assert_nonnull(strchr(ioc_cell_source(cell(w, i))->str, '!'));
    }
    g_assert_true(ioc_notebook_is_dirty(w->book));
    g_autofree char *saved = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(strstr(saved, "\"outputs\":[{\"custom\":-0}]"));
    g_assert_nonnull(strstr(saved, "\"outputs\":[{}],\"execution_count\":7"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void disjoint_stale_delete(void)
{
    IocWindow *w = open_book(sample);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 1, 3);
    action(w, "delete");
    g_assert_true(ioc_notebook_move(w->book, 3, 4));
    ioc_editor_reorder(w, 3, 4);
    ioc_editor_focus(w, 1);
    respond(w, "delete");
    order(w, "abced");
    g_assert_false(enabled(w, "undo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void split_utf8(void)
{
    IocWindow *w = open_book(sample);
    Row following = row(w, 3);
    ioc_editor_focus(w, 2);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_offset(buffer(w, 2), &cursor, 2); /* byte 5, after 🌍 */
    gtk_text_buffer_place_cursor(buffer(w, 2), &cursor);
    action(w, "split");
    respond(w, NULL);
    order(w, "abc+de");
    content(w, 2, "code", "a🌍");
    content(w, 3, "code", "β");
    no_result(w, 2);
    no_result(w, 3);
    same_row(w, 4, following);
    action(w, "undo-cells");
    order(w, "abcde");
    saved_result(w, 2);
    same_row(w, 3, following);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void merge(void)
{
    IocWindow *w = open_book(sample);
    Row tail = row(w, 4);
    ioc_editor_focus(w, 1);
    g_assert_false(enabled(w, "merge"));
    ioc_editor_select_range(w, 3, 1);
    g_assert_false(enabled(w, "split"));
    action(w, "merge");
    respond(w, NULL);
    order(w, "abe");
    content(w, 1, "code", "first()\na🌍β\nlast()");
    no_result(w, 1);
    same_row(w, 2, tail);
    action(w, "undo-cells");
    order(w, "abcde");
    saved_result(w, 2);
    same_row(w, 4, tail);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void conversion(void)
{
    IocWindow *w = open_book(sample);
    Row following = row(w, 3);
    ioc_editor_select_range(w, 1, 2);
    convert(w, "markdown");
    respond(w, NULL);
    order(w, "abcde");
    content(w, 1, "markdown", "first()");
    content(w, 2, "markdown", "a🌍β");
    no_result(w, 2);
    action(w, "undo-cells");
    order(w, "abcde");
    saved_result(w, 2);
    content(w, 1, "code", "first()");
    same_row(w, 3, following);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    ioc_editor_focus(w, 1);
    convert(w, "raw");
    content(w, 1, "raw", "first()");
    convert(w, "code");
    content(w, 1, "code", "first()");
    no_result(w, 1);
    action(w, "undo-cells");
    content(w, 1, "raw", "first()");
    action(w, "redo-cells");
    order(w, "abcde");
    content(w, 1, "code", "first()");
    same_row(w, 3, following);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void stale_result(IocWindow *w, guint i)
{
    content(w, i, "code", "edited");
    g_assert_cmpuint(ioc_cell_output_count(cell(w, i)), ==, 1);
    GtkWidget *card = g_ptr_array_index(w->rows, i);
    GtkLabel *status = g_object_get_data(G_OBJECT(card), "status");
    g_assert_cmpstr(gtk_label_get_text(status), ==, "Output from earlier source");
    g_assert_cmpstr(g_object_get_data(G_OBJECT(card), "output-source"), ==, "a🌍β");
}

static void mixed_code_conversion(void)
{
    IocWindow *w = open_book(sample);
    Row kept = row(w, 2);
    gtk_text_buffer_set_text(kept.buffer, "edited", -1);
    stale_result(w, 2);
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(1, 4);
    ioc_editor_select_set(w, set, 4, 2);
    convert(w, "code");
    order(w, "abcde");
    assert_set(w, set, 1, 4);
    content(w, 4, "code", "end");
    no_result(w, 4);
    stale_result(w, 2);

    action(w, "undo-cells");
    assert_set(w, set, 4, 2);
    content(w, 4, "raw", "end");
    stale_result(w, 2);
    action(w, "redo-cells");
    assert_set(w, set, 1, 4);
    content(w, 4, "code", "end");
    stale_result(w, 2);
    gtk_text_buffer_set_text(buffer(w, 2), "a🌍β", -1);
    saved_result(w, 2);
    GtkWidget *card = g_ptr_array_index(w->rows, 2);
    GtkLabel *status = g_object_get_data(G_OBJECT(card), "status");
    g_assert_cmpstr(gtk_label_get_text(status), ==, "");

    action(w, "undo-cells");
    g_assert_null(dialog(w));
    assert_set(w, set, 4, 2);
    same_row(w, 2, kept);
    saved_result(w, 2);
    action(w, "redo-cells");
    assert_set(w, set, 1, 4);
    same_row(w, 2, kept);
    saved_result(w, 2);

    /* Edits on the converted member still require confirmation. */
    gtk_text_buffer_insert_at_cursor(buffer(w, 4), "X", -1);
    action(w, "undo-cells");
    respond(w, "cancel");
    content(w, 4, "code", "Xend");
    action(w, "undo-cells");
    respond(w, "undo");
    content(w, 4, "raw", "end");
    action(w, "redo-cells");
    content(w, 4, "code", "Xend");
    same_row(w, 2, kept);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void mixed_history(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-structure-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "mixed.ipynb", NULL);
    IocWindow *w = open_book(sample);
    Row first = row(w, 1), last = row(w, 3);
    GtkWidget *result = g_ptr_array_index(w->rows, 2);
    gtk_text_buffer_insert_at_cursor(first.buffer, "Z", -1);
    gtk_text_buffer_undo(first.buffer);
    gtk_text_buffer_insert_at_cursor(last.buffer, "X", -1);
    ioc_editor_select_range(w, 4, 0);
    guint64 revision = ioc_notebook_revision(w->book);
    convert(w, "code"); /* Only the first and last cells change. */
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision + 1);
    same_row(w, 3, last);
    gtk_text_buffer_insert_at_cursor(last.buffer, "Y", -1);
    for (guint i = 0; i < 6; i++) {
        if (i == 2) {
            ioc_window_save(w, path);
            WAIT_UNTIL(!w->busy);
            g_assert_cmpstr(ioc_notebook_path(w->book), ==, path);
        }
        gboolean redo = i % 2;
        action(w, redo ? "redo-cells" : "undo-cells");
        order(w, "abcde");
        selection(w, 0, 5);
        content(w, 0, redo ? "code" : "markdown", "# Notes");
        content(w, 4, redo ? "code" : "raw", "end");
        same_row(w, 1, first);
        same_row(w, 3, last);
        g_assert_true(g_ptr_array_index(w->rows, 2) == result);
        saved_result(w, 2);
        content(w, 3, "code", "XYlast()");
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark(last.buffer, &cursor, gtk_text_buffer_get_insert(last.buffer));
        g_assert_cmpint(gtk_text_iter_get_offset(&cursor), ==, 2);
        g_assert_true(gtk_text_buffer_get_can_undo(last.buffer));
        g_assert_true(gtk_text_buffer_get_can_redo(first.buffer));
        if (i >= 2)
            g_assert_cmpint(ioc_notebook_is_dirty(w->book), ==, !redo);
    }
    gtk_text_buffer_redo(first.buffer);
    action(w, "undo-cells");
    same_row(w, 1, first);
    content(w, 1, "code", "Zfirst()");
    gtk_text_buffer_undo(last.buffer);
    if (gtk_text_buffer_get_can_undo(last.buffer))
        gtk_text_buffer_undo(last.buffer);
    action(w, "redo-cells");
    same_row(w, 3, last);
    content(w, 3, "code", "last()");
    content(w, 1, "code", "Zfirst()");
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void edited_inverse(void)
{
    IocWindow *w = open_book(sample);
    ioc_editor_focus(w, 1);
    action(w, "duplicate");
    gtk_text_buffer_set_text(buffer(w, 2), "newer", -1);
    action(w, "undo-cells");
    respond(w, "cancel");
    order(w, "ab+cde");
    content(w, 2, "code", "newer");
    action(w, "undo-cells");
    respond(w, "undo");
    order(w, "abcde");
    action(w, "redo-cells");
    content(w, 2, "code", "newer");
    action(w, "delete");
    gtk_text_buffer_set_text(buffer(w, 2), "last paste", -1);
    respond(w, "delete");
    order(w, "abcde");
    action(w, "undo-cells");
    content(w, 2, "code", "last paste");
    ioc_editor_reset(w, ioc_notebook_new());
    g_assert_false(enabled(w, "undo-cells"));
    g_assert_false(enabled(w, "redo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void stale_transform(void)
{
    IocWindow *w = open_book(sample);
    ioc_editor_select_range(w, 0, 4);
    Row kept = row(w, 4);
    convert(w, "raw");
    gtk_text_buffer_set_text(buffer(w, 2), "late edit", -1);
    respond(w, "transform");
    order(w, "abcde");
    content(w, 0, "markdown", "# Notes");
    content(w, 2, "code", "late edit");
    same_row(w, 4, kept);
    g_assert_cmpuint(ioc_cell_output_count(cell(w, 2)), ==, 1);
    g_assert_false(enabled(w, "undo-cells"));
    ioc_editor_focus(w, 2);
    action(w, "delete");
    respond(w, "delete");
    action(w, "undo-cells");
    GtkWidget *card = g_ptr_array_index(w->rows, 2);
    GtkLabel *status = g_object_get_data(G_OBJECT(card), "status");
    g_assert_cmpstr(gtk_label_get_text(status), ==, "Output from earlier source");
    gtk_text_buffer_set_text(buffer(w, 2), "a🌍β", -1);
    g_assert_cmpstr(gtk_label_get_text(status), ==, "");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void role_state(IocWindow *w, const char *expected, gboolean editable)
{
    g_assert_cmpint(enabled(w, "slide-role"), ==, editable);
    g_autoptr(GVariant) state = g_action_group_get_action_state(G_ACTION_GROUP(w), "slide-role");
    g_assert_cmpstr(g_variant_get_string(state, NULL), ==, expected);
}

static void set_role(IocWindow *w, const char *role)
{
    g_assert_true(enabled(w, "slide-role"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.slide-role", "s", role));
    g_assert_null(dialog(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    role_state(w, role, TRUE);
    g_assert_cmpstr(ioc_cell_slide_type(cell(w, w->selected)), ==, role);
}

static void slide_history(void)
{
    IocWindow *w = open_book(sample);
    role_state(w, "-", TRUE);
    set_role(w, "slide");
    ioc_editor_focus(w, 2);
    role_state(w, "-", TRUE);
    Row code = row(w, 2);
    GtkWidget *card = g_ptr_array_index(w->rows, 2);
    ioc_editor_slide_markers(w, TRUE);
    GtkWidget *marker = gtk_widget_get_first_child(gtk_widget_get_parent(card));
    g_assert_true(gtk_widget_has_css_class(marker, "continue"));
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    g_assert_nonnull(output);
    yyjson_val *results = ioc_cell_outputs(code.cell);
    guint64 epoch = w->structure_epoch;
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset(code.buffer, &a, 1);
    gtk_text_buffer_get_iter_at_offset(code.buffer, &b, 2);
    gtk_text_buffer_select_range(code.buffer, &a, &b);
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
    set_role(w, "fragment");
    g_assert_true(gtk_widget_has_css_class(marker, "fragment"));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(w)) == focus);
    g_assert_true(gtk_text_buffer_get_selection_bounds(code.buffer, &a, &b));
    g_assert_cmpint(gtk_text_iter_get_offset(&a), ==, 1);
    g_assert_cmpint(gtk_text_iter_get_offset(&b), ==, 2);
    g_assert_cmpuint(ioc_cell_revision(code.cell), ==, 0);
    saved_result(w, 2);
    gtk_text_buffer_place_cursor(code.buffer, &a);
    gtk_text_buffer_insert_at_cursor(code.buffer, "!", -1);
    guint64 revision = ioc_cell_revision(code.cell);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 4);
    ioc_editor_select_set(w, set, 4, 0);
    action(w, "undo-cells"); /* No discard prompt, even with newer text. */
    assert_set(w, set, 4, 0);
    role_state(w, "-", FALSE);
    g_assert_cmpstr(ioc_cell_slide_type(code.cell), ==, "-");
    g_assert_true(gtk_widget_has_css_class(marker, "continue"));
    ioc_editor_focus(w, 0);
    action(w, "redo-cells");
    selection(w, 0, 1);
    role_state(w, "slide", TRUE);
    g_assert_cmpstr(ioc_cell_slide_type(code.cell), ==, "fragment");
    g_assert_true(gtk_widget_has_css_class(marker, "fragment"));
    g_assert_cmpuint(ioc_cell_revision(code.cell), ==, revision);
    g_assert_cmpuint(w->structure_epoch, ==, epoch);
    same_row(w, 2, code);
    g_assert_true(g_ptr_array_index(w->rows, 2) == card);
    g_assert_true(g_object_get_data(G_OBJECT(card), "output") == output);
    g_assert_true(ioc_cell_outputs(code.cell) == results);
    g_assert_cmpstr(g_object_get_data(G_OBJECT(card), "output-source"), ==, "a🌍β");
    content(w, 2, "code", "a!🌍β");
    g_assert_true(gtk_text_buffer_get_can_undo(code.buffer));
    gtk_text_buffer_undo(code.buffer);
    saved_result(w, 2);
    ioc_editor_focus(w, 2);
    action(w, "clear");
    action(w, "undo-cells");
    no_result(w, 2);
    set_role(w, "-"); /* A no-op must not replace the redo branch. */
    g_assert_true(enabled(w, "redo-cells"));
    action(w, "redo-cells");
    no_result(w, 2);
    role_state(w, "fragment", TRUE);
    action(w, "undo-cells");
    g_action_group_change_action_state(G_ACTION_GROUP(w), "slide-role", g_variant_new_string("subslide"));
    role_state(w, "subslide", TRUE);
    g_assert_cmpstr(ioc_cell_slide_type(code.cell), ==, "subslide");
    g_assert_false(enabled(w, "redo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void slide_structure(void)
{
    IocWindow *w = open_book(sample);
    ioc_editor_focus(w, 4);
    IocCell *original = cell(w, 4);
    set_role(w, "notes");
    action(w, "move-up");
    role_state(w, "notes", TRUE);
    action(w, "duplicate");
    order(w, "abce+d");
    role_state(w, "notes", TRUE);
    set_role(w, "skip");
    g_assert_cmpstr(ioc_cell_slide_type(original), ==, "notes");
    action(w, "undo-cells");
    action(w, "undo-cells");
    action(w, "undo-cells");
    order(w, "abcde");
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_offset(buffer(w, 4), &cursor, 1);
    gtk_text_buffer_place_cursor(buffer(w, 4), &cursor);
    action(w, "split");
    role_state(w, "-", FALSE);
    g_assert_cmpstr(ioc_cell_slide_type(cell(w, 5)), ==, "notes");
    action(w, "merge");
    role_state(w, "notes", TRUE);
    content(w, 4, "raw", "e\nnd");
    action(w, "undo-cells");
    action(w, "undo-cells");
    g_assert_true(cell(w, 4) == original);
    action(w, "undo-cells");
    role_state(w, "-", TRUE);
    g_assert_false(ioc_window_needs_save(w));
    g_assert_false(enabled(w, "undo-cells"));
    action(w, "redo-cells");
    role_state(w, "notes", TRUE);
    ioc_editor_reset(w, ioc_notebook_new());
    role_state(w, "-", TRUE);
    g_assert_false(enabled(w, "undo-cells"));
    g_assert_false(enabled(w, "redo-cells"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reject_role(IocWindow *w, const char *target)
{
    guint64 revision = ioc_notebook_revision(w->book);
    GAction *act = g_action_map_lookup_action(G_ACTION_MAP(w), "slide-role");
    g_autoptr(GVariant) before = g_action_get_state(act);
    g_action_activate(act, g_variant_new_string(target));
    g_action_change_state(act, g_variant_new_string(target));
    g_autoptr(GVariant) after = g_action_get_state(act);
    g_assert_true(g_variant_equal(before, after));
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
}

static void slide_guards(void)
{
    IocWindow *w = open_book("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"markdown\",\"metadata\":{\"slideshow\":{\"slide_type\":\"slide\"}},\"source\":\"# A\"},"
        "{\"cell_type\":\"raw\",\"metadata\":{\"editable\":false,\"slideshow\":{\"slide_type\":\"notes\"}},\"source\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{\"slideshow\":{\"slide_type\":\"future\"}},\"source\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"x\\u0000y\"},{\"cell_type\":\"future\",\"metadata\":{}}]}");
    role_state(w, "slide", TRUE);
    reject_role(w, "");
    reject_role(w, "Slide");
    reject_role(w, "future");
    reject_role(w, "slide");
    ioc_window_enable(w, "slide-role", FALSE);
    reject_role(w, "fragment");
    ioc_window_update(w);
    action(w, "reading");
    role_state(w, "slide", FALSE);
    reject_role(w, "skip");
    action(w, "reading");
    role_state(w, "slide", TRUE);
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    g_object_set_data(G_OBJECT(card), "pending-edit", GINT_TO_POINTER(1));
    reject_role(w, "skip"); /* Recheck even before the next action refresh. */
    ioc_window_update(w);
    role_state(w, "slide", FALSE);
    g_object_set_data(G_OBJECT(card), "pending-edit", NULL);
    ioc_editor_select_range(w, 0, 1);
    role_state(w, "-", FALSE);
    reject_role(w, "notes");
    for (guint i = 1; i < 5; i++) {
        ioc_editor_focus(w, i);
        role_state(w, i == 1 ? "notes" : "-", FALSE);
        reject_role(w, "fragment");
    }
    g_assert_false(enabled(w, "undo-cells"));
    g_assert_false(ioc_window_needs_save(w));
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean role_draft(const char *root, const char *json)
{
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    const char *id = dir ? g_dir_read_name(dir) : NULL;
    if (!id)
        return FALSE;
    g_autofree char *path = g_build_filename(root, id, "record", NULL);
    g_autofree char *bytes = NULL;
    gsize length;
    return g_file_get_contents(path, &bytes, &length, NULL) && length >= strlen(json) &&
           g_str_equal(bytes + length - strlen(json), json);
}

static void slide_save(void)
{
    const char *before = "{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"raw\",\"metadata\":{\"slideshow\":{\"owner\":1.20e400,\"slide_type\":\"n\\u006ftes\"}},\"source\":\"x\"}]}";
    g_autofree char *dir = g_dir_make_tmp("iocaste-roles-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "roles.ipynb", NULL);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    g_assert_nonnull(store);
    IocWindow *w = open_book(before);
    ioc_recovery_start(app, store);
    WAIT_UNTIL(enabled(w, "drafts"));
    Row original = row(w, 0);
    role_state(w, "notes", TRUE);
    set_role(w, "-");
    g_assert_true(ioc_window_needs_save(w));
    g_assert_true(g_str_has_prefix(gtk_window_get_title(GTK_WINDOW(w)), "• "));
    g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(strstr(after, "\"owner\":1.20e400,\"slide_type\":\"\""));
    WAIT_UNTIL(role_draft(root, after));
    ioc_window_save(w, path);
    role_state(w, "-", FALSE);
    reject_role(w, "skip");
    WAIT_UNTIL(!w->busy && ioc_recovery_can_reuse(w));
    g_assert_cmpstr(ioc_notebook_path(w->book), ==, path);
    g_assert_false(ioc_window_needs_save(w));
    action(w, "undo-cells");
    role_state(w, "notes", TRUE);
    g_assert_true(ioc_window_needs_save(w));
    g_assert_false(ioc_recovery_can_reuse(w));
    g_autofree char *undo = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(undo, ==, before);
    action(w, "redo-cells");
    role_state(w, "-", TRUE);
    same_row(w, 0, original);
    g_assert_false(ioc_window_needs_save(w));
    WAIT_UNTIL(ioc_recovery_can_reuse(w));
    g_autofree char *disk = NULL;
    g_assert_true(g_file_get_contents(path, &disk, NULL, NULL));
    g_assert_cmpstr(disk, ==, after);
    gtk_window_destroy(GTK_WINDOW(w));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void history_limit(void)
{
    IocWindow *w = open_book(sample);
    for (guint i = 0; i < 66; i++)
        action(w, i % 2 ? "move-up" : "move-down");
    for (guint i = 0; i < 64; i++)
        action(w, "undo-cells");
    g_assert_false(enabled(w, "undo-cells"));
    order(w, "abcde");
    action(w, "select-cells");
    selection(w, 0, 5);
    action(w, "cut-cells");
    order(w, "");
    selection(w, 0, 0);
    g_assert_false(enabled(w, "redo-cells"));
    action(w, "undo-cells");
    selection(w, 0, 5);
    order(w, "abcde");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void permissions(void)
{
    static const char json[] =
        "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"1\",\"outputs\":[],\"execution_count\":null},"
        "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{\"deletable\":false},\"source\":\"2\",\"outputs\":[],\"execution_count\":null},"
        "{\"id\":\"c\",\"cell_type\":\"code\",\"metadata\":{\"editable\":false},\"source\":\"3\",\"outputs\":[],\"execution_count\":null}]}";
    IocWindow *w = open_book(json);
    /* Choose a locally discovered spec, if any. Never activate Run or Start. */
    WAIT_UNTIL(enabled(w, "kernel"));
    g_autoptr(GHashTable) items = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    collect_menus(GTK_WIDGET(w), items);
    GHashTableIter iter;
    gpointer key;
    g_hash_table_iter_init(&iter, items);
    while (g_hash_table_iter_next(&iter, &key, NULL)) {
        if (!g_str_has_prefix(key, "win.kernel"))
            continue;
        g_autofree char *name = NULL;
        g_autoptr(GVariant) target = NULL;
        g_assert_true(g_action_parse_detailed_name(key, &name, &target, NULL));
        if (!g_str_equal(name, "win.kernel") || !target || !*g_variant_get_string(target, NULL))
            continue;
        g_assert_true(gtk_widget_activate_action_variant(GTK_WIDGET(w), name, target));
        g_assert_true(enabled(w, "start"));
        break;
    }
    gboolean runnable = enabled(w, "start");
    if (!runnable)
        g_test_message("No local kernelspec; checking offline Run parity only");
    g_assert_cmpint(enabled(w, "run"), ==, runnable);
    ioc_editor_focus(w, 1);
    g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(ioc_editor_input(w, 1))));
    g_assert_cmpint(enabled(w, "run"), ==, runnable);
    g_assert_false(enabled(w, "delete"));
    g_assert_false(enabled(w, "cut-cells"));
    g_assert_true(enabled(w, "slide-role")); /* Deletion protection alone permits edits. */
    ioc_editor_focus(w, 2);
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(ioc_editor_input(w, 2))));
    g_assert_false(enabled(w, "split"));
    g_assert_false(enabled(w, "convert"));
    g_assert_cmpint(enabled(w, "run"), ==, runnable);
    ioc_editor_select_range(w, 2, 0);
    g_assert_false(enabled(w, "convert"));
    g_assert_false(enabled(w, "delete"));
    g_assert_false(enabled(w, "cut-cells"));
    action(w, "copy-cells");
    order(w, "abc");
    g_assert_false(enabled(w, "undo-cells"));
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 2);
    ioc_editor_select_set(w, set, 2, 0);
    g_assert_true(enabled(w, "delete"));
    Row locked = row(w, 1);
    action(w, "duplicate");
    order(w, "abc++");
    g_assert_false(ioc_cell_editable(cell(w, 4)));
    action(w, "undo-cells");
    action(w, "cut-cells");
    order(w, "b");
    same_row(w, 0, locked);
    action(w, "undo-cells");
    assert_set(w, set, 2, 0);
    same_row(w, 1, locked);
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    if (g_getenv("IOC_CELL_POINTER"))
        g_test_add_func("/structure/pointer", pointer_selection);
    g_test_add_func("/structure/menus", menus);
    g_test_add_func("/structure/navigation", navigation);
    g_test_add_func("/structure/early-select-all", early_select_all);
    g_test_add_func("/structure/markdown-redo", markdown_redo);
    g_test_add_func("/structure/moves", moves);
    g_test_add_func("/structure/delete-edit", delete_edit);
    g_test_add_func("/structure/delete-save-as", delete_save_as);
    g_test_add_func("/structure/clipboard", clipboard);
    g_test_add_func("/structure/duplicate", duplicate);
    g_test_add_func("/structure/disjoint-actions", disjoint_actions);
    g_test_add_func("/structure/disjoint-clipboard", disjoint_clipboard);
    g_test_add_func("/structure/disjoint-delete", disjoint_delete);
    g_test_add_func("/structure/disjoint-numbering", disjoint_numbering);
    g_test_add_func("/structure/noncode-outputs", noncode_outputs);
    g_test_add_func("/structure/disjoint-stale-delete", disjoint_stale_delete);
    g_test_add_func("/structure/split-utf8", split_utf8);
    g_test_add_func("/structure/merge", merge);
    g_test_add_func("/structure/conversion", conversion);
    g_test_add_func("/structure/mixed-code-conversion", mixed_code_conversion);
    g_test_add_func("/structure/mixed-history", mixed_history);
    g_test_add_func("/structure/permissions", permissions);
    g_test_add_func("/structure/edited-inverse", edited_inverse);
    g_test_add_func("/structure/stale-transform", stale_transform);
    g_test_add_func("/structure/history-limit", history_limit);
    g_test_add_func("/structure/slide-history", slide_history);
    g_test_add_func("/structure/slide-structure", slide_structure);
    g_test_add_func("/structure/slide-guards", slide_guards);
    g_test_add_func("/structure/slide-save", slide_save);
    return g_test_run();
}
