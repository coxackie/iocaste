#include "navigation.h"
#include "gui-wait.h"

#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 8, #condition)

static const char json[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
    "{\"id\":\"a\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Heading\"},"
    "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"1 + 2\",\"execution_count\":7,"
    "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"three\"}]},"
    "{\"id\":\"c\",\"cell_type\":\"code\",\"metadata\":{\"editable\":false,\"jupyter\":{\"source_hidden\":true,"
    "\"outputs_hidden\":true}},\"source\":\"locked\",\"execution_count\":null,\"outputs\":[{\"output_type\":\"stream\","
    "\"name\":\"stdout\",\"text\":\"hidden\"}]},"
    "{\"id\":\"d\",\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"raw\"},"
    "{\"id\":\"e\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"execution_count\":null,\"outputs\":[]}]}";

static IocWindow *open_book(void)
{
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_assert_true(w->book == book);
    return w;
}

static GtkWidget *part(IocWindow *w, guint index, const char *key)
{
    return g_object_get_data(g_ptr_array_index(w->rows, index), key);
}

static void activate(IocWindow *w, const char *name)
{
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), name));
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
}

static void check_mode(IocWindow *w, gboolean reading)
{
    g_autoptr(GVariant) state = g_action_group_get_action_state(G_ACTION_GROUP(w), "reading");
    g_assert_cmpint(g_variant_get_boolean(state), ==, reading);
    g_assert_cmpint(w->reading, ==, reading);
    g_assert_cmpint(gtk_widget_get_visible(w->exit_reading), ==, reading);
    g_assert_cmpint(gtk_widget_get_visible(w->insert_group), ==, !reading);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
}

static void progressive(void)
{
    IocWindow *w = open_book();
    g_assert_cmpuint(w->rows->len, ==, 1);
    int gap = gtk_box_get_spacing(w->column);
    activate(w, "reading");
    WAIT_UNTIL(!w->build_source);
    check_mode(w, TRUE);
    g_assert_cmpint(gtk_box_get_spacing(w->column), <, gap);
    for (guint i = 0; i < w->rows->len; i++) {
        GtkTextView *input = GTK_TEXT_VIEW(ioc_editor_input(w, i));
        g_assert_false(gtk_text_view_get_editable(input));
        g_assert_false(gtk_text_view_get_accepts_tab(input));
    }
    g_assert_true(gtk_widget_is_visible(part(w, 0, "markdown-preview")));
    g_assert_false(gtk_widget_is_visible(part(w, 1, "input")));
    g_assert_true(gtk_widget_is_visible(part(w, 1, "output")));
    g_assert_true(gtk_widget_is_visible(part(w, 3, "input")));
    g_assert_true(gtk_widget_is_visible(part(w, 4, "input")));
    activate(w, "next");
    g_assert_true(gtk_widget_is_focus(part(w, 1, "show-source")));
    g_signal_emit_by_name(part(w, 1, "show-source"), "clicked");
    g_assert_true(gtk_widget_is_focus(part(w, 1, "input")));
    activate(w, "toggle-source");
    g_assert_false(gtk_widget_is_visible(part(w, 1, "input")));
    ioc_editor_show_source(w, 2);
    ioc_editor_show_outputs(w, 2);
    g_assert_true(gtk_widget_is_visible(part(w, 2, "input")));
    g_assert_true(gtk_widget_is_visible(part(w, 2, "output")));
    activate(w, "reading");
    check_mode(w, FALSE);
    g_assert_cmpint(gtk_box_get_spacing(w->column), ==, gap);
    g_assert_true(gtk_widget_is_visible(part(w, 1, "input")));
    g_assert_false(gtk_widget_is_visible(part(w, 2, "input")));
    g_assert_false(gtk_widget_is_visible(part(w, 2, "output")));
    g_assert_true(gtk_widget_is_focus(part(w, 2, "show-source")));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(part(w, 2, "input"))));
    g_assert_false(ioc_window_needs_save(w));
    g_autofree char *same = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(same, ==, json);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void guards(void)
{
    IocWindow *w = open_book();
    WAIT_UNTIL(!w->build_source);
    g_assert_true(ioc_notebook_set_kernel(w->book, "test-kernel", "Test", "test", NULL));
    ioc_editor_select_range(w, 1, 2);
    activate(w, "reading");
    activate(w, "copy-cells"); /* Clipboard notification must not re-enable Paste. */
    const char *blocked[] = { "insert", "insert-above", "paste-cells", "cut-cells", "duplicate", "move-up", "move-down",
        "delete", "split", "merge", "convert", "undo-cells", "redo-cells", "replace", "clear", "clear-all",
        "clear-selected", "kernel", "start", "run", "run-all", "run-next", "run-insert", "run-section",
        "run-above", "run-below", "run-selected", "repeat-selected", "restart-run-through", "restart-run-all",
                "complete", "inspect", "indent-newline" };
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++) {
        g_assert_true(g_action_group_has_action(G_ACTION_GROUP(w), blocked[i]));
        if (g_action_group_get_action_enabled(G_ACTION_GROUP(w), blocked[i]))
            g_error("Action %s enabled while reading", blocked[i]);
    }
    g_action_group_change_action_state(G_ACTION_GROUP(w), "kernel", g_variant_new_string(""));
    g_assert_cmpstr(ioc_notebook_kernel(w->book), ==, "test-kernel");
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "save"));
    g_assert_cmpuint(w->anchor, ==, 1);
    g_assert_cmpuint(w->selected, ==, 2);
    activate(w, "extend-down");
    activate(w, "reading");
    g_assert_cmpuint(w->anchor, ==, 1);
    g_assert_cmpuint(w->selected, ==, 3);
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "paste-cells"));
    activate(w, "fold-section");
    activate(w, "reading");
    g_assert_false(gtk_widget_is_visible(part(w, 1, "output")));
    activate(w, "unfold-all");
    g_assert_true(gtk_widget_is_visible(part(w, 1, "output")));
    g_assert_true(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void editing(void)
{
    IocWindow *w = open_book();
    WAIT_UNTIL(!w->build_source);
    ioc_editor_show_source(w, 0);
    GtkWidget *input = part(w, 0, "input");
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
    gtk_text_buffer_insert_at_cursor(buffer, "X", 1);
    guint64 revision = ioc_notebook_revision(w->book);
    activate(w, "reading");
    g_assert_true(gtk_widget_is_focus(part(w, 0, "markdown-preview")));
    g_signal_emit_by_name(part(w, 0, "markdown-toggle"), "clicked");
    g_assert_false(gtk_widget_is_visible(input));
    activate(w, "toggle-source");
    g_assert_true(gtk_widget_is_focus(input));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
    activate(w, "toggle-source");
    activate(w, "reading");
    g_assert_true(gtk_widget_is_focus(input));
    g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
    g_assert_true(buffer == gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)));
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    g_assert_true(gtk_text_buffer_get_can_undo(buffer));
    gtk_text_buffer_undo(buffer);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 0))->str, ==, "# Heading");
    activate(w, "duplicate");
    activate(w, "reading");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "undo-cells"));
    activate(w, "reading");
    activate(w, "undo-cells");
    g_assert_cmpuint(ioc_notebook_count(w->book), ==, 5);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void local(void)
{
    IocWindow *one = open_book();
    IocWindow *two = open_book();
    activate(one, "reading");
    activate(one, "zoom-in");
    g_assert_cmpuint(one->zoom, ==, 110);
    g_assert_cmpuint(two->zoom, ==, 100);
    check_mode(two, FALSE);
    IocNotebook *empty = ioc_notebook_new();
    g_assert_true(ioc_notebook_remove(empty, 0));
    ioc_editor_reset(one, empty);
    check_mode(one, TRUE);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(one), "toggle-source"));
    g_assert_true(gtk_widget_get_visible(one->empty));
    activate(one, "reading");
    check_mode(one, FALSE);
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(one), "insert"));
    gtk_window_destroy(GTK_WINDOW(two));
    gtk_window_destroy(GTK_WINDOW(one));
}

static void numbering(void)
{
    IocWindow *w = open_book();
    g_assert_false(w->cell_numbers);
    g_assert_null(gtk_widget_get_prev_sibling(g_ptr_array_index(w->rows, 0)));
    activate(w, "cell-numbers");
    g_assert_cmpuint(w->rows->len, ==, 1);
    WAIT_UNTIL(!w->build_source);
    GtkWidget *input = ioc_editor_input(w, 1);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(part(w, 1, "input-rail"))), ==, "[7]");
    for (guint i = 0; i < w->rows->len; i++) {
        GtkWidget *num = gtk_widget_get_prev_sibling(g_ptr_array_index(w->rows, i));
        char expected[16];
        g_snprintf(expected, sizeof expected, "%u", i + 1);
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(num)), ==, expected);
    }
    activate(w, "fold-section");
    GtkWidget *card = g_ptr_array_index(w->rows, 1);
    g_assert_false(gtk_widget_is_visible(gtk_widget_get_prev_sibling(card)));
    activate(w, "reading");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "cell-numbers"));
    g_assert_null(gtk_widget_get_prev_sibling(card));
    activate(w, "reading");
    activate(w, "unfold-all");
    g_assert_true(gtk_widget_is_visible(gtk_widget_get_prev_sibling(card)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_prev_sibling(card))), ==, "2");
    activate(w, "cell-numbers");
    g_assert_null(gtk_widget_get_prev_sibling(card));
    g_assert_true(input == ioc_editor_input(w, 1));
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void scale(IocWindow *w, GtkWidget *widget, double expected)
{
    /* Compare the same span in local and viewport coordinates. Widget
     * bounds include CSS padding, unlike gtk_widget_get_height(). */
    graphene_point_t top, bottom;
    g_test_message("%s at %.0f%%", G_OBJECT_TYPE_NAME(widget), expected * 100);
    WAIT_UNTIL(gtk_widget_get_height(widget) > 0 &&
               gtk_widget_compute_point(widget, w->scroll, &GRAPHENE_POINT_INIT(0, 0), &top) &&
               gtk_widget_compute_point(widget, w->scroll, &GRAPHENE_POINT_INIT(0, 20), &bottom) &&
               ABS(bottom.y - top.y - 20 * expected) < .1);
}

static void zoom(void)
{
    IocWindow *w = open_book();
    WAIT_UNTIL(!w->build_source);
    GtkWidget *input = ioc_editor_input(w, 1);
    GtkWidget *output = part(w, 1, "output");
    GtkWidget *heading = part(w, 0, "markdown-preview");
    scale(w, heading, 1.);
    /* A presentation-only wrapper hides the whole notebook from AT-SPI. */
    gtk_test_accessible_assert_role(w->page, GTK_ACCESSIBLE_ROLE_GENERIC);
    int toolbar = gtk_widget_get_height(w->toolbar);
    GtkWidget *reset = GTK_WIDGET(w->zoom_reset);
    g_assert_nonnull(gtk_widget_get_ancestor(reset, ADW_TYPE_HEADER_BAR));
    g_assert_true(gtk_widget_get_mapped(reset));
    int width = gtk_widget_get_width(reset);
    g_assert_cmpuint(w->zoom, ==, 100);
    g_signal_emit_by_name(gtk_widget_get_next_sibling(reset), "clicked");
    g_assert_cmpuint(w->zoom, ==, 110);
    for (int i = 1; i < 10; i++)
        activate(w, "zoom-in");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "zoom-in"));
    g_assert_cmpstr(gtk_button_get_label(w->zoom_reset), ==, "200%");
    scale(w, heading, 2.);
    scale(w, input, 2.);
    scale(w, output, 2.);
    g_assert_cmpint(gtk_widget_get_height(w->toolbar), ==, toolbar);
    g_assert_cmpint(gtk_widget_get_width(reset), ==, width);
    activate(w, "reading");
    scale(w, output, 2.);
    g_signal_emit_by_name(gtk_widget_get_prev_sibling(reset), "clicked");
    g_assert_cmpuint(w->zoom, ==, 190);
    for (int i = 1; i < 15; i++)
        activate(w, "zoom-out");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "zoom-out"));
    scale(w, heading, .5);
    scale(w, output, .5);
    g_assert_true(gtk_widget_get_mapped(reset));
    g_assert_cmpint(gtk_widget_get_width(reset), ==, width);
    g_assert_cmpstr(gtk_button_get_label(w->zoom_reset), ==, "50%");
    g_signal_emit_by_name(w->zoom_reset, "clicked");
    activate(w, "reading");
    scale(w, input, 1.);
    g_assert_cmpuint(w->zoom, ==, 100);
    g_assert_true(input == ioc_editor_input(w, 1));
    g_assert_true(output == part(w, 1, "output"));
    g_assert_false(ioc_window_needs_save(w));
    g_autofree char *same = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(same, ==, json);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void focused_in_view(IocWindow *w, GtkWidget *widget)
{
    graphene_rect_t r;
    g_assert_true(gtk_widget_is_focus(widget));
    g_assert_true(gtk_widget_compute_bounds(widget, w->scroll, &r));
    g_assert_cmpfloat(r.size.height, >, 0);
    g_assert_cmpfloat(r.origin.y, >=, 0);
    g_assert_cmpfloat(r.origin.y + r.size.height, <=, gtk_widget_get_height(w->scroll));
}

static void jump(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock; viewerless Broadway throttles layout ticks");
        return;
    }
    IocWindow *w = open_book();
    IocNotebook *book = ioc_notebook_new();
    g_autofree char *lines = g_strnfill(150, '\n');
    for (guint i = 1; i < 100; i++) {
        IocCell *cell = ioc_notebook_insert(book, i, "code");
        g_assert_true(ioc_cell_set_source(cell, i == 60 ? lines : "x\ny\nz", -1, NULL));
        g_assert_true(ioc_cell_set_execution(cell, NULL, "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"a\"}]", NULL));
    }
    ioc_editor_reset(w, book);
    g_assert_cmpuint(w->rows->len, ==, 1);
    ioc_editor_focus(w, 99);
    WAIT_UNTIL(!w->scroll_tick);
    focused_in_view(w, ioc_editor_input(w, 99));

    /* Manually scrolled away from the selection, keep the same top card. */
    graphene_rect_t r;
    GtkWidget *middle = g_ptr_array_index(w->rows, 49);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    g_assert_true(gtk_widget_compute_bounds(middle, w->scroll, &r));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + r.origin.y - 5);
    WAIT_UNTIL(gtk_widget_compute_bounds(middle, w->scroll, &r) && r.origin.y == 5);
    for (int i = 0; i < 5; i++)
        activate(w, "zoom-in");
    WAIT_UNTIL(!w->scroll_tick);
    scale(w, middle, 1.5);
    g_assert_true(gtk_widget_compute_bounds(middle, w->scroll, &r));
    g_assert_cmpfloat_with_epsilon(r.origin.y, 5, 1);
    activate(w, "zoom-reset");
    WAIT_UNTIL(!w->scroll_tick);
    for (int i = 0; i < 2; i++) {
        activate(w, "reading");
        WAIT_UNTIL(!w->scroll_tick);
        g_assert_true(gtk_widget_compute_bounds(middle, w->scroll, &r));
        g_assert_cmpfloat_with_epsilon(r.origin.y, 5, 1);
        g_assert_cmpuint(w->selected, ==, 99);
    }

    /* Reflow above a visible Show Source must not push its editor off the
     * bottom on exit, nor pull an editor at the top out of view. */
    activate(w, "zoom-in");
    WAIT_UNTIL(!w->scroll_tick);
    const guint destinations[] = { 75, 25 };
    for (guint i = 0; i < G_N_ELEMENTS(destinations); i++) {
        activate(w, "reading");
        WAIT_UNTIL(!w->scroll_tick);
        guint index = destinations[i];
        ioc_editor_jump(w, index);
        WAIT_UNTIL(!w->scroll_tick);
        focused_in_view(w, part(w, index, "show-source"));
        activate(w, "reading");
        WAIT_UNTIL(!w->scroll_tick);
        focused_in_view(w, ioc_editor_input(w, index));
    }

    GtkTextView *tall = GTK_TEXT_VIEW(ioc_editor_input(w, 60));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(tall);
    GtkTextIter caret;
    gtk_text_buffer_get_iter_at_offset(buffer, &caret, 120);
    gtk_text_buffer_place_cursor(buffer, &caret);
    activate(w, "reading");
    WAIT_UNTIL(!w->scroll_tick);
    ioc_editor_jump(w, 60);
    WAIT_UNTIL(!w->scroll_tick);
    focused_in_view(w, part(w, 60, "show-source"));
    activate(w, "reading");
    WAIT_UNTIL(!w->scroll_tick);
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(tall)));
    GdkRectangle line;
    gtk_text_view_get_cursor_locations(tall, NULL, &line, NULL);
    gtk_text_view_buffer_to_window_coords(tall, GTK_TEXT_WINDOW_WIDGET, line.x, line.y, &line.x, &line.y);
    graphene_point_t point;
    g_assert_true(gtk_widget_compute_point(GTK_WIDGET(tall), w->scroll, &GRAPHENE_POINT_INIT(line.x, line.y), &point));
    g_assert_cmpfloat(point.y, >=, 0);
    g_assert_cmpfloat(point.y + line.height * 1.1, <=, gtk_widget_get_height(w->scroll));
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    /* GTK 4.24's Broadway renderer can send a stale BROADWAY_NODE_REUSE
     * after a scale change. Exercise the same allocations with Cairo. */
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_setenv("GSK_RENDERER", "cairo", TRUE);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/reading/progressive", progressive);
    g_test_add_func("/reading/guards", guards);
    g_test_add_func("/reading/editing", editing);
    g_test_add_func("/reading/local", local);
    g_test_add_func("/reading/numbering", numbering);
    g_test_add_func("/reading/zoom", zoom);
    g_test_add_func("/reading/jump", jump);
    return g_test_run();
}
