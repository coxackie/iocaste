#include "outline.h"

#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 8 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static IocNotebook *empty_book(void)
{
    IocNotebook *book = ioc_notebook_new();
    g_assert_true(ioc_notebook_remove(book, 0));
    return book;
}

static void add(IocNotebook *book, const char *kind, const char *source)
{
    IocCell *cell = ioc_notebook_insert(book, ioc_notebook_count(book), kind);
    g_assert_nonnull(cell);
    g_assert_true(ioc_cell_set_source(cell, source, -1, NULL));
}

static IocNotebook *nested(void)
{
    g_autoptr(IocNotebook) book = empty_book();
    add(book, "markdown", "# Report");
    add(book, "code", "setup()");
    add(book, "markdown", "## North");
    add(book, "code", "a");
    add(book, "markdown", "### Summary");
    add(book, "code", "b");
    add(book, "markdown", "South\n-----");
    add(book, "raw", "c");
    add(book, "markdown", "# Next");
    add(book, "code", "d");
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    return ioc_notebook_parse(json, strlen(json), NULL);
}

static IocWindow *open_book(IocNotebook *book)
{
    g_assert_nonnull(book);
    IocWindow *window = ioc_window_new(app, NULL);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(window)));
    ioc_editor_reset(window, book);
    return window;
}

static gboolean enabled(IocWindow *window, const char *name)
{
    return g_action_group_get_action_enabled(G_ACTION_GROUP(window), name);
}

static void action(IocWindow *window, const char *name)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(window), name, NULL));
}

static GtkWidget *card(IocWindow *window, guint index)
{
    g_assert_cmpuint(index, <, window->rows->len);
    return g_ptr_array_index(window->rows, index);
}

static GtkTextBuffer *buffer(IocWindow *window, guint index)
{
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(window, index)));
}

static void focused(IocWindow *window, guint index)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(window));
    g_assert_cmpuint(window->selected, ==, index);
    g_assert_true(gtk_widget_get_visible(card(window, index)));
    g_assert_nonnull(focus);
    g_assert_true(gtk_widget_is_ancestor(focus, card(window, index)));
}

static void visibility(IocWindow *window, const char *expected)
{
    g_assert_cmpuint(window->rows->len, ==, strlen(expected));
    for (guint i = 0; expected[i]; i++)
        g_assert_cmpint(gtk_widget_get_visible(card(window, i)), ==, expected[i] == '1');
}

static void section(IocWindow *window, guint index, guint first, guint end)
{
    guint a, b;
    g_assert_true(ioc_outline_section(window, index, &a, &b));
    g_assert_cmpuint(a, ==, first);
    g_assert_cmpuint(b, ==, end);
}

static void sections(void)
{
    IocNotebook *book = empty_book();
    add(book, "code", "# not Markdown");
    add(book, "raw", "Not a heading\n===");
    add(book, "markdown", "#NoSpace\n\n    # indented code\n\n\\# escaped");
    add(book, "markdown", "# Report\n\n## Station 01");
    add(book, "markdown", "```python\n# not a title\n```\n\n~~~\nHidden\n===\n~~~");
    add(book, "markdown", "notes\n\n   #### **Deep** [label](https://example.org) ###");
    add(book, "code", "# comment");
    add(book, "markdown", "> ### In a quote");
    add(book, "markdown", "Station\n02\n----");
    add(book, "markdown", "- ###### In a list");
    add(book, "markdown", "Next report\n====\n\n### Repeat");
    add(book, "markdown", "### Repeat");
    IocWindow *window = open_book(book);
    g_assert_cmpuint(window->rows->len, ==, 1);
    g_assert_cmpuint(window->build_source, !=, 0);
    g_assert_true(enabled(window, "outline"));
    g_assert_false(enabled(window, "fold-section"));
    for (guint i = 0; i < 3; i++)
        g_assert_false(ioc_outline_section(window, i, NULL, NULL));
    section(window, 3, 3, 8);
    section(window, 4, 3, 8);
    section(window, 5, 5, 7);
    section(window, 6, 5, 7);
    section(window, 7, 7, 8);
    section(window, 8, 8, 10);
    section(window, 9, 9, 10);
    section(window, 10, 10, 11);
    section(window, 11, 11, 12);
    g_assert_false(ioc_outline_section(window, 12, NULL, NULL));
    g_assert_false(ioc_outline_section(window, G_MAXUINT, NULL, NULL));
    /* N4 can query first, before any window update or target widget. */
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 8), "ordinary text", -1, NULL));
    section(window, 8, 7, 10);
    section(window, 3, 3, 10);
    g_assert_true(ioc_notebook_move(book, 10, 6));
    section(window, 3, 3, 6);
    g_assert_true(ioc_notebook_remove(book, 6));
    section(window, 3, 3, 11);
    g_assert_cmpuint(window->rows->len, ==, 1);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void sparse_folds(void)
{
    IocWindow *w = open_book(nested());
    WAIT_UNTIL(!w->build_source);
    ioc_editor_focus(w, 6);
    action(w, "win.fold-section");
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    gtk_bitset_add(set, 9);
    ioc_editor_select_set(w, set, 9, 9);
    visibility(w, "1111111011");  /* The gap remains folded. */
    action(w, "win.cut-cells");
    ioc_editor_focus(w, 1);  /* North still contains the Summary heading. */
    action(w, "win.fold-section");
    action(w, "win.undo-cells");
    g_assert_true(gtk_bitset_equals(w->selection, set));
    focused(w, 9);
    visibility(w, "1111111011");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void folds(void)
{
    IocWindow *window = open_book(nested());
    guint64 revision = ioc_notebook_revision(window->book);
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_false(enabled(window, "unfold-all"));
    action(window, "win.fold-section");
    focused(window, 0);
    WAIT_UNTIL(!window->build_source);
    visibility(window, "1000000011");
    section(window, 5, 4, 6);
    action(window, "win.fold-section");
    visibility(window, "1111111111");

    ioc_editor_focus(window, 9);
    action(window, "win.fold-section");
    focused(window, 8);
    ioc_editor_focus(window, 5);
    action(window, "win.fold-section");
    focused(window, 4);
    ioc_editor_focus(window, 3);
    action(window, "win.fold-section");
    focused(window, 2);
    visibility(window, "1110001110");
    ioc_editor_focus(window, 1);
    action(window, "win.fold-section");
    focused(window, 0);
    visibility(window, "1000000010");
    action(window, "win.next");
    focused(window, 8);
    g_assert_false(enabled(window, "next"));
    action(window, "win.previous");
    focused(window, 0);
    visibility(window, "1000000010");
    action(window, "win.fold-section");
    visibility(window, "1110001110");
    action(window, "win.fold-section");
    ioc_outline_reveal(window, 4);
    focused(window, 0);
    visibility(window, "1111101110");
    ioc_editor_focus(window, 5);
    focused(window, 5);
    visibility(window, "1111111110");
    GtkWidget *expand = g_object_get_data(G_OBJECT(card(window, 8)), "outline-expand");
    g_assert_true(GTK_IS_BUTTON(expand));
    g_signal_emit_by_name(expand, "clicked");
    focused(window, 8);
    visibility(window, "1111111111");
    g_assert_false(enabled(window, "unfold-all"));
    ioc_editor_focus(window, 2);
    action(window, "win.fold-section");
    ioc_editor_focus(window, 0);
    action(window, "win.fold-section");
    g_assert_true(enabled(window, "unfold-all"));
    action(window, "win.unfold-all");
    visibility(window, "1111111111");
    action(window, "win.fold-section");
    action(window, "win.extend-down");
    focused(window, 1);
    visibility(window, "1111111111");
    g_assert_cmpuint(window->anchor, ==, 0);
    g_assert_false(enabled(window, "unfold-all"));
    g_assert_false(ioc_notebook_is_dirty(window->book));
    g_assert_cmpuint(ioc_notebook_revision(window->book), ==, revision);
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *find_widget(GtkWidget *parent, GType type, const char *css)
{
    if (g_type_is_a(G_OBJECT_TYPE(parent), type) && (!css || gtk_widget_has_css_class(parent, css)))
        return parent;
    for (GtkWidget *w = gtk_widget_get_first_child(parent); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found = find_widget(w, type, css);
        if (found)
            return found;
    }
    return NULL;
}

static GtkWidget *popup(IocWindow *window)
{
    GtkWidget *button = find_widget(GTK_WIDGET(window), GTK_TYPE_MENU_BUTTON, "notebook-outline");
    g_assert_nonnull(button);
    action(window, "win.outline");
    GtkWidget *popover = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(button)));
    WAIT_UNTIL(gtk_widget_get_mapped(popover));
    return popover;
}

static GtkListView *list_in(GtkWidget *popover)
{
    GtkWidget *list = find_widget(popover, GTK_TYPE_LIST_VIEW, NULL);
    g_assert_nonnull(list);
    return GTK_LIST_VIEW(list);
}

static void navigator(void)
{
    IocNotebook *book = empty_book();
    add(book, "markdown", "# Report\n\n## Station 01");
    for (guint i = 1; i < 36; i++)
        add(book, "code", "pass");
    add(book, "markdown", "~~~\n# false\n~~~\n\n### [Café](https://example.org) **Summary**");
    add(book, "markdown", "Station 02\n---");
    add(book, "markdown", "### Café Summary");
    IocWindow *window = open_book(book);
    section(window, 0, 0, 37);
    action(window, "win.fold-section");
    /* Station 02 shares the report parent, not Station 01's fold. */
    ioc_outline_reveal(window, 37);
    g_assert_true(enabled(window, "unfold-all"));
    GtkWidget *popover = popup(window);
    GtkWidget *search = find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL);
    g_assert_nonnull(search);
    GtkListView *list = list_in(popover);
    GListModel *items = G_LIST_MODEL(gtk_list_view_get_model(list));
    g_assert_true(gtk_list_view_get_single_click_activate(list));
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 5);
    gtk_editable_set_text(GTK_EDITABLE(search), "false");
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 0);
    g_signal_emit_by_name(search, "activate");
    g_assert_cmpuint(window->selected, ==, 0);
    gtk_editable_set_text(GTK_EDITABLE(search), "CAFÉ sum");
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 2);
    g_autoptr(GtkStringObject) first = g_list_model_get_item(items, 0);
    g_assert_cmpstr(gtk_string_object_get_string(first), ==, "Café Summary");
    g_assert_cmpuint(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(first), "depth")), ==, 2);
    g_assert_cmpuint(window->rows->len, <, 37);
    g_signal_emit_by_name(list, "activate", 0u);
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(window, 36);
    g_assert_false(enabled(window, "unfold-all"));
    g_assert_false(enabled(window, "fold-section"));
    popup(window);
    gtk_editable_set_text(GTK_EDITABLE(search), "station 02");
    g_signal_emit_by_name(search, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(window, 37);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void revisions(void)
{
    IocWindow *window = open_book(nested());
    WAIT_UNTIL(!window->build_source);
    ioc_editor_focus(window, 2);
    GtkWidget *heading = card(window, 2);
    action(window, "win.fold-section");
    action(window, "win.move-up");
    g_assert_true(card(window, 1) == heading);
    section(window, 1, 1, 6);
    visibility(window, "1100001111");
    gtk_text_buffer_set_text(buffer(window, 1), "plain text", -1);
    visibility(window, "1111111111");
    section(window, 1, 0, 8);
    g_assert_false(enabled(window, "unfold-all"));
    gtk_text_buffer_set_text(buffer(window, 1), "# New", -1);
    section(window, 0, 0, 1);
    section(window, 1, 1, 8);
    action(window, "win.fold-section");
    ioc_editor_focus(window, 8);
    gtk_text_buffer_set_text(buffer(window, 8), "not a heading", -1);
    focused(window, 8);
    visibility(window, "1111111111");
    section(window, 8, 6, 10);
    g_assert_false(enabled(window, "unfold-all"));
    gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *find_response(GtkWidget *parent, const char *label)
{
    if (GTK_IS_BUTTON(parent) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(parent)), label))
        return parent;
    for (GtkWidget *w = gtk_widget_get_first_child(parent); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found = find_response(w, label);
        if (found)
            return found;
    }
    return NULL;
}

static void removal(void)
{
    IocWindow *window = open_book(nested());
    WAIT_UNTIL(!window->build_source);
    ioc_editor_focus(window, 2);
    action(window, "win.fold-section");
    g_autoptr(GtkWidget) removed = g_object_ref(card(window, 2));
    GtkWidget *expand = g_object_get_data(G_OBJECT(removed), "outline-expand");
    g_assert_true(GTK_IS_BUTTON(expand));
    action(window, "win.delete");
    AdwApplicationWindow *app_window = ADW_APPLICATION_WINDOW(window);
    AdwDialog *dialog = adw_application_window_get_visible_dialog(app_window);
    if (dialog) {
        const char *label = adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog), "delete");
        g_assert_nonnull(label);
        GtkWidget *button = find_response(GTK_WIDGET(dialog), label);
        g_assert_nonnull(button);
        g_signal_emit_by_name(button, "clicked");
    }
    WAIT_UNTIL(!adw_application_window_get_visible_dialog(app_window) && window->rows->len == 9);
    section(window, 2, 0, 7);
    visibility(window, "111111111");
    g_assert_false(enabled(window, "unfold-all"));
    ioc_editor_focus(window, 7);
    g_signal_emit_by_name(expand, "clicked");
    focused(window, 7);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void stale(void)
{
    IocWindow *window = open_book(nested());
    WAIT_UNTIL(!window->build_source);
    GtkWidget *popover = popup(window);
    g_autoptr(GtkListView) old = g_object_ref(list_in(popover));
    gtk_text_buffer_set_text(buffer(window, 2), "No heading", -1);
    section(window, 3, 0, 8);
    g_assert_true(old != list_in(popover));
    g_signal_emit_by_name(old, "activate", 1u);
    g_assert_cmpuint(window->selected, ==, 0);
    g_autoptr(GtkListView) edited = g_object_ref(list_in(popover));
    ioc_editor_reset(window, nested());
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    section(window, 3, 2, 6);
    action(window, "win.fold-section");
    popup(window);
    g_signal_emit_by_name(edited, "activate", 1u);
    g_assert_cmpuint(window->selected, ==, 0);
    ioc_outline_update(window, FALSE);
    g_assert_false(enabled(window, "outline"));
    g_assert_false(enabled(window, "fold-section"));
    g_assert_false(enabled(window, "unfold-all"));
    /* Same revision, different document; no inherited folds or titles. */
    ioc_editor_reset(window, ioc_notebook_new());
    g_assert_false(ioc_outline_section(window, 0, NULL, NULL));
    g_assert_false(enabled(window, "outline"));
    g_assert_false(enabled(window, "unfold-all"));
    ioc_editor_reset(window, empty_book());
    g_assert_false(ioc_outline_section(window, 0, NULL, NULL));
    g_assert_false(enabled(window, "fold-section"));
    gtk_window_destroy(GTK_WINDOW(window));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/outline/sections", sections);
    g_test_add_func("/outline/folds", folds);
    g_test_add_func("/outline/sparse-folds", sparse_folds);
    g_test_add_func("/outline/navigator", navigator);
    g_test_add_func("/outline/revisions", revisions);
    g_test_add_func("/outline/removal", removal);
    g_test_add_func("/outline/stale", stale);
    return g_test_run();
}
