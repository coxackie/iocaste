#include "outline.h"
#include "broadway.h"
#include "gui-wait.h"
#include "stations.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 8, #condition)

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
    IocWindow *window = ioc_window_new_for_book(app, book);
    WAIT_UNTIL(gtk_widget_get_mapped(GTK_WIDGET(window)));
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
    /* Let GTK finish registering the first editor's Wayland input context
     * before destroying it. The index checks above precede all dispatch. */
    WAIT_UNTIL(!window->build_source && gtk_widget_get_height(card(window, 0)) > 0);
    section(window, 3, 3, 11);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void promote(GtkTextBuffer *text)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(text, &start);
    gtk_text_buffer_get_iter_at_offset(text, &end, 1);
    gtk_text_buffer_delete(text, &start, &end);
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

    /* North grows over selected South. Keep Summary in the gap folded,
     * and keep South's own body folded even though its heading is selected. */
    ioc_editor_focus(w, 4);
    action(w, "win.fold-section");
    ioc_editor_focus(w, 2);
    action(w, "win.fold-section");
    gtk_bitset_remove(set, 3);
    gtk_bitset_add(set, 2);
    gtk_bitset_add(set, 6);
    ioc_editor_select_set(w, set, 2, 2);
    visibility(w, "1110001011");
    promote(buffer(w, 2));
    section(w, 2, 2, 8);
    visibility(w, "1111101011");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void fold_first(IocWindow *w, GtkBitset *set)
{
    action(w, "win.fold-section");
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    ioc_editor_select_set(w, set, 0, 0);
    visibility(w, "1011");
}

static void heading_selection(void)
{
    IocNotebook *book = empty_book();
    add(book, "markdown", "## A");
    add(book, "raw", "one");
    add(book, "markdown", "## B");
    add(book, "raw", "two");
    IocWindow *w = open_book(book);
    WAIT_UNTIL(!w->build_source);
    g_signal_emit_by_name(g_object_get_data(G_OBJECT(card(w, 0)), "markdown-toggle"), "clicked");
    GtkTextBuffer *text = buffer(w, 0);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 3);
    fold_first(w, set);
    promote(text);
    section(w, 0, 0, 4);
    g_assert_true(gtk_bitset_equals(w->selection, set));
    focused(w, 0);
    visibility(w, "1111");

    gtk_text_buffer_undo(text);
    fold_first(w, set);
    gtk_text_buffer_redo(text);
    visibility(w, "1111");
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(text, &start);
    gtk_text_buffer_insert(text, &start, "#", 1);
    fold_first(w, set);
    gtk_text_buffer_undo(text);
    g_assert_true(gtk_bitset_equals(w->selection, set));
    focused(w, 0);
    visibility(w, "1111");
    action(w, "win.cut-cells");
    action(w, "win.undo-cells");
    g_assert_true(gtk_bitset_equals(w->selection, set));
    visibility(w, "1111");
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
    g_assert_false(gtk_list_view_get_single_click_activate(list));
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 5);
    gtk_editable_set_text(GTK_EDITABLE(search), "false");
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 0);
    g_signal_emit_by_name(search, "activate");
    g_assert_cmpuint(window->selected, ==, 0);
    gtk_editable_set_text(GTK_EDITABLE(search), "CAFÉ sum");
    g_assert_cmpuint(g_list_model_get_n_items(items), ==, 2);
    g_autoptr(GtkStringObject) first = g_list_model_get_item(items, 0);
    g_assert_cmpstr(gtk_string_object_get_string(first), ==, "Report Station 01 Café Summary");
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

static void replaced_heading(void)
{
    IocNotebook *book = nested();
    IocWindow *window = open_book(book);
    section(window, 3, 2, 6);
    /* Replace an unbuilt heading between queries. Its address may be reused. */
    g_assert_cmpuint(window->rows->len, ==, 1);
    guint64 revision = ioc_cell_revision(ioc_notebook_cell(book, 2));
    g_assert_true(ioc_notebook_remove(book, 2));
    IocCell *blank = ioc_notebook_insert(book, 2, "markdown");
    g_assert_nonnull(blank);
    g_assert_cmpuint(ioc_cell_revision(blank), ==, revision);
    section(window, 3, 0, 8);
    WAIT_UNTIL(!window->build_source);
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

static GtkWidget *find_text(GtkWidget *parent, const char *label)
{
    if ((GTK_IS_BUTTON(parent) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(parent)), label)) ||
        (GTK_IS_LABEL(parent) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(parent)), label)))
        return parent;
    for (GtkWidget *w = gtk_widget_get_first_child(parent); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found = find_text(w, label);
        if (found)
            return found;
    }
    return NULL;
}

static GtkWidget *control(GtkWidget *popover, const char *label, gboolean sensitive)
{
    GtkWidget *button = find_text(popover, label);
    g_assert_true(GTK_IS_BUTTON(button));
    g_assert_cmpint(gtk_widget_is_sensitive(button), ==, sensitive);
    return button;
}

static void named_fold(void)
{
    IocWindow *w = open_book(nested());
    WAIT_UNTIL(!w->build_source);
    ioc_editor_focus(w, 9);
    GtkWidget *popover = popup(w);
    GtkEditable *search = GTK_EDITABLE(find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL));
    gtk_editable_set_text(search, "missing");
    control(popover, "Go To", FALSE);
    control(popover, "Fold Section", FALSE);
    control(popover, "Run Section", FALSE);
    gtk_editable_set_text(search, "south");
    g_assert_nonnull(find_text(popover, "0 code cells"));
    control(popover, "Run Section", FALSE);
    gtk_editable_set_text(search, "north");
    g_assert_nonnull(find_text(popover, "Cell 3 · North"));
    g_assert_nonnull(find_text(popover, "2 code cells"));
    g_assert_cmpuint(w->selected, ==, 9);
    g_signal_emit_by_name(control(popover, "Fold Section", TRUE), "clicked");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(w, 9);
    visibility(w, "1110001111");
    popup(w);
    gtk_editable_set_text(search, "north");
    g_signal_emit_by_name(control(popover, "Unfold Section", TRUE), "clicked");
    focused(w, 9);
    visibility(w, "1111111111");

    /* The active editor must not be left inside the newly hidden body. */
    ioc_editor_focus(w, 3);
    popup(w);
    g_signal_emit_by_name(control(popover, "Fold Section", TRUE), "clicked");
    focused(w, 2);
    visibility(w, "1110001111");
    gtk_window_destroy(GTK_WINDOW(w));
}

static IocWindow *queue_only(IocNotebook *book)
{
    g_assert_true(ioc_notebook_set_kernel(book, "ioc-outline", "Outline", "test", NULL));
    IocWindow *w = open_book(book);
    WAIT_UNTIL(enabled(w, "run-all"));
    /* Accept real batches but never start a kernel or dispatch the queue. */
    w->phase = IOC_STARTING;
    ioc_window_update(w);
    return w;
}

static void hierarchy(void)
{
    g_autofree char *json = stations_json();
    IocWindow *w = queue_only(ioc_notebook_parse(json, strlen(json), NULL));
    ioc_editor_focus(w, 83);
    GtkWidget *popover = popup(w);
    GtkEditable *search = GTK_EDITABLE(find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL));
    GtkListView *list = list_in(popover);
    GtkSingleSelection *model = GTK_SINGLE_SELECTION(gtk_list_view_get_model(list));
    GObject *current = gtk_single_selection_get_selected_item(model);
    g_assert_nonnull(find_text(popover, "Cell 84 · Profile"));
    gtk_editable_set_text(search, "Profile");
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(model)), ==, 9);
    g_assert_true(gtk_single_selection_get_selected_item(model) == current);
    gtk_editable_set_text(search, "station 08 PROFILE");
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(model)), ==, 1);
    g_assert_true(gtk_single_selection_get_selected_item(model) == current);
    WAIT_UNTIL(find_text(GTK_WIDGET(list), "Weekly water levels › Station 08"));
    gtk_editable_set_text(search, "");
    g_assert_true(gtk_single_selection_get_selected_item(model) == current);

    /* A deliberate choice in the filtered list also survives clearing. */
    gtk_editable_set_text(search, "Profile");
    gtk_single_selection_set_selected(model, 1);
    gtk_editable_set_text(search, "");
    g_assert_nonnull(find_text(popover, "Cell 18 · Profile"));
    g_assert_cmpuint(w->selected, ==, 83);
    g_signal_emit_by_name(search, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(w, 17);

    popup(w);
    gtk_editable_set_text(search, "Station 08 Profile");
    g_assert_nonnull(find_text(popover, "Cell 84 · Profile"));
    g_assert_nonnull(find_text(popover, "4 code cells"));
    g_assert_cmpuint(w->selected, ==, 17);
    g_signal_emit_by_name(search, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(w, 83);
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static double top(IocWindow *w, guint index)
{
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(card(w, index), w->scroll, &bounds));
    return bounds.origin.y;
}

static void fold_position(void)
{
    g_autofree char *json = stations_json();
    IocWindow *w = open_book(ioc_notebook_parse(json, strlen(json), NULL));
    WAIT_UNTIL(!w->build_source && gtk_widget_get_height(card(w, 99)) > 0);
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 83);
    ioc_editor_select_set(w, set, 0, 83);
    WAIT_UNTIL(!w->scroll_tick && top(w, 83) < gtk_widget_get_height(w->scroll));
    guint back = w->back.length;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    /* Read elsewhere without moving the keyboard selection. Station 02 is
     * above the viewport and inside the span, but not in the selection. */
    gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + top(w, 60) + 10);
    WAIT_UNTIL(ABS(top(w, 60) + 10) <= 1);
    for (guint i = 0; i < 2; i++) {
        double height = gtk_adjustment_get_upper(adj);
        GtkWidget *popover = popup(w);
        GtkEditable *search = GTK_EDITABLE(find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL));
        gtk_editable_set_text(search, "Station 02");
        g_assert_nonnull(find_text(popover, "Cell 13 · Station 02"));
        g_signal_emit_by_name(control(popover, i ? "Unfold Section" : "Fold Section", TRUE), "clicked");
        WAIT_UNTIL(!gtk_widget_get_mapped(popover) && gtk_adjustment_get_upper(adj) != height && !w->scroll_tick);
        g_assert_cmpint(gtk_widget_get_visible(card(w, 20)), ==, i != 0);
        g_assert_true(gtk_bitset_equals(w->selection, set));
        g_assert_cmpuint(w->anchor, ==, 0);
        g_assert_cmpuint(w->back.length, ==, back);
        focused(w, 83);
        g_assert_cmpfloat_with_epsilon(top(w, 60), -10, 1);
    }
    gtk_window_destroy(GTK_WINDOW(w));
}

static void shortcut(GtkWidget *widget, guint key)
{
    g_autoptr(GtkShortcutTrigger) trigger = gtk_keyval_trigger_new(key, 0);
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(c))
            continue;
        for (guint j = 0; j < g_list_model_get_n_items(G_LIST_MODEL(c)); j++) {
            g_autoptr(GtkShortcut) binding = g_list_model_get_item(G_LIST_MODEL(c), j);
            if (gtk_shortcut_trigger_equal(trigger, gtk_shortcut_get_trigger(binding))) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(binding),
                    GTK_SHORTCUT_ACTION_EXCLUSIVE, widget, gtk_shortcut_get_arguments(binding)));
                return;
            }
        }
    }
    g_error("No %s binding on %s", gdk_keyval_name(key), G_OBJECT_TYPE_NAME(widget));
}


static void keyboard(void)
{
    IocWindow *w = queue_only(nested());
    ioc_editor_focus(w, 5);
    GtkWidget *popover = popup(w);
    GtkListView *list = list_in(popover);
    GtkSingleSelection *model = GTK_SINGLE_SELECTION(gtk_list_view_get_model(list));
    WAIT_UNTIL(gtk_widget_get_height(GTK_WIDGET(list)) > 0);
    g_assert_cmpuint(gtk_single_selection_get_selected(model), ==, 2);

    g_assert_nonnull(gtk_widget_get_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), GTK_TYPE_SEARCH_ENTRY));
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_widget_is_focus(control(popover, "Go To", TRUE)));
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_widget_is_ancestor(find_text(GTK_WIDGET(list), "Summary"), gtk_window_get_focus(GTK_WINDOW(w))));
    shortcut(GTK_WIDGET(list), GDK_KEY_Up);
    g_assert_cmpuint(gtk_single_selection_get_selected(model), ==, 1);
    GtkWidget *row = gtk_window_get_focus(GTK_WINDOW(w));
    g_assert_true(gtk_widget_is_ancestor(find_text(GTK_WIDGET(list), "North"), row));
    shortcut(row, GDK_KEY_space);
    g_assert_true(gtk_widget_get_mapped(popover));
    g_assert_nonnull(find_text(popover, "Cell 3 · North"));
    g_assert_cmpuint(w->selected, ==, 5);
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_widget_is_focus(control(popover, "Fold Section", TRUE)));
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_widget_is_focus(control(popover, "Run Section", TRUE)));
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_BACKWARD));
    g_assert_true(gtk_widget_child_focus(popover, GTK_DIR_TAB_BACKWARD));
    g_assert_true(gtk_widget_is_focus(row));
    shortcut(row, GDK_KEY_Return);
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    /* A double-click also tries to focus the row after emitting activate. */
    g_assert_false(gtk_widget_grab_focus(row));
    focused(w, 2);
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void named_run(void)
{
    IocNotebook *book = empty_book();
    add(book, "code", "outside");
    add(book, "markdown", "# Water levels\n\n## Station 08");
    add(book, "code", "setup");
    add(book, "markdown", "### Summary");
    add(book, "code", "mean");
    add(book, "code", "peak");
    add(book, "markdown", "### Profile");
    for (guint i = 0; i < 4; i++)
        add(book, "code", "plot");
    add(book, "code", " \t\n");
    add(book, "markdown", "## Station 09");
    add(book, "code", "outside");
    IocWindow *w = queue_only(book);
    g_assert_false(enabled(w, "run-section"));
    GtkWidget *popover = popup(w);
    GtkEditable *search = GTK_EDITABLE(find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL));
    gtk_editable_set_text(search, "water");
    control(popover, "Fold Section", FALSE);
    control(popover, "Run Section", FALSE);
    control(popover, "Go To", TRUE);
    gtk_editable_set_text(search, "station 08");
    control(popover, "Run Section", TRUE);
    g_signal_emit_by_name(control(popover, "Go To", TRUE), "clicked");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(w, 1);
    popup(w);
    gtk_editable_set_text(search, "summary");
    control(popover, "Run Section", TRUE);
    g_signal_emit_by_name(search, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    focused(w, 3);
    action(w, "win.fold-section");
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 8);
    gtk_bitset_add(set, 13);
    ioc_editor_select_set(w, set, 13, 8);
    WAIT_UNTIL(!w->scroll_tick);
    GtkAdjustment *scroll = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    double top = gtk_adjustment_get_value(scroll);
    popup(w);
    g_assert_nonnull(find_text(popover, "Cell 7 · Profile"));
    g_assert_nonnull(find_text(popover, "4 code cells"));
    GtkListView *list = list_in(popover);
    g_assert_false(gtk_list_view_get_single_click_activate(list));
    GtkWidget *parent = find_text(GTK_WIDGET(list), "Station 08");
    g_assert_nonnull(parent);
    g_assert_true(gtk_widget_activate_action(parent, "listitem.select", "(bb)", FALSE, FALSE));
    g_assert_true(gtk_widget_get_mapped(popover));
    g_assert_true(gtk_selection_model_is_selected(gtk_list_view_get_model(list), 1));
    g_assert_nonnull(find_text(popover, "Cell 2 · Station 08"));
    g_assert_nonnull(find_text(popover, "7 code cells"));
    g_assert_cmpuint(w->selected, ==, 8);
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));
    w->phase = IOC_INTERRUPTING;
    ioc_window_update(w);
    g_signal_emit_by_name(control(popover, "Run Section", FALSE), "clicked");
    g_assert_true(gtk_widget_get_mapped(popover));
    w->phase = IOC_STARTING;
    ioc_window_update(w);
    g_signal_emit_by_name(control(popover, "Run Section", TRUE), "clicked");
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->anchor, ==, 13);
    g_assert_cmpuint(w->selected, ==, 8);
    g_assert_cmpfloat(gtk_adjustment_get_value(scroll), ==, top);
    visibility(w, "11110011111111");
    for (guint i = 0; i < w->rows->len; i++) {
        gboolean expected = i == 2 || i == 4 || i == 5 || (i >= 7 && i <= 10);
        g_assert_cmpint(ioc_execution_pending(w, card(w, i)), ==, expected);
    }
    gtk_window_destroy(GTK_WINDOW(w));
}

static void stale_target(void)
{
    IocWindow *w = queue_only(nested());
    ioc_editor_focus(w, 9);
    GtkWidget *popover = popup(w);
    GtkEditable *search = GTK_EDITABLE(find_widget(popover, GTK_TYPE_SEARCH_ENTRY, NULL));
    gtk_editable_set_text(search, "north");
    g_autoptr(GtkWidget) run = g_object_ref(control(popover, "Run Section", TRUE));
    g_autoptr(GtkWidget) fold = g_object_ref(control(popover, "Fold Section", TRUE));
    gtk_text_buffer_set_text(buffer(w, 3), "  ", -1);
    g_assert_nonnull(find_text(popover, "1 code cell"));
    g_signal_emit_by_name(run, "clicked");
    g_signal_emit_by_name(fold, "clicked");
    g_assert_true(gtk_widget_get_mapped(popover));
    g_autoptr(GtkWidget) next = g_object_ref(control(popover, "Run Section", TRUE));
    g_autoptr(GtkWidget) toggle = g_object_ref(control(popover, "Fold Section", TRUE));
    /* The index can observe a new revision before the window refreshes. */
    guint64 number = 1;
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(w->book, 5), &number, "[]", NULL));
    section(w, 3, 2, 6);
    g_signal_emit_by_name(next, "clicked");
    g_signal_emit_by_name(toggle, "clicked");
    g_assert_true(gtk_widget_get_mapped(popover));
    ioc_window_update(w);
    g_autoptr(GtkWidget) refreshed = g_object_ref(control(popover, "Run Section", TRUE));
    g_assert_true(next != refreshed);
    g_assert_cmpuint(w->selected, ==, 9);
    visibility(w, "1111111111");
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));

    w->phase = IOC_OFF;
    IocNotebook *replacement = nested();
    g_assert_true(ioc_notebook_set_kernel(replacement, "ioc-outline", "Outline", "test", NULL));
    ioc_editor_reset(w, replacement);
    WAIT_UNTIL(!gtk_widget_get_mapped(popover) && enabled(w, "run-all"));
    w->phase = IOC_STARTING;
    ioc_window_update(w);
    popup(w);
    control(popover, "Run Section", TRUE);
    g_signal_emit_by_name(refreshed, "clicked");
    g_assert_true(gtk_widget_get_mapped(popover));
    for (guint i = 0; i < w->rows->len; i++)
        g_assert_false(ioc_execution_pending(w, card(w, i)));
    gtk_window_destroy(GTK_WINDOW(w));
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
        GtkWidget *button = find_text(GTK_WIDGET(dialog), label);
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
    g_autoptr(GtkWidget) before = g_object_ref(control(popover, "Fold Section", TRUE));
    gtk_text_buffer_set_text(buffer(window, 2), "No heading", -1);
    section(window, 3, 0, 8);
    g_assert_true(old != list_in(popover));
    g_signal_emit_by_name(old, "activate", 1u);
    g_signal_emit_by_name(before, "clicked");
    g_assert_false(enabled(window, "unfold-all"));
    g_assert_cmpuint(window->selected, ==, 0);
    g_autoptr(GtkListView) edited = g_object_ref(list_in(popover));
    g_autoptr(GtkWidget) detached = g_object_ref(control(popover, "Fold Section", TRUE));
    ioc_editor_reset(window, nested());
    WAIT_UNTIL(!gtk_widget_get_mapped(popover));
    section(window, 3, 2, 6);
    action(window, "win.fold-section");
    popup(window);
    g_signal_emit_by_name(edited, "activate", 1u);
    g_signal_emit_by_name(detached, "clicked");
    g_assert_true(enabled(window, "unfold-all"));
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
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_log_set_writer_func(broadway_log, NULL, NULL);
    g_autofree char *dir = g_dir_make_tmp("iocaste-outline-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *kernels = g_build_filename(dir, "kernels", NULL);
    g_autofree char *folder = g_build_filename(kernels, "ioc-outline", NULL);
    g_autofree char *spec = g_build_filename(folder, "kernel.json", NULL);
    g_assert_cmpint(g_mkdir_with_parents(folder, 0700), ==, 0);
    g_assert_true(g_file_set_contents(spec, "{\"argv\":[\"not-started\"],\"language\":\"test\","
                                          "\"display_name\":\"Outline\"}", -1, NULL));
    g_setenv("JUPYTER_PATH", dir, TRUE);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/outline/sections", sections);
    g_test_add_func("/outline/folds", folds);
    g_test_add_func("/outline/sparse-folds", sparse_folds);
    g_test_add_func("/outline/heading-selection", heading_selection);
    g_test_add_func("/outline/navigator", navigator);
    g_test_add_func("/outline/hierarchy", hierarchy);
    g_test_add_func("/outline/named-fold", named_fold);
    g_test_add_func("/outline/fold-position", fold_position);
    g_test_add_func("/outline/named-run", named_run);
    g_test_add_func("/outline/keyboard", keyboard);
    g_test_add_func("/outline/stale-target", stale_target);
    g_test_add_func("/outline/revisions", revisions);
    g_test_add_func("/outline/replaced-heading", replaced_heading);
    g_test_add_func("/outline/removal", removal);
    g_test_add_func("/outline/stale", stale);
    int result = g_test_run();
    g_remove(spec);
    g_rmdir(folder);
    g_rmdir(kernels);
    g_rmdir(dir);
    return result;
}
