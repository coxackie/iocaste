#include "find.h"
#include "broadway.h"
#include "gui-wait.h"
#include "navigation.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 8, #condition)

typedef struct {
    IocWindow *window;
    GtkWidget *bar, *one, *all;
    GtkEditable *query, *replacement;
    GtkLabel *count, *context;
} Search;

static GtkWidget *lookup(GtkWidget *widget, const char *name)
{
    if (g_str_equal(gtk_widget_get_name(widget), name) ||
        (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), name)))
        return widget;
    for (GtkWidget *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found = lookup(w, name);
        if (found)
            return found;
    }
    return NULL;
}

static Search open_book(IocNotebook *book)
{
    g_assert_nonnull(book);
    IocWindow *window = ioc_window_new(app, NULL);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(window)));
    ioc_editor_reset(window, book);
    GtkWidget *bar = lookup(GTK_WIDGET(window), "iocaste-find");
    g_assert_nonnull(bar);
    g_assert_false(gtk_widget_get_visible(bar));
    GtkWidget *row = gtk_widget_get_first_child(bar);
    GtkWidget *query = gtk_widget_get_first_child(row);
    GtkWidget *replacement = gtk_widget_get_first_child(gtk_widget_get_next_sibling(row));
    return (Search){window, bar, lookup(bar, "Replace"), lookup(bar, "Replace All"),
                    GTK_EDITABLE(query), GTK_EDITABLE(replacement), GTK_LABEL(gtk_widget_get_next_sibling(query)),
                    GTK_LABEL(gtk_widget_get_last_child(bar))};
}

static void action(Search *s, const char *name)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(s->window), name, NULL));
}

static void toggle(Search *s, const char *name)
{
    GtkToggleButton *button = GTK_TOGGLE_BUTTON(lookup(s->bar, name));
    gtk_toggle_button_set_active(button, !gtk_toggle_button_get_active(button));
}

static void choose_scope(Search *s, const char *name)
{
    GtkDropDown *drop = GTK_DROP_DOWN(lookup(s->bar, "GtkDropDown"));
    g_assert_nonnull(drop);
    GtkStringList *kinds = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
    for (guint i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(kinds)); i++) {
        if (g_str_equal(gtk_string_list_get_string(kinds, i), name)) {
            gtk_drop_down_set_selected(drop, i);
            return;
        }
    }
    g_error("Missing search scope: %s", name);
}

static void wait_count(Search *s, const char *expected)
{
    WAIT_UNTIL(g_str_equal(gtk_label_get_text(s->count), expected));
}

static GtkTextBuffer *buffer(Search *s, guint index)
{
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(s->window, index)));
}

static void selection(Search *s, guint index, int start, int end)
{
    GtkTextIter a, b;
    g_assert_cmpuint(s->window->selected, ==, index);
    g_assert_true(gtk_widget_is_visible(ioc_editor_input(s->window, index)));
    g_assert_true(gtk_text_buffer_get_selection_bounds(buffer(s, index), &a, &b));
    g_assert_cmpint(gtk_text_iter_get_offset(&a), ==, start);
    g_assert_cmpint(gtk_text_iter_get_offset(&b), ==, end);
}

static void press(Search *s, guint key, GdkModifierType modifiers)
{
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(GTK_WIDGET(s->window));
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(list, i);
        if (!g_strcmp0(gtk_event_controller_get_name(c), "iocaste-find")) {
            gboolean handled = FALSE;
            g_signal_emit_by_name(c, "key-pressed", key, 0u, modifiers, &handled);
            g_assert_true(handled);
            return;
        }
    }
    g_error("No search key controller");
}

static gboolean frame(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget;
    (void)clock;
    guint *left = data;
    return --*left > 0;
}

static void settle(Search *s)
{
    guint left = 4;
    gtk_widget_add_tick_callback(s->window->scroll, frame, &left, NULL);
    WAIT_UNTIL(!left && !s->window->scroll_tick);
}

static void click_close(Search *s)
{
    GtkWidget *close = gtk_widget_get_last_child(gtk_widget_get_first_child(s->bar));
    g_signal_emit_by_name(close, "clicked");
    g_assert_false(gtk_widget_get_visible(s->bar));
}

static void close_unvisited(void)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 1; i < 30; i++)
        g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, i, "code"), "hit", -1, NULL));
    Search s = open_book(book);
    WAIT_UNTIL(!s.window->build_source);
    action(&s, "win.reading");
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(s.window->scroll));
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(1, 3);
    for (int sparse = 0; sparse <= 1; sparse++) {
        if (sparse)
            gtk_bitset_remove(set, 2);
        ioc_editor_select_set(s.window, set, 3, 1);
        WAIT_UNTIL(!s.window->scroll_tick && gtk_adjustment_get_page_size(adj) > 0 &&
                   gtk_adjustment_get_upper(adj) > 2 * gtk_adjustment_get_page_size(adj));
        double away = gtk_adjustment_get_upper(adj) / 2;
        gtk_adjustment_set_value(adj, away);
        action(&s, "win.find");
        if (sparse)
            toggle(&s, "Selection");
        gtk_editable_set_text(s.query, sparse ? "hit" : "absent");
        wait_count(&s, sparse ? "2 matches" : "0 matches");
        if (sparse) {
            click_close(&s);
        } else {
            press(&s, GDK_KEY_Escape, 0);
            settle(&s);
        }
        g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(adj), away, 1);
        g_assert_true(gtk_bitset_equals(s.window->selection, set));
        g_assert_cmpuint(s.window->anchor, ==, 3);
        g_assert_cmpuint(s.window->selected, ==, 1);
        g_assert_true(gtk_widget_is_focus(ioc_editor_input(s.window, 1)));
    }
    IocNotebook *empty = ioc_notebook_new();
    g_assert_true(ioc_notebook_remove(empty, 0));
    ioc_editor_reset(s.window, empty);
    action(&s, "win.find");
    press(&s, GDK_KEY_Escape, 0);
    g_assert_true(gtk_bitset_is_empty(s.window->selection));
    g_assert_false(gtk_widget_get_visible(s.bar));
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void navigation(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "😀 Σ Straße und STRASSE. straßen _straße", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 1, "markdown"), "# Straße", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 2, "raw"), "Die STRASSE", -1, NULL));
    guint64 revision = ioc_notebook_revision(book);
    Search s = open_book(book);
    ioc_editor_stop(s.window);  /* Leave the suffix unbuilt until a jump needs it. */
    action(&s, "win.find");
    gtk_editable_set_text(s.query, "strasse");
    gtk_editable_set_position(s.query, 3);
    wait_count(&s, "6 matches");
    g_assert_cmpuint(s.window->rows->len, ==, 1);
    g_assert_false(gtk_widget_is_visible(s.one));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(s.window)), GTK_WIDGET(s.query)));
    g_assert_false(gtk_text_buffer_get_has_selection(buffer(&s, 0)));
    toggle(&s, "Aa");
    wait_count(&s, "0 matches");
    toggle(&s, "Aa");
    toggle(&s, "Word");
    press(&s, GDK_KEY_Return, 0);  /* Before the debounce fires. */
    wait_count(&s, "1 / 4");
    selection(&s, 0, 4, 10);
    press(&s, GDK_KEY_Return, GDK_CONTROL_MASK);
    press(&s, GDK_KEY_Return, GDK_SHIFT_MASK);
    selection(&s, 2, 4, 11);
    g_assert_cmpint(gtk_editable_get_position(s.query), ==, 3);
    action(&s, "win.find-previous");
    selection(&s, 1, 2, 8);  /* Previously rendered Markdown. */
    action(&s, "win.find-next");
    action(&s, "win.find-next");
    selection(&s, 0, 4, 10);
    press(&s, GDK_KEY_Escape, 0);
    g_assert_false(gtk_widget_get_visible(s.bar));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(s.window)) == ioc_editor_input(s.window, 0));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_cmpint(s.window->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void outputs_and_undo(void)
{
    const char *json = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"λ peel peel\",\"execution_count\":3,"
        "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"🍋 peel <&>\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"peel result\"},\"metadata\":{}}]},"
        "{\"id\":\"b\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# peel\"},"
        "{\"id\":\"c\",\"cell_type\":\"raw\",\"metadata\":{\"editable\":false},\"source\":\"peel\"},"
        "{\"id\":\"d\",\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"x\\u0000peel\"}]}";
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    Search s = open_book(book);
    IocCell *code = ioc_notebook_cell(book, 0);
    g_autofree char *before = ioc_cell_outputs_json(code);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "peel");
    gtk_editable_set_text(s.replacement, "🍋");
    wait_count(&s, "5 matches");
    toggle(&s, "Outputs");
    wait_count(&s, "7 matches");
    action(&s, "win.find-previous");
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "peel"));
    action(&s, "win.find-previous");
    g_assert_false(gtk_widget_is_sensitive(s.one));
    for (int i = 0; i < 3; i++)
        action(&s, "win.find-previous");
    wait_count(&s, "3 / 7");
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(s.context)));
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "Cell 1 · Output block 1"));
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "🍋 peel <&>"));
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_signal_emit_by_name(s.one, "clicked");
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(gtk_widget_is_sensitive(s.all));
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "4 matches");
    g_assert_cmpstr(ioc_cell_source(code)->str, ==, "λ 🍋 🍋");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(book, 1))->str, ==, "# 🍋");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(book, 2))->str, ==, "peel");
    g_autofree char *after = ioc_cell_outputs_json(code);
    g_assert_cmpstr(after, ==, before);
    g_assert_true(ioc_notebook_is_dirty(book));
    gtk_text_buffer_undo(buffer(&s, 0));
    g_assert_cmpstr(ioc_cell_source(code)->str, ==, "λ peel peel");
    gtk_text_buffer_undo(buffer(&s, 1));
    g_assert_false(ioc_notebook_is_dirty(book));
    wait_count(&s, "7 matches");
    g_autofree char *same = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(same, ==, json);
    g_assert_true(ioc_cell_set_execution(code, NULL, "[]", NULL));
    ioc_window_update(s.window);
    wait_count(&s, "5 matches");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static const char hit_output[] = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hit output\"}]";

static void source_scopes(void)
{
    IocNotebook *book = ioc_notebook_new();
    const char *kinds[] = {"code", "markdown", "raw", "code", "markdown", "code"};
    for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
        IocCell *cell = i ? ioc_notebook_insert(book, i, kinds[i]) : ioc_notebook_cell(book, 0);
        g_assert_true(ioc_cell_set_source(cell, i ? "hit" : "hit hit", -1, NULL));
    }
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, hit_output, NULL));
    Search s = open_book(book);
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(0, 6);
    gtk_bitset_remove(set, 1);
    gtk_bitset_remove(set, 3);
    ioc_editor_select_set(s.window, set, 0, 5);
    action(&s, "win.replace");
    toggle(&s, "Selection");
    gtk_editable_set_text(s.query, "hit");
    gtk_editable_set_text(s.replacement, "done");
    wait_count(&s, "5 matches");
    toggle(&s, "Outputs");
    wait_count(&s, "6 matches");
    g_signal_emit_by_name(s.all, "clicked");
    choose_scope(&s, "Code only");  /* Cancel the mixed batch before its first slice. */
    wait_count(&s, "3 matches");
    action(&s, "win.find-next");
    selection(&s, 0, 0, 3);
    g_signal_emit_by_name(s.one, "clicked");
    wait_count(&s, "1 / 2");
    selection(&s, 0, 5, 8);
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "0 matches");
    choose_scope(&s, "Markdown only");  /* Keep the original set, not the current cell. */
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    selection(&s, 4, 0, 3);
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "0 matches");
    const char *expected[] = {"done done", "hit", "hit", "hit", "done", "done"};
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++)
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(book, i))->str, ==, expected[i]);
    gtk_text_buffer_undo(buffer(&s, 4));
    wait_count(&s, "1 match");
    choose_scope(&s, "All sources");
    wait_count(&s, "3 matches");  /* Raw, Markdown and the still-enabled output. */
    toggle(&s, "Outputs");
    wait_count(&s, "2 matches");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void output_scope(void)
{
    const char outputs[] = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hit\"},"
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\" continued\"},"
        "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{\"text/plain\":\"hit result\"}},"
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hit again\"}]";
    IocNotebook *book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_true(ioc_cell_set_source(cell, "hit", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, outputs, NULL));
    guint64 revision = ioc_notebook_revision(book);
    Search s = open_book(book);
    AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(s.window);
    GtkWidget *reader = lookup(s.bar, "Open in Reader");
    g_assert_nonnull(reader);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "HiT");
    gtk_editable_set_text(s.replacement, "oops");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    g_assert_true(gtk_widget_is_sensitive(s.one));
    g_assert_false(gtk_widget_is_visible(reader));
    g_signal_emit_by_name(s.all, "clicked");
    choose_scope(&s, "Outputs only");
    wait_count(&s, "3 matches");
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(s.replacement)));
    action(&s, "win.find-next");
    wait_count(&s, "1 / 3");
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_assert_false(gtk_widget_is_sensitive(s.all));
    g_signal_emit_by_name(s.one, "clicked");
    g_signal_emit_by_name(s.all, "clicked");
    g_assert_true(gtk_widget_is_visible(reader));
    g_assert_false(gtk_widget_is_sensitive(reader));  /* Two streams share this block. */
    int minimum;
    gtk_widget_measure(s.bar, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
    g_assert_cmpint(minimum, <=, 720);
    g_signal_emit_by_name(reader, "clicked");
    g_assert_null(adw_application_window_get_visible_dialog(window));
    action(&s, "win.find-next");
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "Output block 2"));
    g_assert_true(gtk_widget_is_sensitive(reader));
    g_assert_null(adw_application_window_get_visible_dialog(window));
    g_signal_emit_by_name(reader, "clicked");
    WAIT_UNTIL(adw_application_window_get_visible_dialog(window));
    AdwDialog *dialog = adw_application_window_get_visible_dialog(window);
    GtkWidget *spin = lookup(GTK_WIDGET(dialog), "GtkSpinButton");
    GtkWidget *query = lookup(GTK_WIDGET(dialog), "GtkEntry");
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin)), ==, 3);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(query)), ==, "HiT");
    gtk_editable_set_text(GTK_EDITABLE(query), "result");
    adw_dialog_close(dialog);
    WAIT_UNTIL(!adw_application_window_get_visible_dialog(window));
    g_assert_cmpstr(gtk_editable_get_text(s.query), ==, "HiT");
    wait_count(&s, "2 / 3");
    action(&s, "win.find-previous");
    wait_count(&s, "1 / 3");
    g_assert_false(gtk_widget_is_sensitive(reader));
    action(&s, "win.find-previous");
    g_assert_true(gtk_widget_is_sensitive(reader));  /* The final stream stands alone. */
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    guint64 count = 5;
    g_assert_true(ioc_cell_set_execution(cell, &count, outputs, NULL));
    g_signal_emit_by_name(reader, "clicked");  /* Stale even before the window refresh. */
    g_assert_null(adw_application_window_get_visible_dialog(window));
    ioc_window_update(s.window);
    choose_scope(&s, "All sources");
    wait_count(&s, "1 match");
    g_assert_true(gtk_widget_is_sensitive(s.all));
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void reader_return(void)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 0; i < 9; i++) {
        IocCell *cell = i ? ioc_notebook_insert(book, i, "code") : ioc_notebook_cell(book, 0);
        g_assert_true(ioc_cell_set_execution(cell, NULL, hit_output, NULL));
    }
    Search s = open_book(book);
    AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(s.window);
    GtkWidget *reader = lookup(s.bar, "Open in Reader");
    action(&s, "win.reading");
    action(&s, "win.find");
    choose_scope(&s, "Outputs only");
    gtk_editable_set_text(s.query, "hit");
    wait_count(&s, "9 matches");
    for (int i = 0; i < 4; i++)
        action(&s, "win.find-next");
    for (int i = 0; i < 2; i++) {
        wait_count(&s, "4 / 9");
        if (i)
            g_assert_true(gtk_widget_grab_focus(reader));
        GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(s.window));
        g_assert_true(gtk_widget_is_ancestor(focus, s.bar));
        g_signal_emit_by_name(reader, "clicked");
        AdwDialog *dialog = adw_application_window_get_visible_dialog(window);
        g_assert_nonnull(dialog);
        WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(dialog)));
        g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(window), "find-next"));
        adw_dialog_close(dialog);
        WAIT_UNTIL(!adw_application_window_get_visible_dialog(window));
        if (i)
            settle(&s);
        WAIT_UNTIL(gtk_window_get_focus(GTK_WINDOW(s.window)) == focus);
        g_assert_cmpstr(gtk_label_get_text(s.count), ==, "4 / 9");
        g_assert_true(gtk_widget_is_visible(reader) && gtk_widget_is_sensitive(reader));
        action(&s, "win.find-next");
        wait_count(&s, "5 / 9");
        g_assert_cmpuint(s.window->selected, ==, 4);
        action(&s, "win.find-previous");
        g_assert_cmpuint(s.window->selected, ==, 3);
    }
    g_signal_emit_by_name(reader, "clicked");
    g_assert_nonnull(adw_application_window_get_visible_dialog(window));
    /* The match count and old ordinal are still in range, but the preview
     * now combines two records and cannot identify one original output. */
    const char merged[] = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hit\"},"
                          "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\" more\"}]";
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 3), NULL, merged, NULL));
    ioc_window_update(s.window);
    WAIT_UNTIL(!adw_application_window_get_visible_dialog(window));
    wait_count(&s, "9 matches");
    g_assert_false(gtk_widget_is_visible(reader));
    for (int i = 0; i < 4; i++)
        action(&s, "win.find-next");
    wait_count(&s, "4 / 9");
    g_assert_false(gtk_widget_is_sensitive(reader));
    action(&s, "win.find-next");
    g_signal_emit_by_name(reader, "clicked");
    AdwDialog *dialog = adw_application_window_get_visible_dialog(window);
    g_assert_nonnull(dialog);
    toggle(&s, "Selection");
    gtk_editable_set_text(s.query, "output");
    adw_dialog_close(dialog);
    WAIT_UNTIL(!adw_application_window_get_visible_dialog(window));
    wait_count(&s, "1 match");
    g_assert_false(gtk_widget_is_visible(reader));
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static gboolean log_hit_visible(GtkTextView *view, const GtkTextIter *hit)
{
    GdkRectangle line, visible;
    gtk_text_view_get_iter_location(view, hit, &line);
    gtk_text_view_get_visible_rect(view, &visible);
    return line.y >= visible.y && line.y + line.height <= visible.y + visible.height;
}

static void output_log(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_autoptr(GString) json = g_string_new("[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"");
    for (guint i = 0; i < 600; i++)
        g_string_append(json, "λ reading\\n");
    g_string_append(json, "Sun 03:45\\n");
    while (json->len < IOC_OUTPUT_PREVIEW_LIMIT + 4096)
        g_string_append(json, "more readings\\n");
    g_string_append(json, "Sun 23:45\"}]");
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, json->str, NULL));
    Search s = open_book(book);
    action(&s, "win.find");
    toggle(&s, "Outputs");
    gtk_editable_set_text(s.query, "Sun 23:45");
    wait_count(&s, "0 matches");
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(s.context)));
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "truncated"));
    gtk_editable_set_text(s.query, "Sun 03:45");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    GtkWidget *output = g_object_get_data(g_ptr_array_index(s.window->rows, 0), "output");
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_widget_get_first_child(output));
    GtkTextView *log = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(scroll));
    GtkTextBuffer *text = gtk_text_view_get_buffer(log);
    GtkTextIter a, b;
    g_assert_true(gtk_text_buffer_get_selection_bounds(text, &a, &b));
    g_autofree char *hit = gtk_text_buffer_get_text(text, &a, &b, FALSE);
    g_assert_cmpstr(hit, ==, "Sun 03:45");
    WAIT_UNTIL(log_hit_visible(log, &a));
    g_assert_true(gtk_widget_is_sensitive(lookup(s.bar, "Open in Reader")));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(s.window)), GTK_WIDGET(s.query)));
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static Search disjoint_search(void)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 0; i < 6; i++) {
        IocCell *cell = i ? ioc_notebook_insert(book, i, "code") : ioc_notebook_cell(book, 0);
        g_assert_true(ioc_cell_set_source(cell, "hit", -1, NULL));
        g_assert_true(ioc_cell_set_execution(cell, NULL, hit_output, NULL));
    }
    Search s = open_book(book);
    WAIT_UNTIL(!s.window->build_source);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    gtk_bitset_add(set, 5);
    ioc_editor_select_set(s.window, set, 5, 1);
    action(&s, "win.replace");
    toggle(&s, "Selection");
    gtk_editable_set_text(s.query, "hit");
    gtk_editable_set_text(s.replacement, "done");
    wait_count(&s, "3 matches");
    return s;
}

static void disjoint_find(void)
{
    Search s = disjoint_search();
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(lookup(s.bar, "Selection")), "3 cells"));
    action(&s, "win.find-previous");
    selection(&s, 5, 0, 3);
    toggle(&s, "Outputs");  /* Rescan after navigation collapsed the live selection. */
    wait_count(&s, "6 matches");
    action(&s, "win.find-next");
    selection(&s, 1, 0, 3);
    g_signal_emit_by_name(s.one, "clicked");
    wait_count(&s, "1 / 5");
    g_assert_nonnull(strstr(gtk_label_get_text(s.context), "Cell 2 · Output block 1"));
    g_assert_false(gtk_widget_is_sensitive(s.one));
    action(&s, "win.find-next");
    selection(&s, 3, 0, 3);
    choose_scope(&s, "Outputs only");
    wait_count(&s, "3 matches");
    action(&s, "win.find-previous");
    g_assert_cmpuint(s.window->selected, ==, 5);
    g_assert_false(gtk_widget_is_sensitive(s.all));
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void disjoint_replace_all(void)
{
    Search s = disjoint_search();
    action(&s, "win.find-previous");
    selection(&s, 5, 0, 3);
    action(&s, "win.duplicate");  /* Appending another hit neither invalidates nor widens the frozen set. */
    g_assert_cmpuint(s.window->rows->len, ==, 7);
    ioc_editor_focus(s.window, 2);  /* Focus a gap without changing the frozen set. */
    toggle(&s, "Outputs");
    wait_count(&s, "6 matches");
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "3 matches");
    g_assert_false(gtk_widget_is_sensitive(s.all));
    for (guint i = 0; i < 7; i++) {
        IocCell *cell = ioc_notebook_cell(s.window->book, i);
        g_assert_cmpstr(ioc_cell_source(cell)->str, ==, i % 2 ? "done" : "hit");
        g_autofree char *outputs = ioc_cell_outputs_json(cell);
        g_assert_cmpstr(outputs, ==, hit_output);
    }
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void disjoint_stale(gconstpointer change)
{
    Search s = disjoint_search();
    action(&s, "win.find-next");
    action(&s, "win.find-next");
    selection(&s, 3, 0, 3);
    g_signal_emit_by_name(s.all, "clicked");
    action(&s, change);  /* Displace the middle cell before the first replacement slice. */
    wait_count(&s, "Selection changed");
    action(&s, "win.undo-cells");
    wait_count(&s, "Selection changed");
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_assert_false(gtk_widget_is_sensitive(s.all));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(s.window), "find-next"));
    for (guint i = 0; i < 6; i++)
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(s.window->book, i))->str, ==, "hit");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static gboolean match_visible(Search *s)
{
    GtkWidget *view = ioc_editor_input(s->window, 0);
    GtkTextIter start, end;
    GdkRectangle rect;
    graphene_point_t point;
    if (!gtk_text_buffer_get_selection_bounds(buffer(s, 0), &start, &end))
        return FALSE;
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &start, &rect);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, rect.x, rect.y, &rect.x, &rect.y);
    return gtk_widget_compute_point(view, s->window->scroll, &GRAPHENE_POINT_INIT(rect.x, rect.y), &point) &&
           point.y >= 0 && point.y + rect.height <= gtk_widget_get_height(s->window->scroll);
}

static gboolean output_visible(Search *s, GtkWidget *output)
{
    graphene_rect_t bounds;
    return gtk_widget_get_mapped(output) && gtk_widget_compute_bounds(output, s->window->scroll, &bounds) &&
           bounds.size.height > 0 && bounds.origin.y >= 0 &&
           bounds.origin.y + bounds.size.height <= gtk_widget_get_height(s->window->scroll);
}

static void close_visited(void)
{
    const char json[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{\"jupyter\":{\"outputs_hidden\":true}},"
        "\"source\":\"\",\"execution_count\":1,\"outputs\":["
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hidden output\"}]}]}";
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_autoptr(GString) source = g_string_new(NULL);
    for (int i = 0; i < 180; i++)
        g_string_append_printf(source, "residual_%d\n", i);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), source->str, -1, NULL));
    Search s = open_book(book);
    GtkWidget *output = g_object_get_data(g_ptr_array_index(s.window->rows, 0), "output");
    g_assert_false(gtk_widget_is_visible(output));
    action(&s, "win.find");
    gtk_editable_set_text(s.query, "residual_121");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    WAIT_UNTIL(gtk_widget_get_height(ioc_editor_input(s.window, 0)) > gtk_widget_get_height(s.window->scroll) &&
               match_visible(&s));
    press(&s, GDK_KEY_Escape, 0);
    settle(&s);
    g_assert_true(match_visible(&s));

    action(&s, "win.reading");
    action(&s, "win.find");
    choose_scope(&s, "Outputs only");
    gtk_editable_set_text(s.query, "hidden output");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    WAIT_UNTIL(output_visible(&s, output));
    click_close(&s);
    settle(&s);
    g_assert_true(output_visible(&s, output));

    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(s.window->scroll));
    for (int supersede = 0; supersede <= 1; supersede++) {
        gtk_adjustment_set_value(adj, 0);
        action(&s, "win.find");
        toggle(&s, "Selection");
        wait_count(&s, "1 match");
        action(&s, "win.find-next");
        press(&s, GDK_KEY_Escape, 0);  /* Before the first reveal frame. */
        if (supersede)
            ioc_editor_jump(s.window, 0);
        settle(&s);
        g_assert_cmpint(output_visible(&s, output), ==, !supersede);
    }
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void literal_replace(void)
{
    IocNotebook *book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_autoptr(GString) source = g_string_new("π");
    while (source->len < 8191)
        g_string_append_c(source, source->len % 80 ? 'a' : '\n');
    g_string_append(source, ".*[x] .*[x]");
    g_assert_true(ioc_cell_set_source(cell, source->str, -1, NULL));
    Search s = open_book(book);
    action(&s, "win.find");
    gtk_editable_set_text(s.query, ".*[x]");
    wait_count(&s, "2 matches");
    action(&s, "win.find-next");
    selection(&s, 0, 8190, 8195);
    WAIT_UNTIL(match_visible(&s));
    action(&s, "win.replace");
    gtk_editable_set_text(s.replacement, "é.*[x]");
    g_assert_true(gtk_widget_is_sensitive(s.one));
    press(&s, GDK_KEY_Return, 0);
    wait_count(&s, "2 / 2");
    selection(&s, 0, 8197, 8202);
    g_assert_true(g_str_has_suffix(ioc_cell_source(cell)->str, "é.*[x] .*[x]"));
    gtk_text_buffer_undo(buffer(&s, 0));
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, source->str);
    g_assert_false(gtk_widget_is_sensitive(s.one));
    wait_count(&s, "2 matches");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void stale_and_save(void)
{
    IocNotebook *book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 1, "code");
    g_assert_true(ioc_cell_set_source(cell, "target", -1, NULL));
    Search s = open_book(book);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "target");
    gtk_editable_set_text(s.replacement, "oops");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    selection(&s, 1, 0, 6);
    action(&s, "win.move-up");
    g_assert_true(ioc_notebook_cell(book, 0) == cell);
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_signal_emit_by_name(s.one, "clicked");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    selection(&s, 0, 0, 6);
    g_signal_emit_by_name(s.all, "clicked");
    gtk_text_buffer_set_text(buffer(&s, 0), "new target", -1);  /* Interrupt queued work. */
    wait_count(&s, "1 match");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "new target");
    g_autofree char *dir = g_dir_make_tmp("iocaste-find-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    ioc_window_save(s.window, path);
    g_assert_true(s.window->busy);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(s.window), "find-next"));
    g_signal_emit_by_name(s.all, "clicked");
    gtk_text_buffer_set_text(buffer(&s, 0), "later", -1);
    WAIT_UNTIL(!s.window->busy);
    wait_count(&s, "0 matches");
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "later");
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autoptr(IocNotebook) disk = ioc_notebook_open(path, NULL);
    g_assert_nonnull(disk);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(disk, 0))->str, ==, "new target");
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    gtk_editable_set_text(s.query, "later");
    ioc_editor_reset(s.window, ioc_notebook_new());
    g_assert_false(gtk_widget_get_visible(s.bar));
    g_assert_cmpstr(gtk_editable_get_text(s.query), ==, "");
    action(&s, "win.find");
    gtk_editable_set_text(s.query, "pending at dispose");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void edit_other(GtkTextBuffer *first, GtkTextBuffer *other)
{
    (void)first;
    gtk_text_buffer_set_text(other, "unrelated text", -1);
}

static void nested_edit(void)
{
    IocNotebook *book = ioc_notebook_new();
    IocCell *first = ioc_notebook_cell(book, 0);
    IocCell *other = ioc_notebook_insert(book, 1, "raw");
    g_assert_true(ioc_cell_set_source(first, "remove", -1, NULL));
    g_assert_true(ioc_cell_set_source(other, "remove", -1, NULL));
    Search s = open_book(book);
    WAIT_UNTIL(!s.window->build_source);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "remove");
    wait_count(&s, "2 matches");
    gulong id = g_signal_connect_after(buffer(&s, 0), "end-user-action", G_CALLBACK(edit_other), buffer(&s, 1));
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "0 matches");
    g_signal_handler_disconnect(buffer(&s, 0), id);
    g_assert_cmpstr(ioc_cell_source(first)->str, ==, "");
    g_assert_cmpstr(ioc_cell_source(other)->str, ==, "unrelated text");
    gtk_text_buffer_undo(buffer(&s, 0));
    g_assert_cmpstr(ioc_cell_source(first)->str, ==, "remove");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void unbuilt_replace(void)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 1; i <= 12; i++)
        g_assert_nonnull(ioc_notebook_insert(book, i, "raw"));
    IocCell *last = ioc_notebook_cell(book, 12);
    g_autofree char *source = g_strnfill(1025, 'x');
    g_assert_true(ioc_cell_set_source(last, source, -1, NULL));
    Search s = open_book(book);
    ioc_editor_stop(s.window);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "x");
    wait_count(&s, "1025 matches");
    g_autofree char *large = g_strnfill(8192, 'y');
    gtk_editable_set_text(s.replacement, large);
    g_signal_emit_by_name(s.all, "clicked");
    g_assert_true(gtk_widget_is_sensitive(s.all));
    g_assert_cmpuint(s.window->rows->len, ==, 1);
    gtk_editable_set_text(s.replacement, "");
    g_signal_emit_by_name(s.all, "clicked");
    wait_count(&s, "0 matches");
    g_assert_cmpstr(ioc_cell_source(last)->str, ==, "");
    g_assert_cmpuint(s.window->selected, ==, 0);
    gtk_text_buffer_undo(buffer(&s, 12));
    g_assert_cmpstr(ioc_cell_source(last)->str, ==, source);
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void bounded(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_autofree char *many = g_strnfill(110000, 'x');
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 1, "raw"), many, -1, NULL));
    Search s = open_book(book);
    ioc_editor_stop(s.window);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "x");
    wait_count(&s, "100000+ matches");
    g_assert_cmpuint(s.window->rows->len, ==, 1);
    g_assert_false(gtk_widget_is_sensitive(s.all));
    gtk_editable_set_text(s.query, "xxxxz");
    wait_count(&s, "0 matches");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void hidden(void)
{
    const char json[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{\"jupyter\":{\"source_hidden\":true,\"outputs_hidden\":true}},"
        "\"source\":\"hidden source\",\"execution_count\":1,\"outputs\":["
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hidden output\"}]}]}";
    Search s = open_book(ioc_notebook_parse(json, strlen(json), NULL));
    GtkWidget *card = g_ptr_array_index(s.window->rows, 0);
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(s.window, 0)));
    g_assert_false(gtk_widget_is_visible(output));
    action(&s, "win.find");
    toggle(&s, "Outputs");
    gtk_editable_set_text(s.query, "hidden");
    wait_count(&s, "2 matches");
    action(&s, "win.find-next");
    selection(&s, 0, 0, 6);
    g_assert_false(gtk_widget_is_visible(output));
    action(&s, "win.find-next");
    g_assert_true(gtk_widget_is_visible(output));
    g_assert_false(ioc_notebook_is_dirty(s.window->book));
    g_autofree char *same = ioc_notebook_serialize(s.window->book, NULL);
    g_assert_cmpstr(same, ==, json);
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void reading(void)
{
    IocNotebook *book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 1, "markdown");
    g_assert_true(ioc_cell_set_source(cell, "# target", -1, NULL));
    Search s = open_book(book);
    action(&s, "win.replace");
    gtk_editable_set_text(s.query, "target");
    gtk_editable_set_text(s.replacement, "oops");
    wait_count(&s, "1 match");
    g_signal_emit_by_name(s.all, "clicked");
    action(&s, "win.reading"); /* Stop a queued Replace All before its first slice. */
    wait_count(&s, "1 match");
    g_assert_false(gtk_widget_is_visible(s.all));
    g_signal_emit_by_name(s.all, "clicked");
    action(&s, "win.find-next");
    selection(&s, 1, 2, 8);
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(ioc_editor_input(s.window, 1))));
    g_assert_true(gtk_widget_get_visible(GTK_WIDGET(s.context)));
    action(&s, "win.reading");
    wait_count(&s, "1 match");
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(s.window, 1)));
    action(&s, "win.replace");
    g_assert_true(gtk_widget_is_sensitive(s.all));
    g_assert_cmpstr(ioc_cell_source(cell)->str, ==, "# target");
    gtk_window_destroy(GTK_WINDOW(s.window));
}

static void folded(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 1, "markdown"), "# Section", -1, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_insert(book, 2, "code"), "target", -1, NULL));
    Search s = open_book(book);
    WAIT_UNTIL(!s.window->build_source);
    ioc_editor_focus(s.window, 1);
    action(&s, "win.fold-section");
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(s.window, 2)));
    action(&s, "win.find");
    gtk_editable_set_text(s.query, "target");
    wait_count(&s, "1 match");
    action(&s, "win.find-next");
    selection(&s, 2, 0, 6);
    gtk_window_destroy(GTK_WINDOW(s.window));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        /* Avoid stale Broadway render nodes on tall viewport changes. */
        g_setenv("GSK_RENDERER", "cairo", TRUE);
        g_log_set_writer_func(broadway_log, NULL, NULL);
    }
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/find/navigation", navigation);
    g_test_add_func("/find/close-unvisited", close_unvisited);
    g_test_add_func("/find/close-visited", close_visited);
    g_test_add_func("/find/reader-return", reader_return);
    g_test_add_func("/find/outputs-undo", outputs_and_undo);
    g_test_add_func("/find/scope/sources", source_scopes);
    g_test_add_func("/find/scope/outputs", output_scope);
    g_test_add_func("/find/output-log", output_log);
    g_test_add_func("/find/disjoint/navigation", disjoint_find);
    g_test_add_func("/find/disjoint/replace-all", disjoint_replace_all);
    g_test_add_data_func("/find/disjoint/move", "win.move-up", disjoint_stale);
    g_test_add_data_func("/find/disjoint/remove", "win.cut-cells", disjoint_stale);
    g_test_add_func("/find/literal-replace", literal_replace);
    g_test_add_func("/find/stale-save", stale_and_save);
    g_test_add_func("/find/nested-edit", nested_edit);
    g_test_add_func("/find/unbuilt-replace", unbuilt_replace);
    g_test_add_func("/find/bounded", bounded);
    g_test_add_func("/find/folded", folded);
    g_test_add_func("/find/hidden", hidden);
    g_test_add_func("/find/reading", reading);
    return g_test_run();
}
