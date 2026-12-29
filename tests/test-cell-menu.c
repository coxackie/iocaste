/* Offline: python3 -B tests/broadway.py build/test-cell-menu */
#include "cell-menu.h"

#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static const char sample[] =
    "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
    "{\"id\":\"a\",\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Notes\"},"
    "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"first()\",\"outputs\":[],\"execution_count\":null},"
    "{\"id\":\"c\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"second()\",\"execution_count\":7,"
    "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"saved\"}]},"
    "{\"id\":\"d\",\"cell_type\":\"raw\",\"metadata\":{\"deletable\":false},\"source\":\"end\"}]}";

static GtkWidget *card(IocWindow *w, guint i)
{
    return g_ptr_array_index(w->rows, i);
}

static IocWindow *open_book(void)
{
    IocNotebook *book = ioc_notebook_parse(sample, strlen(sample), NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT_UNTIL(!w->build_source && gtk_widget_get_width(card(w, 3)));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    return w;
}

static gboolean has(GMenuModel *model, const char *action)
{
    for (int i = 0; i < g_menu_model_get_n_items(model); i++) {
        g_autofree char *name = NULL;
        if (g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_ACTION, "s", &name)) {
            g_autoptr(GVariant) value = g_menu_model_get_item_attribute_value(model, i, G_MENU_ATTRIBUTE_TARGET, NULL);
            g_autofree char *detailed = g_action_print_detailed_name(name, value);
            if (g_str_equal(detailed, action))
                return TRUE;
        }
        g_autoptr(GMenuLinkIter) links = g_menu_model_iterate_item_links(model, i);
        while (g_menu_link_iter_next(links)) {
            g_autoptr(GMenuModel) child = g_menu_link_iter_get_value(links);
            if (has(child, action))
                return TRUE;
        }
    }
    return FALSE;
}

static GtkWidget *popup(GtkWidget *parent)
{
    for (GtkWidget *c = gtk_widget_get_first_child(parent); c; c = gtk_widget_get_next_sibling(c)) {
        if (GTK_IS_POPOVER_MENU(c) && gtk_widget_get_mapped(c))
            return c;
    }
    return NULL;
}

static GMenuModel *menu(GtkWidget *row)
{
    GtkWidget *p = popup(row);
    g_assert_nonnull(p);
    GtkWidget *focus = gtk_root_get_focus(gtk_widget_get_root(p));
    g_assert_true(gtk_widget_is_ancestor(focus, p));
    return gtk_popover_menu_get_menu_model(GTK_POPOVER_MENU(p));
}

static void dismiss(GtkWidget *row)
{
    g_autoptr(GtkWidget) p = g_object_ref(popup(row));
    gtk_popover_popdown(GTK_POPOVER(p));
    WAIT_UNTIL(!gtk_widget_get_parent(p));
}

static void press(GtkWidget *row, GtkWidget *target, double x, double y)
{
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(target, row, &GRAPHENE_POINT_INIT(x, y), &p));
    g_assert_true(gtk_widget_pick(row, p.x, p.y, GTK_PICK_INSENSITIVE) == target);
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(row);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_CLICK(c) && gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(c)) == GDK_BUTTON_SECONDARY) {
            g_assert_cmpint(gtk_event_controller_get_propagation_phase(c), ==, GTK_PHASE_CAPTURE);
            g_signal_emit_by_name(c, "pressed", 1, (double)p.x, (double)p.y);
            return;
        }
    }
    g_error("Missing card context gesture");
}

static void rail(GtkWidget *row, const char *key)
{
    GtkWidget *label = g_object_get_data(G_OBJECT(row), key);
    press(row, label, 4, 4);
}

static GtkWidget *labelled(GtkWidget *widget, const char *text)
{
    if (GTK_IS_LABEL(widget) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text))
        return widget;
    for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *result = labelled(c, text);
        if (result)
            return result;
    }
    return NULL;
}

static void actions(void)
{
    IocWindow *w = open_book();
    GtkWidget *row = card(w, 2);
    rail(row, "output-rail");
    g_assert_cmpuint(w->selected, ==, 2);
    GMenuModel *model = menu(row);
    const char *names[] = {
        "win.run", "win.run-above", "win.run-below", "win.run-section", "win.restart-run-through", "win.repeat-selected",
        "win.insert-above::code", "win.insert-above::markdown", "win.insert-above::raw",
        "win.insert::code", "win.insert::markdown", "win.insert::raw",
        "win.convert::code", "win.convert::markdown", "win.convert::raw",
        "win.copy-cells", "win.cut-cells", "win.paste-cells", "win.duplicate", "win.move-up", "win.move-down",
        "win.split", "win.toggle-outputs", "win.output-options", "win.clear", "win.delete",
    };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        if (!has(model, names[i]))
            g_error("Missing %s", names[i]);
    }
    g_assert_false(has(model, "win.clear-all"));
    g_assert_false(has(model, "win.run-all"));
    g_assert_false(has(model, "win.restart-run-all"));
    /* Exercise real menu dismissal and action dispatch, not just the model. */
    GtkWidget *duplicate = labelled(popup(row), "Duplicate Cell");
    g_assert_nonnull(duplicate);
    g_assert_true(gtk_widget_activate(gtk_widget_get_ancestor(duplicate, GTK_TYPE_ACTIONABLE)));
    WAIT_UNTIL(w->rows->len == 5 && !popup(row));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 3))->str, ==, "second()");
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void selection(void)
{
    IocWindow *w = open_book();
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 1, 3);
    GtkWidget *row = card(w, 1);
    rail(row, "input-rail");
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->selected, ==, 1);
    GMenuModel *model = menu(row);
    g_assert_true(has(model, "win.run-selected"));
    g_assert_true(has(model, "win.repeat-selected"));
    g_assert_true(has(model, "win.restart-run-through"));
    g_assert_true(has(model, "win.clear-selected"));
    g_assert_false(has(model, "win.merge"));
    g_assert_false(has(model, "win.move-down"));
    g_assert_false(has(model, "win.convert::raw"));
    g_assert_false(has(model, "win.clear"));
    g_assert_false(has(model, "win.split"));
    g_assert_false(gtk_widget_is_sensitive(labelled(popup(row), "Delete Cells…")));
    dismiss(row);
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 1)));
    ioc_editor_select_range(w, 0, 1);
    rail(row, "input-rail");
    model = menu(row);
    g_assert_true(has(model, "win.merge"));
    g_assert_true(has(model, "win.move-down"));
    g_assert_true(has(model, "win.convert::raw"));
    dismiss(row);
    GtkWidget *input = ioc_editor_input(w, 2);
    ioc_cell_menu_popup(w, card(w, 2), input, 12, 6);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    g_assert_true(gtk_bitset_contains(w->selection, 2));
    g_assert_true(has(menu(card(w, 2)), "win.run"));
    GdkRectangle rect;
    g_assert_true(gtk_popover_get_pointing_to(GTK_POPOVER(popup(card(w, 2))), &rect));
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(input, card(w, 2), &GRAPHENE_POINT_INIT(12, 6), &p));
    g_assert_cmpint(rect.x, ==, (int)p.x);
    g_assert_cmpint(rect.y, ==, (int)p.y);
    ioc_editor_focus(w, 0);
    g_assert_null(popup(card(w, 2)));
    g_assert_cmpuint(w->selected, ==, 0);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void native_menu(GtkWidget *input)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(input);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(c))
            continue;
        GListModel *keys = G_LIST_MODEL(c);
        for (guint j = 0; j < g_list_model_get_n_items(keys); j++) {
            g_autoptr(GtkShortcut) shortcut = g_list_model_get_item(keys, j);
            g_autofree char *trigger = gtk_shortcut_trigger_to_string(gtk_shortcut_get_trigger(shortcut));
            g_auto(GStrv) alternatives = g_strsplit(trigger, "|", -1);
            if (g_strv_contains((const char *const *)alternatives, "Menu")) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(shortcut),
                    GTK_SHORTCUT_ACTION_EXCLUSIVE, input, gtk_shortcut_get_arguments(shortcut)));
                return;
            }
        }
    }
    g_error("Missing native Menu shortcut");
}

static void source(void)
{
    IocWindow *w = open_book();
    GtkWidget *row = card(w, 1);
    GtkWidget *input = ioc_editor_input(w, 1);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_select_range(buffer, &start, &end);
    press(row, input, 40, 10);
    g_assert_null(popup(row));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_true(gtk_text_buffer_get_has_selection(buffer));
    GMenuModel *model = gtk_text_view_get_extra_menu(GTK_TEXT_VIEW(input));
    g_assert_nonnull(model);
    g_assert_true(has(model, "win.insert-above::markdown"));
    g_assert_true(has(model, "win.run"));
    native_menu(input);
    g_assert_true(has(menu(input), "clipboard.copy"));
    GtkWidget *actions = labelled(popup(input), "Cell Actions");
    g_assert_nonnull(actions);
    g_assert_true(gtk_widget_activate(gtk_widget_get_ancestor(actions, GTK_TYPE_ACTIONABLE)));
    g_assert_nonnull(popup(input));
    ioc_editor_select_range(w, 1, 2);
    g_assert_null(popup(input));
    g_assert_cmpuint(w->selected, ==, 2);
    press(row, input, 40, 10);
    g_assert_null(popup(row));
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 2);
    native_menu(input);
    g_assert_true(has(menu(input), "win.run-selected"));
    gtk_popover_popdown(GTK_POPOVER(popup(input)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void first_focus(void)
{
    IocWindow *w = open_book();
    GtkWidget *input = ioc_editor_input(w, 1);
    GtkTextView *view = GTK_TEXT_VIEW(input);
    GMenuModel *original = gtk_text_view_get_extra_menu(view);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(gtk_text_view_get_extra_menu(view) == original);
    g_assert_null(g_object_get_data(G_OBJECT(input), "cell-actions-model"));

    /* Direct GTK activation doesn't pass through our secondary click or key handler. */
    ioc_editor_focus(w, 1);
    GMenuModel *extra = gtk_text_view_get_extra_menu(view);
    g_assert_nonnull(extra);
    if (original) {
        g_autoptr(GMenuModel) section = g_menu_model_get_item_link(extra, 0, G_MENU_LINK_SECTION);
        g_assert_true(section == original);
    }
    native_menu(input);
    g_assert_true(has(menu(input), "win.run"));
    g_assert_true(has(menu(input), "clipboard.copy"));
    gtk_popover_popdown(GTK_POPOVER(popup(input)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void safe_areas(void)
{
    IocWindow *w = open_book();
    GtkWidget *row = card(w, 0);
    GtkWidget *preview = g_object_get_data(G_OBJECT(row), "markdown-preview");
    GtkWidget *picture = gtk_picture_new();
    gtk_widget_set_size_request(picture, 40, 24);
    gtk_box_append(GTK_BOX(preview), picture);
    GtkWidget *output = g_object_get_data(G_OBJECT(card(w, 2)), "output");
    GtkWidget *control = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(control, 40, 24);
    gtk_widget_set_sensitive(control, FALSE);
    gtk_box_append(GTK_BOX(output), control);
    ioc_editor_focus(w, 1);
    WAIT_UNTIL(gtk_widget_get_width(picture) && gtk_widget_get_width(control));
    press(row, labelled(preview, "Notes"), 2, 2);
    press(row, picture, 2, 2);
    press(card(w, 2), labelled(output, "saved"), 2, 2);
    press(card(w, 2), control, 2, 2);
    g_assert_null(popup(row));
    g_assert_null(popup(card(w, 2)));
    g_assert_cmpuint(w->selected, ==, 1);
    press(row, preview, gtk_widget_get_width(preview) - 4, 2);
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_true(has(menu(row), "win.run"));
    g_assert_false(has(menu(row), "win.clear"));
    dismiss(row);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reading(void)
{
    IocWindow *w = open_book();
    ioc_editor_focus(w, 2);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(w->reading);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-actions", NULL));
    GtkWidget *row = card(w, 2);
    GMenuModel *model = menu(row);
    GMenuModel *source = gtk_text_view_get_extra_menu(GTK_TEXT_VIEW(ioc_editor_input(w, 2)));
    const char *allowed[] = { "win.copy-cells", "win.toggle-source", "win.toggle-outputs", "win.output-options" };
    const char *blocked[] = { "win.run", "win.run-selected", "win.clear", "win.cut-cells", "win.delete", "win.insert::code" };
    for (guint i = 0; i < G_N_ELEMENTS(allowed); i++) {
        g_assert_true(has(model, allowed[i]));
        g_assert_true(has(source, allowed[i]));
    }
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++) {
        g_assert_false(has(model, blocked[i]));
        g_assert_false(has(source, blocked[i]));
    }
    dismiss(row);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(has(gtk_text_view_get_extra_menu(GTK_TEXT_VIEW(ioc_editor_input(w, 2))), "win.run"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void lifetime(void)
{
    IocWindow *w = open_book();
    g_autoptr(GtkWidget) row = g_object_ref(card(w, 1));
    rail(row, "input-rail");
    g_autoptr(GtkWidget) old = g_object_ref(popup(row));
    const char empty[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":[]}";
    ioc_editor_reset(w, ioc_notebook_parse(empty, strlen(empty), NULL));
    WAIT_UNTIL(!gtk_widget_get_parent(old));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "cell-actions"));
    ioc_editor_reset(w, ioc_notebook_new());
    ioc_cell_menu_popup(w, row, row, 1, 1);
    g_assert_null(popup(row));
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-actions", NULL));
    g_assert_nonnull(popup(card(w, 0)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static GtkWidget *palette(IocWindow *w)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.commands", NULL));
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
    g_assert_nonnull(focus);
    GtkWidget *entry = gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY);
    g_assert_nonnull(entry);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "");
    return entry;
}

static GtkWidget *command_row(GtkWidget *entry, const char *title, const char *action)
{
    GtkWidget *popover = gtk_widget_get_ancestor(entry, GTK_TYPE_POPOVER);
    GtkWidget *label = labelled(popover, title);
    g_assert_nonnull(label);
    GtkWidget *row = gtk_widget_get_ancestor(label, GTK_TYPE_LIST_BOX_ROW);
    g_assert_nonnull(row);
    g_assert_true(gtk_widget_get_child_visible(row));
    GActionGroup *window = G_ACTION_GROUP(gtk_widget_get_root(entry));
    g_assert_true(g_action_group_has_action(window, action));
    g_assert_cmpint(gtk_widget_is_sensitive(row), ==, g_action_group_get_action_enabled(window, action));
    return row;
}

static void command_search(void)
{
    IocWindow *w = open_book();
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 3, 1);
    GtkWidget *entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "FAILED");
    GtkWidget *failed = command_row(entry, "Go to Last Failed Cell", "go-failed");
    g_assert_false(gtk_widget_is_sensitive(failed));
    gtk_editable_set_text(GTK_EDITABLE(entry), "section");
    g_assert_false(gtk_widget_get_child_visible(failed));
    command_row(entry, "Fold or Unfold Section", "fold-section");
    command_row(entry, "Unfold All Sections", "unfold-all");
    command_row(entry, "Run Section", "run-section");
    gtk_editable_set_text(GTK_EDITABLE(entry), "repeat");
    command_row(entry, "Repeat Last Run of Selected Cells", "repeat-selected");
    gtk_editable_set_text(GTK_EDITABLE(entry), "restart through");
    command_row(entry, "Restart Kernel and Run Through This Cell…", "restart-run-through");
    gtk_editable_set_text(GTK_EDITABLE(entry), "split");
    g_assert_false(gtk_widget_is_sensitive(command_row(entry, "Split at Cursor", "split")));
    g_signal_emit_by_name(entry, "activate");
    gtk_editable_set_text(GTK_EDITABLE(entry), "output");
    command_row(entry, "Output Options…", "output-options");
    command_row(entry, "Show or Hide Outputs", "toggle-outputs");
    command_row(entry, "Clear Selected Outputs", "clear-selected");
    command_row(entry, "Clear All Outputs…", "clear-all");
    gtk_editable_set_text(GTK_EDITABLE(entry), "no such command");
    g_signal_emit_by_name(entry, "activate");
    g_assert_true(gtk_widget_get_mapped(entry));
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w)));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    g_signal_emit_by_name(entry, "stop-search");
    WAIT_UNTIL(!gtk_widget_get_mapped(entry));
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 1)));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_cmpuint(w->anchor, ==, 3);
    g_assert_true(gtk_bitset_equals(w->selection, set));

    /* The only saved output is in the gap. */
    entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "selected output");
    g_signal_emit_by_name(entry, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(entry));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(w->book, 2)), ==, 1);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void command_refine(void)
{
    IocWindow *w = open_book();
    ioc_editor_focus(w, 1);
    GtkWidget *entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "insert ra");
    GtkWidget *above = command_row(entry, "Insert Raw Cell Above", "insert-above");
    GtkWidget *below = command_row(entry, "Insert Raw Cell Below", "insert");
    GtkListBox *list = GTK_LIST_BOX(gtk_widget_get_parent(above));
    g_assert_true(gtk_list_box_row_is_selected(GTK_LIST_BOX_ROW(below)));
    gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(above));
    g_assert_true(gtk_widget_grab_focus(above));
    gtk_editable_set_text(GTK_EDITABLE(entry), "insert raw");
    g_assert_true(gtk_list_box_row_is_selected(GTK_LIST_BOX_ROW(below)));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), entry));
    g_signal_emit_by_name(entry, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(entry) && w->rows->len == 5);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(w->book, 2)), ==, "raw");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void command_activation(void)
{
    IocWindow *w = open_book();
    ioc_editor_focus(w, 1);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, 1)));
    GtkTextIter caret;
    gtk_text_buffer_get_iter_at_offset(buffer, &caret, 5);
    gtk_text_buffer_place_cursor(buffer, &caret);
    GtkWidget *entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "split");
    GtkWidget *split = command_row(entry, "Split at Cursor", "split");
    g_assert_true(gtk_widget_is_sensitive(split));
    ioc_window_enable(w, "split", FALSE);
    g_assert_false(gtk_widget_is_sensitive(split));
    g_signal_emit_by_name(entry, "activate");
    g_assert_true(gtk_widget_get_mapped(entry));
    g_assert_cmpuint(w->rows->len, ==, 4);
    ioc_window_update(w);
    g_assert_true(gtk_widget_is_sensitive(split));
    g_signal_emit_by_name(entry, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(entry) && w->rows->len == 5);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 1))->str, ==, "first");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 2))->str, ==, "()");

    entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "output");
    GtkWidget *row = command_row(entry, "Clear All Outputs…", "clear-all");
    g_assert_true(gtk_widget_activate(row));
    AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog));
    g_assert_true(adw_alert_dialog_has_response(ADW_ALERT_DIALOG(dialog), "clear"));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "commands"));
    g_assert_false(gtk_widget_get_mapped(entry));
    adw_dialog_close(dialog);
    WAIT_UNTIL(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "commands"));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(w->book, 3)), ==, 1);

    guint before = gtk_bitset_get_minimum(w->selection);
    entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "markdown above");
    g_signal_emit_by_name(entry, "activate");
    WAIT_UNTIL(!gtk_widget_get_mapped(entry) && w->rows->len == 6);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(w->book, before)), ==, "markdown");
    g_assert_cmpint(w->phase, ==, IOC_OFF);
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
    /* Viewerless Broadway can report duplicate frame timings for popovers. */
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    g_test_add_func("/cell-menu/actions", actions);
    g_test_add_func("/cell-menu/selection", selection);
    g_test_add_func("/cell-menu/source", source);
    g_test_add_func("/cell-menu/first-focus", first_focus);
    g_test_add_func("/cell-menu/safe-areas", safe_areas);
    g_test_add_func("/cell-menu/reading", reading);
    g_test_add_func("/cell-menu/lifetime", lifetime);
    g_test_add_func("/commands/search", command_search);
    g_test_add_func("/commands/activation", command_activation);
    g_test_add_func("/commands/refine", command_refine);
    return g_test_run();
}
