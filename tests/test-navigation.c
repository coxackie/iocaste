#include "navigation.h"
#include "gui-wait.h"

#include <gtksourceview/gtksource.h>
#include <string.h>

static GtkApplication *app;

#define WAIT(condition) GUI_WAIT(condition, 10, #condition)

static IocNotebook *notebook(guint count)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 1; i < count; i++)
        g_assert_nonnull(ioc_notebook_insert(book, i, "code"));
    return book;
}

static void append(IocNotebook *book, const char *kind, const char *source)
{
    IocCell *cell = ioc_notebook_insert(book, ioc_notebook_count(book), kind);
    g_assert_true(ioc_cell_set_source(cell, source, -1, NULL));
}

static IocWindow *open_book(IocNotebook *book)
{
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(gtk_widget_get_mapped(GTK_WIDGET(w)));
    return w;
}

static GtkTextBuffer *buffer(IocWindow *w, guint i)
{
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, i)));
}

static void action(IocWindow *w, const char *name)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), name, NULL));
}

static GtkWidget *lookup(GtkWidget *root, const char *name)
{
    if (g_str_equal(gtk_widget_get_name(root), name) || gtk_widget_has_css_class(root, name) ||
        (GTK_IS_BUTTON(root) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name)))
        return root;
    for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found = lookup(w, name);
        if (found)
            return found;
    }
    return NULL;
}

static void focused(IocWindow *w, guint index)
{
    g_assert_cmpuint(w->selected, ==, index);
    g_assert_cmpuint(w->anchor, ==, index);
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, index)));
}

static void press(IocWindow *w, guint key, GdkModifierType modifiers)
{
    GtkWidget *view = gtk_window_get_focus(GTK_WINDOW(w));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(view);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(controllers, i);
        if (!g_strcmp0(gtk_event_controller_get_name(controller), "iocaste-editor")) {
            gboolean handled = FALSE;
            g_signal_emit_by_name(controller, "key-pressed", key, 0u, modifiers, &handled);
            g_assert_true(handled);
            return;
        }
    }
    g_error("No editor key controller on the focused widget");
}

static gboolean visible(IocWindow *w, GtkWidget *target)
{
    graphene_rect_t r;
    return gtk_widget_get_mapped(target) && gtk_widget_compute_bounds(target, w->scroll, &r) &&
           r.size.height > 0 && r.origin.y >= 0 && r.origin.y + r.size.height <= gtk_widget_get_height(w->scroll);
}

static void jump(void)
{
    IocWindow *w = open_book(notebook(256));
    guint64 revision = ioc_notebook_revision(w->book);
    ioc_editor_jump(w, 255);
    g_assert_cmpuint(w->rows->len, ==, 1);
    focused(w, 0);
    WAIT(w->rows->len > 1);
    g_assert_cmpuint(w->rows->len, <=, 9);
    focused(w, 0);
    ioc_editor_jump(w, 124);
    WAIT(w->selected == 124);
    focused(w, 124);
    g_assert_cmpuint(w->rows->len, <, 256);
    WAIT(!w->build_source);
    focused(w, 124);
    ioc_editor_jump(w, G_MAXUINT);
    focused(w, 124);
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    ioc_editor_reset(w, notebook(128));
    ioc_editor_jump(w, 127);
    ioc_editor_select_range(w, 96, 95);
    g_assert_cmpuint(w->anchor, ==, 96);
    g_assert_cmpuint(w->selected, ==, 95);
    WAIT(!w->build_source);
    g_assert_cmpuint(w->selected, ==, 95);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void go_add(void)
{
    IocWindow *w = open_book(notebook(128));
    guint64 revision = ioc_notebook_revision(w->book);
    /* Keep the destination unbuilt while the dialog takes focus. */
    ioc_editor_stop(w);
    ioc_editor_select_range(w, 1, 2);
    g_autoptr(GtkBitset) expected = gtk_bitset_new_range(1, 2);
    action(w, "win.go-cell");
    AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(w);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_application_window_get_visible_dialog(window));
    g_assert_nonnull(alert);
    GtkWidget *field = adw_alert_dialog_get_extra_child(alert);
    WAIT(gtk_widget_get_mapped(field) && gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), field));
    g_assert_cmpstr(adw_alert_dialog_get_default_response(alert), ==, "go");
    g_assert_false(adw_alert_dialog_get_response_enabled(alert, "add"));
    gtk_editable_set_text(GTK_EDITABLE(field), "1");
    g_assert_true(adw_alert_dialog_get_response_enabled(alert, "add"));
    const char *invalid[] = { "0", "129", "2.5", "" };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        gtk_editable_set_text(GTK_EDITABLE(field), invalid[i]);
        g_assert_false(adw_alert_dialog_get_response_enabled(alert, "go"));
        g_assert_false(adw_alert_dialog_get_response_enabled(alert, "add"));
        g_assert_false(adw_alert_dialog_get_response_enabled(alert, "range"));
    }
    gtk_editable_set_text(GTK_EDITABLE(field), "96");
    g_assert_true(adw_alert_dialog_get_response_enabled(alert, "go"));
    g_assert_true(adw_alert_dialog_get_response_enabled(alert, "add"));
    GtkWidget *add = lookup(GTK_WIDGET(alert), adw_alert_dialog_get_response_label(alert, "add"));
    g_assert_true(GTK_IS_BUTTON(add) && gtk_widget_is_sensitive(add));

    g_signal_emit_by_name(add, "clicked");
    g_assert_cmpuint(w->rows->len, ==, 3);
    WAIT(w->rows->len > 3);
    g_assert_cmpuint(w->rows->len, <, 96);
    g_assert_true(gtk_bitset_equals(w->selection, expected));
    WAIT(w->selected == 95);
    g_assert_null(adw_application_window_get_visible_dialog(window));
    g_assert_cmpuint(w->rows->len, <, 128);
    focused(w, 95);
    gtk_bitset_add(expected, 95);
    g_assert_true(gtk_bitset_equals(w->selection, expected));
    g_assert_cmpstr(gtk_label_get_text(w->position), ==, "3 of 128 selected");

    WAIT(!w->build_source);
    g_assert_true(gtk_widget_child_focus(w->toolbar, GTK_DIR_TAB_FORWARD));
    ioc_editor_refocus(w);
    focused(w, 95);
    g_assert_true(gtk_bitset_equals(w->selection, expected));
    press(w, GDK_KEY_Escape, 0);
    focused(w, 95);
    gtk_bitset_remove_range(expected, 1, 2);
    g_assert_true(gtk_bitset_equals(w->selection, expected));
    g_assert_cmpstr(gtk_label_get_text(w->position), ==, "Cell 96 of 128");
    press(w, GDK_KEY_Up, GDK_ALT_MASK);
    focused(w, 94);
    g_assert_cmpstr(gtk_label_get_text(w->position), ==, "Cell 95 of 128");
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void add_range(IocWindow *w, guint number)
{
    action(w, "win.go-cell");
    AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(w);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_application_window_get_visible_dialog(window));
    GtkWidget *field = adw_alert_dialog_get_extra_child(alert);
    WAIT(gtk_widget_get_mapped(field));
    g_autofree char *text = g_strdup_printf("%u", number);
    gtk_editable_set_text(GTK_EDITABLE(field), text);
    g_autofree char *label = g_strdup_printf("Add Cells %u _to %u", w->anchor + 1, number);
    g_assert_cmpstr(adw_alert_dialog_get_response_label(alert, "range"), ==, label);
    GtkWidget *button = lookup(GTK_WIDGET(alert), label);
    g_assert_true(GTK_IS_BUTTON(button) && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    WAIT(!adw_application_window_get_visible_dialog(window));
}

static void go_range(void)
{
    IocWindow *w = open_book(notebook(128));
    ioc_editor_stop(w);
    guint64 revision = ioc_notebook_revision(w->book);
    g_autoptr(GtkBitset) members = gtk_bitset_new_empty();
    gtk_bitset_add(members, 1);
    gtk_bitset_add(members, 3);
    ioc_editor_select_set(w, members, 3, 3);
    add_range(w, 5);  /* Nearby but not built yet. */
    gtk_bitset_add(members, 4);
    g_assert_true(gtk_bitset_equals(w->selection, members));
    g_assert_cmpuint(w->anchor, ==, 3);
    g_assert_cmpuint(w->selected, ==, 4);
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 4)));
    add_range(w, 96);
    g_assert_cmpuint(w->rows->len, <, 96);
    g_assert_true(gtk_bitset_equals(w->selection, members));
    WAIT(w->selected == 95);
    gtk_bitset_add_range_closed(members, 3, 95);
    g_assert_true(gtk_bitset_equals(w->selection, members));
    WAIT(!w->build_source);
    add_range(w, 2);  /* Both endpoints are members, but the gap is not. */
    gtk_bitset_add(members, 2);
    g_assert_true(gtk_bitset_equals(w->selection, members));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_cmpuint(w->anchor, ==, 3);
    press(w, GDK_KEY_Down, GDK_ALT_MASK | GDK_SHIFT_MASK);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 2);
    g_assert_cmpuint(w->selected, ==, 2);
    press(w, GDK_KEY_Down, GDK_ALT_MASK | GDK_SHIFT_MASK);
    focused(w, 3);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void go_remove(void)
{
    IocWindow *w = open_book(notebook(8));
    WAIT(!w->build_source);
    guint64 revision = ioc_notebook_revision(w->book);
    g_autoptr(GtkBitset) members = gtk_bitset_new_range(1, 3);
    gtk_bitset_add(members, 6);
    ioc_editor_select_set(w, members, 1, 3);
    const guint remove[] = {2, 3, 1, 6}, active[] = {3, 6, 6, 6}, anchor[] = {1, 1, 6, 6};
    for (guint i = 0; i < G_N_ELEMENTS(remove); i++) {
        gboolean last = gtk_bitset_get_size(members) == 1;
        g_assert_cmpstr(gtk_actionable_get_action_name(GTK_ACTIONABLE(w->run_button)), ==,
                        last ? "win.run" : "win.run-selected");
        g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(w->run_button)), ==, last ? "Run" : "Run Selected");
        action(w, "win.go-cell");
        AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(w);
        AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_application_window_get_visible_dialog(window));
        GtkWidget *field = adw_alert_dialog_get_extra_child(alert);
        WAIT(gtk_widget_get_mapped(field));
        g_autofree char *number = g_strdup_printf("%u", remove[i] + 1);
        gtk_editable_set_text(GTK_EDITABLE(field), number);
        g_assert_cmpstr(adw_alert_dialog_get_response_label(alert, "add"), ==, "_Remove from Selection");
        g_assert_cmpint(adw_alert_dialog_get_response_enabled(alert, "add"), ==, !last);
        if (last)
            g_assert_false(adw_alert_dialog_get_response_enabled(alert, "range"));
        GtkWidget *button = lookup(GTK_WIDGET(alert), last ? "_Cancel" : "_Remove from Selection");
        g_assert_nonnull(button);
        g_signal_emit_by_name(button, "clicked");
        WAIT(!adw_application_window_get_visible_dialog(window));
        if (!last)
            gtk_bitset_remove(members, remove[i]);
        g_assert_true(gtk_bitset_equals(w->selection, members));
        g_assert_cmpuint(w->anchor, ==, anchor[i]);
        g_assert_cmpuint(w->selected, ==, active[i]);
        WAIT(gtk_widget_is_focus(ioc_editor_input(w, active[i])));
    }
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void preview_selection(void)
{
    IocNotebook *book = notebook(1);
    append(book, "markdown", "# Notes");
    append(book, "raw", "ignored");
    append(book, "code", "42");
    IocWindow *w = open_book(book);
    WAIT(!w->build_source);
    guint64 revision = ioc_notebook_revision(book);
    g_autoptr(GtkBitset) members = gtk_bitset_new_empty();
    gtk_bitset_add(members, 1);
    gtk_bitset_add(members, 3);
    ioc_editor_select_set(w, members, 3, 1);
    GtkWidget *preview = gtk_window_get_focus(GTK_WINDOW(w));
    press(w, GDK_KEY_Return, 0);
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 1)));
    /* Without a kernel the group binding must not preview or insert text. */
    press(w, GDK_KEY_Return, GDK_CONTROL_MASK | GDK_SHIFT_MASK);
    press(w, GDK_KEY_KP_Enter, GDK_CONTROL_MASK | GDK_SHIFT_MASK);
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 1)));
    press(w, GDK_KEY_Return, GDK_CONTROL_MASK);
    g_assert_true(gtk_widget_is_focus(preview));
    g_assert_true(gtk_bitset_equals(w->selection, members));
    g_assert_cmpuint(w->anchor, ==, 3);
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    press(w, GDK_KEY_Return, GDK_SHIFT_MASK);
    focused(w, 2);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void cancel(void)
{
    IocWindow *w = open_book(notebook(96));
    ioc_editor_jump(w, 95);
    ioc_editor_jump(w, 1);
    focused(w, 1);
    ioc_editor_jump(w, 94);
    gtk_text_buffer_insert_at_cursor(buffer(w, 1), "edited", -1);
    WAIT(!w->build_source);
    focused(w, 1);
    g_assert_true(gtk_text_buffer_get_can_undo(buffer(w, 1)));

    ioc_editor_reset(w, notebook(12));
    ioc_editor_jump(w, 11);
    WAIT(w->rows->len > 1);
    g_assert_true(ioc_notebook_remove(w->book, 11));
    WAIT(!w->build_source);
    focused(w, 0);
    g_assert_cmpuint(w->rows->len, ==, 11);

    ioc_editor_reset(w, notebook(96));
    ioc_editor_jump(w, 95);
    /* Replace a not-yet-built target without a window update. */
    g_assert_true(ioc_notebook_remove(w->book, 95));
    append(w->book, "code", "different cell");
    WAIT(!w->build_source);
    focused(w, 0);

    ioc_editor_reset(w, notebook(96));
    ioc_editor_jump(w, 95);
    ioc_editor_reset(w, notebook(96));
    WAIT(!w->build_source);
    focused(w, 0);
    ioc_editor_reset(w, notebook(96));
    ioc_editor_jump(w, 95);
    ioc_editor_stop(w);
    g_assert_cmpuint(w->build_source, ==, 0);
    ioc_editor_jump(w, 90);
    WAIT(w->rows->len > 1);
    g_assert_cmpuint(w->selected, ==, 0);
    g_object_add_weak_pointer(G_OBJECT(w), (gpointer *)&w);
    gtk_window_destroy(GTK_WINDOW(w));
    WAIT(w == NULL);
}

static void outline(void)
{
    IocNotebook *book = notebook(1);
    append(book, "markdown", "# Parent");
    for (guint i = 2; i < 180; i++)
        append(book, "code", "value");
    append(book, "markdown", "## Destination");
    IocWindow *w = open_book(book);
    ioc_editor_focus(w, 1);
    action(w, "win.fold-section");
    /* Like test-workflow, keep criticals fatal but allow viewerless Broadway's
     * duplicate frame timing warning when the popover and main surface draw. */
    GLogLevelFlags fatal = 0;
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        fatal = g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    action(w, "win.outline");
    GtkWidget *entry = gtk_widget_get_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), GTK_TYPE_SEARCH_ENTRY);
    g_assert_nonnull(entry);
    gtk_editable_set_text(GTK_EDITABLE(entry), "Destination");
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpuint(w->rows->len, <, 180);
    g_assert_cmpuint(w->selected, ==, 1);
    WAIT(w->selected == 180);
    GtkWidget *parent = g_ptr_array_index(w->rows, 1);
    g_assert_null(g_object_get_data(G_OBJECT(parent), "outline-expand"));
    GtkWidget *card = g_ptr_array_index(w->rows, 180);
    g_assert_true(gtk_widget_is_visible(card));
    g_assert_true(gtk_widget_is_focus(g_object_get_data(G_OBJECT(card), "markdown-preview")));
    gtk_window_destroy(GTK_WINDOW(w));
    if (fatal)
        g_log_set_always_fatal(fatal);
}

typedef struct {
    GtkWidget *bar, *one, *all;
    GtkEditable *query, *replacement;
    GtkLabel *count;
    GtkToggleButton *scope;
} Search;

static Search search(IocWindow *w)
{
    action(w, "win.replace");
    GtkWidget *bar = lookup(GTK_WIDGET(w), "iocaste-find");
    GtkWidget *row = gtk_widget_get_first_child(bar);
    GtkWidget *query = gtk_widget_get_first_child(row);
    GtkWidget *replacement = gtk_widget_get_first_child(gtk_widget_get_next_sibling(row));
    return (Search){bar, lookup(bar, "Replace"), lookup(bar, "Replace All"), GTK_EDITABLE(query),
                    GTK_EDITABLE(replacement), GTK_LABEL(gtk_widget_get_next_sibling(query)),
                    GTK_TOGGLE_BUTTON(lookup(bar, "Selection"))};
}

static void count(Search *s, const char *label)
{
    WAIT(g_str_equal(gtk_label_get_text(s->count), label));
}

static void find_jump(void)
{
    IocNotebook *book = notebook(100);
    append(book, "markdown", "# λ needle");
    append(book, "code", "π needle");
    IocWindow *w = open_book(book);
    ioc_editor_stop(w);
    Search s = search(w);
    gtk_editable_set_text(s.query, "needle");
    gtk_editable_set_position(s.query, 2);
    count(&s, "2 matches");
    action(w, "win.find-next");
    g_assert_cmpuint(w->rows->len, ==, 1);
    g_assert_false(gtk_widget_is_sensitive(s.one));
    g_assert_false(gtk_widget_is_sensitive(s.all));
    action(w, "win.find-next");
    count(&s, "2 / 2");
    g_assert_cmpuint(w->selected, ==, 101);
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), GTK_WIDGET(s.query)));
    g_assert_cmpint(gtk_editable_get_position(s.query), ==, 2);
    GtkTextIter a, b;
    g_assert_true(gtk_text_buffer_get_selection_bounds(buffer(w, 101), &a, &b));
    g_assert_cmpint(gtk_text_iter_get_offset(&a), ==, 2);
    g_assert_cmpint(gtk_text_iter_get_offset(&b), ==, 8);
    g_assert_true(gtk_widget_is_sensitive(s.one));
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(w, 100)));
    action(w, "win.find-previous");
    count(&s, "1 / 2");
    g_assert_true(gtk_widget_is_visible(ioc_editor_input(w, 100)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void find_history(void)
{
    IocNotebook *book = notebook(1);
    for (guint i = 1; i <= 35; i++)
        append(book, "code", "needle");
    append(book, "code", "origin");
    IocWindow *w = open_book(book);
    WAIT(!w->build_source);
    ioc_editor_jump(w, 36);
    Search s = search(w);
    gtk_editable_set_text(s.query, "needle");
    count(&s, "35 matches");
    for (guint i = 1; i <= 35; i++) {
        action(w, "win.find-next");
        g_assert_cmpuint(w->selected, ==, i);
        g_assert_cmpuint(w->back.length, <=, 32);
    }
    for (guint i = 34; i >= 4; i--) {
        action(w, "win.go-back");
        focused(w, i);
    }
    action(w, "win.go-back");
    focused(w, 36);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "go-back"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void back_identity(void)
{
    IocWindow *w = open_book(notebook(8));
    WAIT(!w->build_source);
    ioc_editor_jump(w, 2);
    ioc_editor_jump(w, 4);
    ioc_editor_jump(w, 7);
    GtkWidget *moved = ioc_editor_input(w, 4);
    g_assert_true(ioc_notebook_move(w->book, 4, 5));
    ioc_editor_reorder(w, 4, 5);
    ioc_editor_focus(w, 7);
    action(w, "win.go-back");
    focused(w, 5);
    g_assert_true(ioc_editor_input(w, 5) == moved);
    g_assert_true(ioc_notebook_remove(w->book, 2));
    g_assert_nonnull(ioc_notebook_insert(w->book, 2, "code"));
    ioc_editor_splice(w, 2, 1, 1, FALSE);
    ioc_editor_focus(w, 5);
    action(w, "win.go-back");
    focused(w, 0);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "go-back"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void find_output(void)
{
    IocNotebook *book = notebook(120);
    IocCell *last = ioc_notebook_cell(book, 119);
    const char output[] = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"setup\"},"
                          "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{\"text/plain\":\"saved result\"}}]";
    g_assert_true(ioc_cell_set_execution(last, NULL, output, NULL));
    guint64 revision = ioc_notebook_revision(book);
    IocWindow *w = open_book(book);
    ioc_editor_stop(w);
    action(w, "win.reading");
    action(w, "win.find");
    GtkWidget *bar = lookup(GTK_WIDGET(w), "iocaste-find");
    GtkWidget *query = gtk_widget_get_first_child(gtk_widget_get_first_child(bar));
    GtkLabel *context = GTK_LABEL(gtk_widget_get_last_child(bar));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lookup(bar, "Outputs")), TRUE);
    gtk_editable_set_text(GTK_EDITABLE(query), "result");
    action(w, "win.find-next");
    WAIT(w->selected == 119);
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), query));
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(context)));
    g_assert_nonnull(strstr(gtk_label_get_text(context), "Cell 120 · Output block 2"));
    g_assert_nonnull(strstr(gtk_label_get_text(context), "saved result"));
    g_assert_false(gtk_widget_is_visible(ioc_editor_input(w, 119)));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void find_cancel(void)
{
    IocNotebook *book = notebook(128);
    append(book, "code", "target");
    IocWindow *w = open_book(book);
    ioc_editor_stop(w);
    Search s = search(w);
    gtk_editable_set_text(s.query, "target");
    count(&s, "1 match");
    action(w, "win.find-next");
    ioc_editor_jump(w, 72);
    WAIT(!w->build_source);
    focused(w, 72);
    g_assert_false(gtk_text_buffer_get_has_selection(buffer(w, 128)));
    g_assert_false(gtk_widget_is_sensitive(s.one));
    ioc_editor_reset(w, notebook(128));
    ioc_editor_stop(w);
    gtk_text_buffer_set_text(buffer(w, 0), "new", -1);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(w->book, 127), "target", -1, NULL));
    action(w, "win.find");
    gtk_editable_set_text(s.query, "target");
    count(&s, "1 match");
    action(w, "win.find-previous");
    gtk_editable_set_text(s.query, "new");
    WAIT(!w->build_source);
    count(&s, "1 match");
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_false(gtk_text_buffer_get_has_selection(buffer(w, 127)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void scoped(void)
{
    const char json[] = "{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"hit\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"hit hit\",\"execution_count\":1,\"outputs\":["
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"hit\"}]},"
        "{\"cell_type\":\"raw\",\"metadata\":{\"editable\":false},\"source\":\"hit\"},"
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# hit\"},"
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"hit\"}]}";
    IocWindow *w = open_book(ioc_notebook_parse(json, strlen(json), NULL));
    ioc_editor_select_range(w, 3, 1);
    Search s = search(w);
    gtk_toggle_button_set_active(s.scope, TRUE);
    gtk_editable_set_text(s.query, "hit");
    gtk_editable_set_text(s.replacement, "done");
    count(&s, "4 matches");
    action(w, "win.find-previous");
    count(&s, "4 / 4");
    g_assert_cmpuint(w->selected, ==, 3);
    g_assert_cmpuint(w->anchor, ==, 3);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lookup(s.bar, "Outputs")), TRUE);
    count(&s, "5 matches");
    action(w, "win.find-next");
    g_signal_emit_by_name(s.one, "clicked");
    count(&s, "1 / 4");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 1))->str, ==, "done hit");
    ioc_editor_focus(w, 4);
    g_signal_emit_by_name(s.all, "clicked");
    count(&s, "2 matches");
    const char *expected[] = {"hit", "done done", "hit", "# done", "hit"};
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++)
        g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, i))->str, ==, expected[i]);
    g_assert_false(gtk_widget_is_sensitive(s.all));
    gtk_text_buffer_undo(buffer(w, 1));
    count(&s, "3 matches");
    g_signal_emit_by_name(s.all, "clicked");
    action(w, "win.move-up");
    count(&s, "Selection changed");
    g_assert_true(gtk_toggle_button_get_active(s.scope));
    g_assert_false(gtk_widget_is_sensitive(s.all));
    g_signal_emit_by_name(s.all, "clicked");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 1))->str, ==, "done hit");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 3))->str, ==, "hit");
    gtk_toggle_button_set_active(s.scope, FALSE);
    count(&s, "5 matches");
    gtk_toggle_button_set_active(s.scope, TRUE);
    count(&s, "1 match");
    ioc_editor_reset(w, ioc_notebook_new());
    g_assert_false(gtk_toggle_button_get_active(s.scope));
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean numbered(IocWindow *w, guint i)
{
    return gtk_source_view_get_show_line_numbers(GTK_SOURCE_VIEW(ioc_editor_input(w, i)));
}

static void line_numbers(void)
{
    IocWindow *other = open_book(ioc_notebook_new());
    IocNotebook *book = notebook(24);
    append(book, "markdown", "# Title");
    append(book, "raw", "raw");
    IocWindow *w = open_book(book);
    gtk_text_buffer_insert_at_cursor(buffer(w, 0), "line 1\nline 2", -1);
    guint64 revision = ioc_notebook_revision(book);
    g_assert_false(numbered(w, 0));
    ioc_editor_line_numbers(w, TRUE);
    g_assert_cmpuint(w->rows->len, ==, 1);
    WAIT(!w->build_source);
    g_assert_true(numbered(w, 0));
    g_assert_true(numbered(w, 23));
    g_assert_false(numbered(w, 24));
    g_assert_false(numbered(w, 25));
    g_assert_false(numbered(other, 0));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_true(gtk_text_buffer_get_can_undo(buffer(w, 0)));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.insert", "s", "code"));
    g_assert_true(numbered(w, 1));
    ioc_editor_reset(w, ioc_notebook_new());
    g_assert_true(numbered(w, 0));
    ioc_editor_line_numbers(w, FALSE);
    g_assert_false(numbered(w, 0));
    g_assert_false(ioc_notebook_is_dirty(w->book));
    gtk_window_destroy(GTK_WINDOW(other));
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean frame(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget;
    (void)clock;
    guint *left = data;
    return --*left > 0;
}

static void settle(IocWindow *w)
{
    guint left = 4;
    gtk_widget_add_tick_callback(w->scroll, frame, &left, NULL);
    WAIT(!left && !w->scroll_tick);
}


static void resize_toolbar(IocWindow *w, int width)
{
    gtk_window_set_default_size(GTK_WINDOW(w), width, 600);
    WAIT(gtk_widget_get_width(GTK_WIDGET(w)) == width);
    settle(w);
    g_assert_cmpint(gtk_widget_get_width(GTK_WIDGET(w)), ==, width);
}

static void toolbar(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs compositor-driven window resizing");
        return;
    }
    const char *id = "a-long-saved-kernel-identifier";
    IocNotebook *book = notebook(2);
    append(book, "markdown", "# Heading");
    append(book, "code", "42");
    g_assert_true(ioc_notebook_set_kernel(book, id, "Not installed", "example", NULL));
    IocWindow *w = open_book(book);
    WAIT(!w->build_source);
    settle(w);
    GtkWidget *selector = gtk_menu_button_get_child(GTK_MENU_BUTTON(w->kernel_button));
    GtkWidget *kernel = gtk_widget_get_last_child(selector);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(kernel)), ==, id);
    g_assert_cmpint(gtk_label_get_ellipsize(GTK_LABEL(kernel)), ==, PANGO_ELLIPSIZE_MIDDLE);
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(w->kernel_button), id));
    const int widths[] = { 486, 560, 640, 720, 721, 920 };
    const guint ranges[][2] = { {0, 0}, {2, 2}, {2, 0}, {0, 2} };
    GtkSettings *settings = gtk_settings_get_default();
    g_autofree char *font = NULL;
    g_object_get(settings, "gtk-font-name", &font, NULL);
    for (int large = 0; large <= 1; large++) {
        if (large)
            g_object_set(settings, "gtk-font-name", "Adwaita Sans 14", NULL);
        for (guint i = 0; i < G_N_ELEMENTS(ranges); i++) {
            ioc_editor_select_range(w, ranges[i][0], ranges[i][1]);
            GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
            g_assert_nonnull(focus);
            int previous = 0;
            for (guint j = 0; j < G_N_ELEMENTS(widths); j++) {
                resize_toolbar(w, widths[j]);
                g_assert_true(gtk_window_get_focus(GTK_WINDOW(w)) == focus);
                g_assert_false(pango_layout_is_ellipsized(gtk_label_get_layout(w->position)));
                int width = gtk_widget_get_width(kernel), natural;
                gtk_widget_measure(kernel, GTK_ORIENTATION_HORIZONTAL, -1, NULL, &natural, NULL, NULL);
                g_assert_cmpint(width, >=, natural / 2);
                g_assert_cmpint(width, >=, previous);
                previous = width;
            }
        }
    }
    press(w, GDK_KEY_Return, 0);
    resize_toolbar(w, widths[0]);
    g_assert_nonnull(lookup(w->toolbar, "Preview"));
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 2)));
    w->busy = TRUE;
    ioc_window_update(w);
    settle(w);
    g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(w->spinner)));
    g_assert_cmpint(gtk_widget_get_width(GTK_WIDGET(w)), ==, widths[0]);
    w->busy = FALSE;
    ioc_window_update(w);
    g_object_set(settings, "gtk-font-name", font, NULL);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void scroll(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock");
        return;
    }
    IocWindow *w = open_book(notebook(200));
    ioc_editor_jump(w, 199);
    WAIT(w->selected == 199 && !w->scroll_tick);
    focused(w, 199);
    g_assert_true(visible(w, ioc_editor_input(w, 199)));
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    gtk_adjustment_set_value(adj, 0);
    WAIT(!visible(w, ioc_editor_input(w, 199)));
    ioc_editor_jump(w, 199);
    WAIT(!w->scroll_tick);
    g_assert_true(visible(w, ioc_editor_input(w, 199)));
    IocNotebook *book = notebook(125);
    g_autofree char *lines = g_strnfill(150, '\n');
    g_autofree char *source = g_strconcat(lines, "λ target", NULL);
    append(book, "code", source);
    ioc_editor_reset(w, book);
    ioc_editor_stop(w);
    for (int i = 0; i < 5; i++)
        action(w, "win.zoom-in");
    Search s = search(w);
    gtk_editable_set_text(s.query, "target");
    action(w, "win.find-next");
    count(&s, "1 / 1");
    GtkWidget *view = ioc_editor_input(w, 125);
    WAIT(gtk_widget_get_height(view) > gtk_widget_get_height(w->scroll));
    /* Measure the match and its transform in the same settled layout. */
    settle(w);
    GtkTextIter a, b;
    g_assert_true(gtk_text_buffer_get_selection_bounds(buffer(w, 125), &a, &b));
    GdkRectangle r;
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &a, &r);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &p));
    g_assert_cmpfloat(p.y, >=, 0);
    g_assert_cmpfloat(p.y + 1.5 * r.height, <=, gtk_widget_get_height(w->scroll) - 11);
    gtk_window_destroy(GTK_WINDOW(w));
}

static double top(IocWindow *w, GtkWidget *widget)
{
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(widget, w->scroll, &bounds));
    return bounds.origin.y;
}

static void go_to(IocWindow *w, guint index)
{
    action(w, "win.go-cell");
    AdwApplicationWindow *window = ADW_APPLICATION_WINDOW(w);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_application_window_get_visible_dialog(window));
    GtkWidget *field = adw_alert_dialog_get_extra_child(alert);
    WAIT(gtk_widget_get_mapped(field));
    g_autofree char *number = g_strdup_printf("%u", index + 1);
    gtk_editable_set_text(GTK_EDITABLE(field), number);
    g_signal_emit_by_name(gtk_editable_get_delegate(GTK_EDITABLE(field)), "activate");
    WAIT(!adw_application_window_get_visible_dialog(window) && w->selected == index);
    settle(w);
}

static void back_scroll(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock");
        return;
    }
    IocNotebook *book = notebook(1);
    append(book, "markdown", "# Parent");
    for (int i = 2; i < 48; i++)
        append(book, "code", i == 42 ? "needle" : "body");
    IocWindow *w = open_book(book);
    WAIT(!w->build_source);
    action(w, "win.reading");
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 0, 3);
    settle(w);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    GtkWidget *origin = g_ptr_array_index(w->rows, 32);
    gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + top(w, origin) - 5);
    settle(w);
    g_assert_true(gtk_widget_child_focus(w->toolbar, GTK_DIR_TAB_FORWARD));
    ioc_editor_refocus_in_place(w);
    g_assert_cmpuint(w->scroll_tick, ==, 0);
    settle(w);
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 3)));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->anchor, ==, 0);
    g_assert_cmpfloat_with_epsilon(top(w, origin), 5, 1);

    go_to(w, 1);
    action(w, "win.fold-section");
    settle(w);
    g_assert_false(gtk_widget_get_visible(origin));
    action(w, "win.go-back");
    settle(w);
    focused(w, 32);
    g_assert_true(gtk_widget_get_visible(origin));
    g_assert_cmpfloat_with_epsilon(top(w, origin), 5, 1);

    gtk_adjustment_set_value(adj, 0);
    settle(w);
    action(w, "win.find");
    GtkWidget *bar = lookup(GTK_WIDGET(w), "iocaste-find");
    GtkWidget *row = gtk_widget_get_first_child(bar);
    gtk_editable_set_text(GTK_EDITABLE(gtk_widget_get_first_child(row)), "needle");
    action(w, "win.find-next");
    WAIT(w->selected == 42);
    settle(w);
    g_assert_true(visible(w, ioc_editor_input(w, 42)));
    g_signal_emit_by_name(gtk_widget_get_last_child(row), "clicked");
    action(w, "win.go-back");
    settle(w);
    focused(w, 0);
    g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(adj), 0, 1);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void back_tall(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock");
        return;
    }
    IocNotebook *book = notebook(10);
    g_autofree char *lines = g_strnfill(150, '\n');
    append(book, "code", lines);
    IocWindow *w = open_book(book);
    ioc_editor_jump(w, 10);
    WAIT(w->selected == 10 && !w->scroll_tick);
    action(w, "win.zoom-in");
    settle(w);
    GtkWidget *view = ioc_editor_input(w, 10);
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_offset(buffer(w, 10), &iter, 120);
    gtk_text_buffer_place_cursor(buffer(w, 10), &iter);
    GdkRectangle r;
    gtk_text_view_get_cursor_locations(GTK_TEXT_VIEW(view), NULL, &r, NULL);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &p));
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + p.y - 220);
    settle(w);
    go_to(w, 1);
    action(w, "win.go-back");
    settle(w);
    focused(w, 10);
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &p));
    g_assert_cmpfloat_with_epsilon(p.y, 220, 1);

    /* A return within one cell must follow the view, not a now-distant caret. */
    gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) - 900);
    settle(w);
    double before = top(w, view);
    ioc_editor_jump(w, 10);
    settle(w);
    g_assert_cmpfloat(top(w, view), >=, 0);
    action(w, "win.go-back");
    settle(w);
    focused(w, 10);
    g_assert_cmpfloat_with_epsilon(top(w, view), before, 1);
    action(w, "win.go-back");
    focused(w, 0);
    ioc_editor_jump(w, 2);
    settle(w);
    focused(w, 2);
    g_assert_true(visible(w, ioc_editor_input(w, 2)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void edit_scroll(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock");
        return;
    }
    IocNotebook *book = notebook(25);
    guint64 count = 25;
    IocCell *last = ioc_notebook_cell(book, 24);
    g_assert_true(ioc_cell_set_execution(last, &count,
        "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"4\\n\"}]", NULL));
    IocWindow *w = open_book(book);
    ioc_editor_jump(w, 24);
    WAIT(w->selected == 24 && !w->scroll_tick);
    GtkWidget *view = ioc_editor_input(w, 24);
    GtkTextBuffer *text = buffer(w, 24);
    g_assert_true(visible(w, view));
    graphene_rect_t before, after;
    g_assert_true(gtk_widget_compute_bounds(view, w->scroll, &before));
    gtk_text_buffer_insert_at_cursor(text, "x", -1);
    settle(w);
    g_assert_true(visible(w, view));
    g_assert_true(gtk_widget_compute_bounds(view, w->scroll, &after));
    g_assert_cmpfloat_with_epsilon(after.origin.y, before.origin.y, 1);

    /* Deferred outputs can grow in separate batches, after both the jump
     * and the edit have stopped requesting frames. */
    gtk_text_buffer_insert_at_cursor(text, "y", -1);
    settle(w);
    GtkWidget *above = ioc_editor_input(w, 3);
    for (int height = 1500; height <= 3000; height += 1500) {
        gtk_widget_set_size_request(above, -1, height);
        settle(w);
        g_assert_true(visible(w, view));
    }
    gtk_text_buffer_undo(text);
    settle(w);
    g_assert_true(visible(w, view));
    g_assert_true(gtk_widget_compute_bounds(view, w->scroll, &after));
    g_assert_cmpfloat_with_epsilon(after.origin.y, before.origin.y, 1);

    g_autofree char *wrapped = g_strnfill(6000, 'w');
    gtk_text_buffer_insert_at_cursor(text, "\n", -1);
    gtk_text_buffer_insert_at_cursor(text, wrapped, -1);
    settle(w);
    g_assert_cmpint(gtk_widget_get_height(view), >, gtk_widget_get_height(w->scroll));
    GdkRectangle r;
    gtk_text_view_get_cursor_locations(GTK_TEXT_VIEW(view), NULL, &r, NULL);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &p));
    g_assert_cmpfloat(p.y, >=, 0);
    g_assert_cmpfloat(p.y + r.height, <=, gtk_widget_get_height(w->scroll));

    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    gtk_text_buffer_insert_at_cursor(text, "z", -1);
    gtk_adjustment_set_value(adj, 0);
    settle(w);
    gtk_widget_set_size_request(above, -1, 3500);
    settle(w);
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, 0);
    gtk_text_buffer_insert_at_cursor(text, "a", -1);
    ioc_editor_jump(w, 0);
    settle(w);
    focused(w, 0);
    g_assert_true(visible(w, ioc_editor_input(w, 0)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void scaled_edit_scroll(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Needs a compositor frame clock");
        return;
    }
    IocWindow *w = open_book(ioc_notebook_new());
    for (int i = 0; i < 5; i++)
        action(w, "win.zoom-in");
    g_assert_cmpuint(w->zoom, ==, 150);
    settle(w);
    focused(w, 0);
    g_autofree char *lines = g_strnfill(150, '\n');
    gtk_text_buffer_insert_at_cursor(buffer(w, 0), lines, -1);
    settle(w);

    /* Check both edges through the actual transform, including the reveal margin. */
    GtkWidget *view = ioc_editor_input(w, 0);
    GdkRectangle r;
    gtk_text_view_get_cursor_locations(GTK_TEXT_VIEW(view), NULL, &r, NULL);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    graphene_point_t top, bottom;
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &top));
    g_assert_true(gtk_widget_compute_point(view, w->scroll, &GRAPHENE_POINT_INIT(r.x, r.y + r.height), &bottom));
    g_assert_cmpfloat_with_epsilon(bottom.y - top.y, 1.5 * r.height, 1);
    g_assert_cmpfloat(top.y, >=, 0);
    g_assert_cmpfloat(bottom.y, <=, gtk_widget_get_height(w->scroll) - 11);
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/navigation/jump", jump);
    g_test_add_func("/navigation/go-add", go_add);
    g_test_add_func("/navigation/go-range", go_range);
    g_test_add_func("/navigation/preview-selection", preview_selection);
    g_test_add_func("/navigation/go-remove", go_remove);
    g_test_add_func("/navigation/cancel", cancel);
    g_test_add_func("/navigation/outline", outline);
    g_test_add_func("/navigation/find-jump", find_jump);
    g_test_add_func("/navigation/find-history", find_history);
    g_test_add_func("/navigation/back-identity", back_identity);
    g_test_add_func("/navigation/back-scroll", back_scroll);
    g_test_add_func("/navigation/back-tall", back_tall);
    g_test_add_func("/navigation/find-output", find_output);
    g_test_add_func("/navigation/find-cancel", find_cancel);
    g_test_add_func("/navigation/scope", scoped);
    g_test_add_func("/navigation/line-numbers", line_numbers);
    g_test_add_func("/navigation/toolbar", toolbar);
    g_test_add_func("/navigation/scroll", scroll);
    g_test_add_func("/navigation/edit-scroll", edit_scroll);
    g_test_add_func("/navigation/scaled-edit-scroll", scaled_edit_scroll);
    return g_test_run();
}
