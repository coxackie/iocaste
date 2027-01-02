/* Offline: build/broadway build/test-cell-menu */
#include "cell-menu.h"
#include "gui-wait.h"
#include "recovery.h"
#include "test-tools.h"

#include <glib/gstdio.h>
#include <string.h>

static GtkApplication *app;

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 5, #condition)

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

static IocWindow *show_book(IocNotebook *book)
{
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT_UNTIL(!w->build_source && gtk_widget_get_width(card(w, 3)));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    return w;
}

static IocWindow *open_book(void)
{
    return show_book(ioc_notebook_parse(sample, strlen(sample), NULL));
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

static void press_at(IocWindow *w, double x, double y)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(w->page);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_CLICK(c) && gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(c)) == GDK_BUTTON_SECONDARY) {
            g_assert_cmpint(gtk_event_controller_get_propagation_phase(c), ==, GTK_PHASE_CAPTURE);
            g_signal_emit_by_name(c, "pressed", 1, x, y);
            return;
        }
    }
    g_error("Missing page context gesture");
}

static void press(GtkWidget *target, double x, double y)
{
    IocWindow *w = IOC_WINDOW(gtk_widget_get_root(target));
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(target, w->page, &GRAPHENE_POINT_INIT(x, y), &p));
    g_assert_true(gtk_widget_pick(w->page, p.x, p.y, GTK_PICK_INSENSITIVE) == target);
    press_at(w, p.x, p.y);
}

static void rail(GtkWidget *row, const char *key)
{
    GtkWidget *label = g_object_get_data(G_OBJECT(row), key);
    press(label, 4, 4);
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
        "win.slide-role::-", "win.slide-role::slide", "win.slide-role::subslide",
        "win.slide-role::fragment", "win.slide-role::notes", "win.slide-role::skip",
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

static void menu_item(GtkWidget *row, const char *title, gboolean enabled)
{
    GtkWidget *label = labelled(popup(row), title);
    g_assert_nonnull(label);
    g_assert_cmpint(gtk_widget_is_sensitive(label), ==, enabled);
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
    g_assert_false(has(model, "win.slide-role::slide"));
    g_assert_false(has(gtk_menu_button_get_menu_model(w->cell_menu), "win.slide-role::slide"));
    g_assert_false(has(model, "win.move-down"));
    g_assert_false(has(model, "win.convert::raw"));
    g_assert_false(has(model, "win.clear"));
    g_assert_false(has(model, "win.split"));
    menu_item(row, "Duplicate 2 Cells", TRUE);
    menu_item(row, "Delete 2 Cells…", FALSE);
    dismiss(row);
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_true(gtk_widget_is_focus(ioc_editor_input(w, 1)));
    ioc_editor_select_range(w, 0, 1);
    rail(row, "input-rail");
    model = menu(row);
    g_assert_true(has(model, "win.merge"));
    g_assert_false(has(model, "win.slide-role::slide"));
    g_assert_true(has(model, "win.move-down"));
    g_assert_true(has(model, "win.convert::raw"));
    menu_item(row, "Delete 2 Cells…", TRUE);
    dismiss(row);
    /* Same menu shape, different membership count. */
    ioc_editor_select_range(w, 3, 1);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-actions", NULL));
    menu_item(row, "Duplicate 3 Cells", TRUE);
    menu_item(row, "Delete 3 Cells…", FALSE);
    dismiss(row);
    ioc_editor_select_range(w, 0, 1);
    GtkWidget *input = ioc_editor_input(w, 2);
    ioc_cell_menu_popup(w, card(w, 2), input, 12, 6);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    g_assert_true(gtk_bitset_contains(w->selection, 2));
    g_assert_true(has(menu(card(w, 2)), "win.run"));
    menu_item(card(w, 2), "Duplicate Cell", TRUE);
    menu_item(card(w, 2), "Delete Cell…", TRUE);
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
    GtkTextView *view = GTK_TEXT_VIEW(input);
    GMenuModel *original = gtk_text_view_get_extra_menu(view);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_select_range(buffer, &start, &end);
    for (guint count = 1; count <= 2; count++) {
        if (count == 2)
            ioc_editor_select_range(w, 1, 2);
        press(input, 40, 10);
        g_assert_null(popup(row));
        g_assert_cmpuint(w->selected, ==, 1);
        g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, count);
        g_assert_true(gtk_text_buffer_get_has_selection(buffer));
        g_assert_true(gtk_text_view_get_extra_menu(view) == original);
        native_menu(input);
        GMenuModel *model = menu(input);
        g_assert_true(has(model, "clipboard.copy"));
        g_assert_true(has(model, "clipboard.paste"));
        g_assert_false(has(model, "win.copy-cells"));
        g_assert_false(has(model, "win.slide-role::slide"));
        g_assert_null(labelled(popup(input), "Cell Actions"));
        gtk_popover_popdown(GTK_POPOVER(popup(input)));
    }
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(gtk_text_view_get_extra_menu(view) == original);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(gtk_text_view_get_extra_menu(view) == original);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void safe_areas(void)
{
    IocNotebook *book = ioc_notebook_parse(sample, strlen(sample), NULL);
    const char *markdown = "# Notes\n\nλ &amp; [Documentation](https://example.invalid/) here.\n\n"
                           "| Heading | Value |\n| --- | --- |\n| A | 1 |";
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), markdown, -1, NULL));
    IocWindow *w = show_book(book);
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
    GtkWidget *notes = labelled(preview, "Notes");
    GtkWidget *line = labelled(preview, "λ & Documentation here.");
    g_assert_nonnull(line);
    int middle = gtk_widget_get_height(line) / 2;
    press(line, gtk_widget_get_width(line) / 2, middle);
    gtk_label_select_region(GTK_LABEL(line), 0, 3);
    press(line, 2, middle);
    g_assert_true(gtk_label_get_selection_bounds(GTK_LABEL(line), NULL, NULL));
    press(picture, 2, 2);
    press(labelled(preview, "A"), 2, 2);
    press(labelled(output, "saved"), 2, 2);
    press(control, 2, 2);
    g_assert_null(popup(row));
    g_assert_null(popup(card(w, 2)));
    g_assert_cmpuint(w->selected, ==, 1);
    press(line, gtk_widget_get_width(line) - 4, middle);
    g_assert_true(has(menu(row), "win.run"));
    dismiss(row);
    press(notes, 2, 2);
    g_assert_true(has(menu(row), "win.run"));
    dismiss(row);
    press(preview, gtk_widget_get_width(preview) - 4, 2);
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_true(has(menu(row), "win.run"));
    g_assert_false(has(menu(row), "win.clear"));
    dismiss(row);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void margins(void)
{
    IocWindow *w = open_book();
    gtk_window_set_default_size(GTK_WINDOW(w), 800, 600);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-numbers", NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-in", NULL));
    gtk_widget_set_size_request(card(w, 0), -1, 700);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(w));
    GtkAdjustment *scroll = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    gtk_adjustment_set_value(scroll, gtk_adjustment_get_upper(scroll));
    gtk_test_widget_wait_for_draw(GTK_WIDGET(w));
    double before = gtk_adjustment_get_value(scroll);
    g_assert_cmpfloat(before, >, 0);
    g_assert_cmpuint(w->zoom, >, 100);
    GtkWidget *row = card(w, 2);
    GtkWidget *number = gtk_widget_get_prev_sibling(row);
    g_assert_true(GTK_IS_LABEL(number));
    press(number, 2, 2);
    g_assert_true(has(menu(row), "win.run"));
    dismiss(row);
    ioc_editor_select_range(w, 1, 2);
    graphene_rect_t a, b;
    g_assert_true(gtk_widget_compute_bounds(card(w, 1), w->page, &a));
    g_assert_true(gtk_widget_compute_bounds(row, w->page, &b));
    double left = 3, right = gtk_widget_get_width(w->page) - 3;
    g_assert_cmpfloat(a.origin.x, >, left);
    g_assert_cmpfloat(b.origin.x + b.size.width, <, right);
    double gap = b.origin.y - a.origin.y - a.size.height;
    g_assert_cmpfloat(gap, >, 0);
    press_at(w, left, b.origin.y - gap / 2);
    press_at(w, b.origin.x + 5, b.origin.y - gap / 2);
    press_at(w, right, gtk_widget_get_height(w->page) - 2);
    g_assert_null(g_object_get_data(G_OBJECT(w), "active-cell-popup"));
    g_assert_cmpuint(w->selected, ==, 2);
    press_at(w, left, a.origin.y + a.size.height / 2);
    g_assert_true(has(menu(card(w, 1)), "win.merge"));
    g_assert_cmpuint(w->selected, ==, 1);
    dismiss(card(w, 1));
    press_at(w, right, b.origin.y + b.size.height / 2);
    menu_item(row, "Duplicate 2 Cells", TRUE);
    g_assert_cmpuint(w->selected, ==, 2);
    dismiss(row);
    g_assert_true(gtk_widget_compute_bounds(card(w, 3), w->page, &b));
    press_at(w, left, b.origin.y + b.size.height / 2);
    menu_item(card(w, 3), "Duplicate Cell", TRUE);
    g_assert_cmpuint(w->selected, ==, 3);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    dismiss(card(w, 3));
    g_assert_cmpfloat(gtk_adjustment_get_value(scroll), ==, before);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void hover(IocWindow *w, guint index)
{
    GtkWidget *overlay = gtk_widget_get_parent(w->quick_bar);
    graphene_point_t p;
    g_assert_true(gtk_widget_compute_point(card(w, index), overlay, &GRAPHENE_POINT_INIT(8, 8), &p));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(overlay);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (GTK_IS_EVENT_CONTROLLER_MOTION(c))
            g_signal_emit_by_name(c, "motion", (double)p.x, (double)p.y);
    }
    g_assert_true(w->hover_card == card(w, index));
    g_assert_true(gtk_widget_get_mapped(w->quick_bar));
}

static GtkWidget *quick_button(IocWindow *w, const char *icon, const char *tip)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w->quick_bar); c; c = gtk_widget_get_next_sibling(c)) {
        if (GTK_IS_BUTTON(c) && !g_strcmp0(gtk_button_get_icon_name(GTK_BUTTON(c)), icon)) {
            g_assert_true(gtk_widget_get_has_tooltip(c));
            g_assert_cmpstr(gtk_widget_get_tooltip_text(c), ==, tip);
            gtk_test_accessible_assert_property(c, GTK_ACCESSIBLE_PROPERTY_LABEL, tip);
            return c;
        }
    }
    g_error("Missing quick action %s", icon);
}

static void hover_scope(void)
{
    IocWindow *w = open_book();
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 1);
    gtk_bitset_add(set, 3);
    ioc_editor_select_set(w, set, 1, 3);
    hover(w, 1);
    GtkWidget *duplicate = quick_button(w, "edit-copy-symbolic", "Duplicate 2 Cells");
    g_assert_true(gtk_widget_is_sensitive(duplicate));
    g_assert_false(gtk_widget_is_sensitive(quick_button(w, "user-trash-symbolic", "Delete 2 Cells")));
    hover(w, 2);
    quick_button(w, "edit-copy-symbolic", "Duplicate Cell");
    g_assert_true(gtk_widget_is_sensitive(quick_button(w, "user-trash-symbolic", "Delete Cell")));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    g_assert_cmpuint(w->selected, ==, 3);
    hover(w, 1);
    g_signal_emit_by_name(duplicate, "clicked");
    g_assert_cmpuint(w->rows->len, ==, 6);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 4))->str, ==, "first()");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 5))->str, ==, "end");
    hover(w, 2);
    g_signal_emit_by_name(duplicate, "clicked");
    g_assert_cmpuint(w->rows->len, ==, 7);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 3))->str, ==, "second()");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reading(void)
{
    IocWindow *w = open_book();
    ioc_editor_focus(w, 2);
    hover(w, 2);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(w->reading);
    g_assert_false(gtk_widget_get_visible(w->quick_bar));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-actions", NULL));
    GtkWidget *row = card(w, 2);
    GMenuModel *model = menu(row);
    const char *allowed[] = { "win.copy-cells", "win.toggle-source", "win.toggle-outputs", "win.output-options" };
    const char *blocked[] = { "win.run", "win.run-selected", "win.clear", "win.cut-cells", "win.delete",
                              "win.duplicate", "win.insert::code", "win.slide-role::notes" };
    for (guint i = 0; i < G_N_ELEMENTS(allowed); i++)
        g_assert_true(has(model, allowed[i]));
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++)
        g_assert_false(has(model, blocked[i]));
    dismiss(row);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-actions", NULL));
    g_assert_true(has(menu(row), "win.run"));
    dismiss(row);
    gtk_window_destroy(GTK_WINDOW(w));
}

static GtkWidget *item(GtkWidget *row, const char *title)
{
    GtkWidget *label = labelled(popup(row), title);
    g_assert_nonnull(label);
    return gtk_widget_get_ancestor(label, GTK_TYPE_ACTIONABLE);
}

static void presentation(void)
{
    IocWindow *w = open_book();
    GtkWidget *row = card(w, 1);
    g_assert_null(gtk_widget_get_prev_sibling(row));
    rail(row, "input-rail");
    g_assert_true(gtk_widget_activate(item(row, "Slide Role")));
    gtk_test_accessible_assert_state(item(row, "Continue"), GTK_ACCESSIBLE_STATE_CHECKED, GTK_ACCESSIBLE_TRISTATE_TRUE);
    gtk_test_accessible_assert_state(item(row, "Speaker notes"), GTK_ACCESSIBLE_STATE_CHECKED, GTK_ACCESSIBLE_TRISTATE_FALSE);
    g_assert_true(gtk_widget_activate(item(row, "Speaker notes")));
    WAIT_UNTIL(!popup(row));
    g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(w->book, 1)), ==, "notes");
    g_assert_null(gtk_widget_get_prev_sibling(row));
    ioc_editor_select_range(w, 1, 2);
    ioc_editor_focus(w, 1);
    gtk_menu_button_popup(w->cell_menu);
    GtkWidget *toolbar = GTK_WIDGET(gtk_menu_button_get_popover(w->cell_menu));
    GtkWidget *entry = labelled(toolbar, "Slide Role");
    g_assert_nonnull(entry);
    g_assert_true(gtk_widget_activate(gtk_widget_get_ancestor(entry, GTK_TYPE_ACTIONABLE)));
    GtkWidget *notes = gtk_widget_get_ancestor(labelled(toolbar, "Speaker notes"), GTK_TYPE_ACTIONABLE);
    gtk_test_accessible_assert_state(notes, GTK_ACCESSIBLE_STATE_CHECKED, GTK_ACCESSIBLE_TRISTATE_TRUE);
    gtk_menu_button_popdown(w->cell_menu);
    gtk_window_destroy(GTK_WINDOW(w));
}

static GtkWidget *marker(IocWindow *w, guint index, const char *role)
{
    GtkWidget *button = gtk_widget_get_first_child(gtk_widget_get_parent(card(w, index)));
    g_assert_true(GTK_IS_BUTTON(button));
    g_assert_true(gtk_widget_has_css_class(button, "slide-marker"));
    g_assert_true(gtk_widget_has_css_class(button, role));
    return button;
}

static void markers(void)
{
    IocWindow *w = open_book();
    gtk_window_set_default_size(GTK_WINDOW(w), 360, 600);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.slide-markers", NULL));
    GtkWidget *row = card(w, 1);
    GtkWidget *button = marker(w, 1, "continue");
    WAIT_UNTIL(gtk_widget_get_width(button));
    int minimum;
    gtk_widget_measure(GTK_WIDGET(w->column), GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
    g_test_message("Column minimum %d px, viewport %d px", minimum, gtk_widget_get_width(w->scroll));
    g_assert_cmpint(minimum, <=, 360);
    GtkAdjustment *pan = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(w->scroll));
    g_assert_cmpfloat(gtk_adjustment_get_upper(pan), ==, gtk_adjustment_get_page_size(pan));
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell 2 · Slide role: Continue");
    g_assert_true(gtk_widget_get_focusable(button));
    g_assert_true(gtk_widget_grab_focus(button));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_true(gtk_widget_activate(button));
    WAIT_UNTIL(popup(row));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_cmpint(g_menu_model_get_n_items(menu(row)), ==, 6);
    g_assert_true(gtk_widget_activate(item(row, "Slide")));
    WAIT_UNTIL(!popup(row));
    g_assert_true(marker(w, 1, "slide") == button);
    g_assert_true(gtk_widget_has_css_class(gtk_button_get_child(GTK_BUTTON(button)), "accent"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.move-down", NULL));
    g_assert_true(marker(w, 2, "slide") == button);
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell 3 · Slide role: Slide");
    ioc_editor_select_range(w, 2, 1);
    g_signal_emit_by_name(button, "clicked");
    g_assert_cmpuint(w->selected, ==, 2);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 1);
    gtk_test_accessible_assert_state(item(row, "Slide"), GTK_ACCESSIBLE_STATE_CHECKED, GTK_ACCESSIBLE_TRISTATE_TRUE);
    g_assert_true(gtk_widget_activate(item(row, "Fragment")));
    WAIT_UNTIL(!popup(row));
    g_assert_true(marker(w, 2, "fragment") == button);
    ioc_editor_focus(w, 0);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.undo-cells", NULL));
    g_assert_true(marker(w, 2, "slide") == button);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.redo-cells", NULL));
    g_assert_true(marker(w, 2, "fragment") == button);
    g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(w->book, 1)), ==, "-");
    g_signal_emit_by_name(button, "clicked");
    g_assert_nonnull(popup(row));
    ioc_editor_focus(w, 1);
    g_assert_null(popup(row));
    g_signal_emit_by_name(button, "clicked");
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.slide-markers", NULL));
    g_assert_null(popup(row));
    g_assert_null(gtk_widget_get_prev_sibling(row));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void marker_layout(void)
{
    const char json[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"raw\",\"metadata\":{\"editable\":false,\"slideshow\":{\"slide_type\":\"notes\"}},\"source\":\"n\"},"
        "{\"id\":\"b\",\"cell_type\":\"raw\",\"metadata\":{\"slideshow\":{\"slide_type\":\"skip\"}},\"source\":\"s\"},"
        "{\"id\":\"c\",\"cell_type\":\"raw\",\"metadata\":{\"slideshow\":{\"slide_type\":\"unknown\"}},\"source\":\"?\"}]}";
    IocWindow *w = ioc_window_new_for_book(app, ioc_notebook_parse(json, strlen(json), NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-numbers", NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.slide-markers", NULL));
    ioc_editor_update_marker(w, 2);
    g_assert_cmpuint(w->rows->len, ==, 1);
    WAIT_UNTIL(!w->build_source && gtk_widget_get_width(card(w, 2)));
    GtkWidget *locked = marker(w, 0, "notes");
    g_assert_false(gtk_widget_is_sensitive(locked));
    g_assert_false(gtk_widget_is_sensitive(marker(w, 2, "warning")));
    ioc_editor_focus(w, 1);
    g_signal_emit_by_name(locked, "clicked");
    g_assert_cmpuint(w->selected, ==, 1);
    rail(card(w, 0), "input-rail");
    menu_item(card(w, 0), "Slide", FALSE);
    dismiss(card(w, 0));
    GtkWidget *row = card(w, 1);
    GtkWidget *skip = marker(w, 1, "skip");
    g_assert_true(gtk_widget_has_css_class(gtk_button_get_child(GTK_BUTTON(skip)), "dim-label"));
    GtkWidget *number = gtk_widget_get_prev_sibling(row);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(number)), ==, "2");
    press(number, 2, 2);
    g_assert_true(has(menu(row), "win.copy-cells"));
    menu_item(row, "Slide Role", TRUE);
    dismiss(row);
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(skip, w->page, &bounds));
    press_at(w, bounds.origin.x + bounds.size.width / 2, bounds.origin.y + bounds.size.height / 2);
    gtk_test_accessible_assert_property(popup(row), GTK_ACCESSIBLE_PROPERTY_LABEL, "Slide Role");
    g_assert_cmpint(g_menu_model_get_n_items(menu(row)), ==, 6);
    g_assert_true(has(menu(row), "win.slide-role::skip"));
    g_assert_false(has(menu(row), "win.copy-cells"));
    dismiss(row);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.cell-numbers", NULL));
    g_assert_true(gtk_widget_get_prev_sibling(row) == skip);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_null(gtk_widget_get_prev_sibling(row));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    marker(w, 1, "skip");
    IocWindow *other = ioc_window_new(app, NULL);
    marker(other, 0, "continue");
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.slide-markers", NULL));
    g_assert_null(gtk_widget_get_prev_sibling(card(other, 0)));
    gtk_window_destroy(GTK_WINDOW(other));
    g_assert_null(gtk_widget_get_prev_sibling(row));
    g_assert_false(ioc_notebook_is_dirty(w->book));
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

static GtkWidget *command_entry(IocWindow *w)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
    g_assert_nonnull(focus);
    GtkWidget *entry = gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY);
    g_assert_nonnull(entry);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "");
    return entry;
}

static GtkWidget *palette(IocWindow *w)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.commands", NULL));
    return command_entry(w);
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

static void check_result(IocWindow *w, guint index, guint outputs, guint64 count)
{
    IocCell *cell = ioc_notebook_cell(w->book, index);
    guint64 actual;
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, outputs);
    g_assert_cmpint(ioc_cell_execution_count(cell, &actual), ==, count != 0);
    if (count)
        g_assert_cmpuint(actual, ==, count);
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
    command_row(entry, "Repeat Last Selection", "repeat-selected");
    gtk_editable_set_text(GTK_EDITABLE(entry), "remove cell");
    g_assert_false(gtk_widget_is_sensitive(command_row(entry, "Delete Cells…", "delete")));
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

    /* The only saved output is in the gap; the selected code cell has just a count. */
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(w->book, 1), &(guint64){ 9 }, "[]", NULL));
    entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "selected output");
    g_signal_emit_by_name(entry, "activate");
    g_assert_true(gtk_widget_get_mapped(entry));
    check_result(w, 1, 0, 9);
    g_assert_true(gtk_widget_activate(command_row(entry, "Clear Selected Outputs", "clear-selected")));
    WAIT_UNTIL(!gtk_widget_get_mapped(entry));
    g_assert_true(gtk_bitset_equals(w->selection, set));
    check_result(w, 1, 0, 0);
    check_result(w, 2, 1, 7);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void command_phrases(void)
{
    IocWindow *w = open_book();
    ioc_editor_focus(w, 1);
    GtkWidget *entry = palette(w);
    const char *insert[] = { "insert cell", "add cell" };
    for (guint i = 0; i < G_N_ELEMENTS(insert); i++) {
        gtk_editable_set_text(GTK_EDITABLE(entry), insert[i]);
        command_row(entry, "Insert Code Cell Below", "insert");
        command_row(entry, "Insert Markdown Cell Below", "insert");
        command_row(entry, "Insert Raw Cell Below", "insert");
        command_row(entry, "Insert Code Cell Above", "insert-above");
        command_row(entry, "Insert Markdown Cell Above", "insert-above");
        command_row(entry, "Insert Raw Cell Above", "insert-above");
    }
    const struct { const char *query, *title, *action; } cases[] = {
        { "code below", "Insert Code Cell Below", "insert" },
        { "code cell below", "Insert Code Cell Below", "insert" },
        { "markdown below", "Insert Markdown Cell Below", "insert" },
        { "markdown cell below", "Insert Markdown Cell Below", "insert" },
        { "change cell type", "Convert to Code", "convert" },
        { "change cell type", "Convert to Markdown", "convert" },
        { "change cell type", "Convert to Raw", "convert" },
        { "remove cell", "Delete Cells…", "delete" },
        { "repeat last selection", "Repeat Last Selection", "repeat-selected" },
        { "repeat last run of selected cells", "Repeat Last Selection", "repeat-selected" },
        { "run selection", "Run Selected Cells", "run-selected" },
        { "run selected", "Run Selected Cells", "run-selected" },
        { "cell actions", "Cell Actions (Context Menu)", "cell-actions" },
        { "slideshow current cell", "Present from Current Cell", "present-here" },
        { "presentation headings", "Present by Headings", "present-headings" },
        { "slide markers", "Toggle Presentation Markers", "slide-markers" },
        { "export presentation", "Export Slides as PDF…", "export-slides" },
        { "add to selection", "Go to Cell by Number…", "go-cell" },
        { "add range", "Go to Cell by Number…", "go-cell" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        gtk_editable_set_text(GTK_EDITABLE(entry), cases[i].query);
        command_row(entry, cases[i].title, cases[i].action);
    }
    const char *start[] = { "presentation", "slideshow", "slides" };
    for (guint i = 0; i < G_N_ELEMENTS(start); i++) {
        gtk_editable_set_text(GTK_EDITABLE(entry), start[i]);
        GtkWidget *row = command_row(entry, "Present from Start", "present");
        g_assert_true(gtk_list_box_row_is_selected(GTK_LIST_BOX_ROW(row)));
    }
    gtk_editable_set_text(GTK_EDITABLE(entry), "remove from selection");
    GtkWidget *go = command_row(entry, "Go to Cell by Number…", "go-cell");
    g_assert_nonnull(labelled(go, "Add to Selection · Add Range · Remove from Selection"));
    g_signal_emit_by_name(entry, "activate");
    AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog));
    g_assert_true(adw_alert_dialog_has_response(ADW_ALERT_DIALOG(dialog), "add"));
    g_assert_true(adw_alert_dialog_has_response(ADW_ALERT_DIALOG(dialog), "range"));
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_false(ioc_notebook_is_dirty(w->book));
    adw_dialog_close(dialog);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void command_output(void)
{
    IocWindow *w = show_book(ioc_notebook_open("docs/report.ipynb", NULL));
    g_autofree char *before = ioc_notebook_serialize(w->book, NULL);
    const struct { guint anchor, active; } cases[] = { { 1, 3 }, { 3, 1 }, { 2, 2 } };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        guint anchor = cases[i].anchor, active = cases[i].active;
        ioc_editor_select_range(w, anchor, active);
        g_autoptr(GtkBitset) selection = gtk_bitset_new_range(MIN(anchor, active), anchor == active ? 1 : 3);
        GtkWidget *entry = palette(w);
        gtk_editable_set_text(GTK_EDITABLE(entry), "output");
        GtkWidget *options = command_row(entry, "Output Options…", "output-options");
        GtkWidget *current = command_row(entry, "Clear Current Cell Outputs", "clear");
        GtkWidget *selected = command_row(entry, "Clear Selected Outputs", "clear-selected");
        g_assert_cmpint(gtk_widget_is_sensitive(options), ==, anchor == active);
        g_assert_cmpint(gtk_widget_is_sensitive(current), ==, active != 1);
        g_assert_true(gtk_widget_is_sensitive(selected));
        g_signal_emit_by_name(entry, "activate");
        check_result(w, 2, 1, 1);
        check_result(w, 3, 1, 2);
        check_result(w, 6, 1, 3);
        AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
        if (anchor == active) {
            g_assert_nonnull(dialog);
            g_assert_cmpstr(adw_dialog_get_title(dialog), ==, "Output Options");
            adw_dialog_close(dialog);
            WAIT_UNTIL(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "commands"));
        } else {
            g_assert_null(dialog);
            g_assert_true(gtk_widget_get_mapped(entry));
            g_assert_null(gtk_list_box_get_selected_row(GTK_LIST_BOX(gtk_widget_get_parent(current))));
            g_signal_emit_by_name(entry, "stop-search");
        }
        WAIT_UNTIL(!gtk_widget_get_mapped(entry));
        g_assert_cmpuint(w->anchor, ==, anchor);
        g_assert_cmpuint(w->selected, ==, active);
        g_assert_true(gtk_bitset_equals(w->selection, selection));
        g_assert_cmpint(w->phase, ==, IOC_OFF);
        g_assert_false(ioc_notebook_is_dirty(w->book));
        g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
        g_assert_cmpstr(after, ==, before);
    }
    gtk_window_destroy(GTK_WINDOW(w));
}

static void command_choice(void)
{
    IocWindow *w = show_book(ioc_notebook_open("docs/report.ipynb", NULL));
    ioc_editor_select_range(w, 1, 3);
    GtkWidget *entry = palette(w);
    const char *queries[] = { "clear", "current output", "selected output", "clear all", "cut", "delete",
                              "remove cell", "change cell type", "run selection", "repeat last selection" };
    for (guint i = 0; i < G_N_ELEMENTS(queries); i++) {
        gtk_editable_set_text(GTK_EDITABLE(entry), queries[i]);
        g_signal_emit_by_name(entry, "activate");
        g_assert_true(gtk_widget_get_mapped(entry));
        g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w)));
        g_assert_false(ioc_notebook_is_dirty(w->book));
    }
    gtk_editable_set_text(GTK_EDITABLE(entry), "output");
    GtkWidget *current = command_row(entry, "Clear Current Cell Outputs", "clear");
    GtkWidget *selected = command_row(entry, "Clear Selected Outputs", "clear-selected");
    g_assert_nonnull(labelled(current, "Cell 4 · Also clears execution count"));
    g_assert_nonnull(labelled(selected, "Code cells 3, 4 · Also clears execution counts"));
    GtkListBox *list = GTK_LIST_BOX(gtk_widget_get_parent(current));
    gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(current));
    g_signal_emit_by_name(entry, "activate");
    g_assert_true(gtk_widget_get_mapped(entry));
    g_assert_true(gtk_widget_grab_focus(current));
    gtk_editable_set_text(GTK_EDITABLE(entry), "outputs");
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), entry));
    g_assert_null(gtk_list_box_get_selected_row(list));
    g_signal_emit_by_name(entry, "activate");
    gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(current));
    g_assert_true(gtk_widget_grab_focus(current));
    ioc_window_enable(w, "clear", FALSE);
    g_assert_false(gtk_widget_is_sensitive(current));
    g_assert_null(gtk_list_box_get_selected_row(list));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), entry));
    gtk_widget_activate(current);
    g_assert_true(gtk_widget_get_mapped(entry));
    ioc_window_update(w);
    g_assert_true(gtk_widget_is_sensitive(current));
    g_signal_emit_by_name(entry, "activate");
    g_assert_false(ioc_notebook_is_dirty(w->book));

    /* Changing membership without moving the active cell invalidates the old choice. */
    gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(selected));
    g_assert_true(gtk_widget_grab_focus(selected));
    ioc_editor_select_range(w, 3, 3);
    g_assert_false(gtk_widget_get_mapped(entry));
    gtk_widget_activate(selected);
    check_result(w, 3, 1, 2);
    ioc_editor_select_range(w, 1, 3);
    entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "clear current");
    g_assert_true(gtk_widget_activate(command_row(entry, "Clear Current Cell Outputs", "clear")));
    WAIT_UNTIL(!gtk_widget_get_mapped(entry));
    check_result(w, 2, 1, 1);
    check_result(w, 3, 0, 0);
    check_result(w, 6, 1, 3);
    g_assert_true(ioc_notebook_is_dirty(w->book));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean drafts_on(IocWindow *w)
{
    g_autoptr(GVariant) state = g_action_group_get_action_state(G_ACTION_GROUP(w), "drafts");
    return g_variant_get_boolean(state);
}

static char *draft_record(const char *root)
{
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    g_assert_nonnull(dir);
    const char *id = g_dir_read_name(dir);
    return id ? g_build_filename(root, id, "record", NULL) : NULL;
}

static void command_drafts(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-commands-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *root = g_build_filename(dir, "iocaste-drafts", NULL);
    g_autoptr(IocDraftStore) store = ioc_draft_store_open_for_test(dir, NULL);
    g_assert_nonnull(store);
    IocWindow *w = open_book();
    ioc_recovery_start(app, store);
    WAIT_UNTIL(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "drafts"));
    g_assert_true(drafts_on(w));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, 1)));
    gtk_text_buffer_insert_at_cursor(buffer, "draft only", -1);
    g_autofree char *record = NULL;
    WAIT_UNTIL((record = draft_record(root)) != NULL);
    WAIT_UNTIL(g_file_test(record, G_FILE_TEST_IS_REGULAR));

    GtkWidget *entry = palette(w);
    gtk_editable_set_text(GTK_EDITABLE(entry), "recovery");
    GtkWidget *row = command_row(entry, "Toggle Recovery Drafts", "drafts");
    g_assert_true(gtk_widget_is_sensitive(row));
    g_signal_emit_by_name(entry, "activate");
    g_assert_true(drafts_on(w));
    g_assert_true(g_file_test(record, G_FILE_TEST_IS_REGULAR));
    g_assert_true(gtk_widget_get_mapped(entry));
    g_assert_false(gtk_list_box_row_is_selected(GTK_LIST_BOX_ROW(row)));

    g_assert_true(gtk_widget_activate(row));
    g_assert_false(drafts_on(w));
    WAIT_UNTIL(ioc_recovery_can_reuse(w));
    g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
    g_assert_true(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_object_set_data(G_OBJECT(app), "draft-store", NULL);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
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
    g_assert_cmpstr(adw_alert_dialog_get_default_response(ADW_ALERT_DIALOG(dialog)), ==, "cancel");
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

typedef struct {
    GOutputStream *input;
    guint released;
} Keyboard;

static void released(GtkEventControllerKey *controller, guint key, guint code, GdkModifierType state, Keyboard *keys)
{
    (void)controller;
    (void)code;
    (void)state;
    keys->released = key;
}

static void send_key(Keyboard *keys, guint key, GdkModifierType state)
{
    /* control-pointer accepts the Broadway keysym as a single UTF-8 character. */
    char text[7] = { 0 };
    g_unichar_to_utf8(key, text);
    keys->released = 0;
    g_assert_true(g_output_stream_printf(keys->input, NULL, NULL, NULL, "%s 1 1 %u\n", text, state));
    WAIT_UNTIL(keys->released == key);
}

/* First surface on a fresh private display only:
 * IOC_CELL_POINTER=1 build/broadway build/test-cell-menu -p /commands/keys */
static void command_keys(void)
{
    IocWindow *w = show_book(ioc_notebook_open("docs/report.ipynb", NULL));
    g_autofree char *tool = test_tool("control-pointer");
    g_autoptr(GSubprocess) driver = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE, NULL, tool, NULL);
    g_assert_nonnull(driver);
    Keyboard keys = { .input = g_subprocess_get_stdin_pipe(driver) };
    GtkWidget *popup = gtk_widget_get_ancestor(palette(w), GTK_TYPE_POPOVER);
    gtk_popover_popdown(GTK_POPOVER(popup));
    GtkWidget *targets[] = { GTK_WIDGET(w), popup };
    for (guint i = 0; i < G_N_ELEMENTS(targets); i++) {
        GtkEventController *controller = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(controller, GTK_PHASE_CAPTURE);
        g_signal_connect(controller, "key-released", G_CALLBACK(released), &keys);
        gtk_widget_add_controller(targets[i], controller);
    }
    for (guint anchor = 1; anchor <= 3; anchor++) {
        g_test_message("Start at cell %u", anchor + 1);
        ioc_editor_focus(w, anchor);
        if (anchor != 2) {
            guint arrow = anchor == 1 ? GDK_KEY_Down : GDK_KEY_Up;
            send_key(&keys, arrow, GDK_ALT_MASK | GDK_SHIFT_MASK);
            send_key(&keys, arrow, GDK_ALT_MASK | GDK_SHIFT_MASK);
        }
        g_assert_cmpuint(w->anchor, ==, anchor);
        g_assert_cmpuint(w->selected, ==, 4 - anchor);
        send_key(&keys, GDK_KEY_P, GDK_CONTROL_MASK | GDK_SHIFT_MASK);
        GtkWidget *entry = command_entry(w);
        for (const char *p = "output"; *p; p++)
            send_key(&keys, *p, 0);
        g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "output");
        send_key(&keys, GDK_KEY_Return, 0);
        g_assert_false(ioc_notebook_is_dirty(w->book));
        if (anchor == 2) {
            AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
            g_assert_nonnull(dialog);
            g_assert_cmpstr(adw_dialog_get_title(dialog), ==, "Output Options");
            adw_dialog_close(dialog);
            WAIT_UNTIL(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "commands"));
            continue;
        }
        g_assert_true(gtk_widget_get_mapped(entry));
        send_key(&keys, GDK_KEY_Down, 0);
        GtkWidget *row = anchor == 1 ? command_row(entry, "Clear Current Cell Outputs", "clear") :
                                      command_row(entry, "Clear Selected Outputs", "clear-selected");
        g_assert_true(gtk_widget_is_focus(row));
        if (anchor == 1) {
            send_key(&keys, GDK_KEY_s, 0);
            g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "outputs");
            send_key(&keys, GDK_KEY_Return, 0);
            send_key(&keys, GDK_KEY_Down, 0);
            g_assert_true(gtk_widget_is_focus(row));
            ioc_window_enable(w, "clear", FALSE);
            send_key(&keys, GDK_KEY_Return, 0);
            g_assert_true(gtk_widget_get_mapped(entry));
            g_assert_false(ioc_notebook_is_dirty(w->book));
            ioc_window_update(w);
            send_key(&keys, GDK_KEY_Return, 0);
            g_assert_true(gtk_widget_get_mapped(entry));
            send_key(&keys, GDK_KEY_Up, 0);
            g_assert_true(gtk_widget_is_focus(command_row(entry, "Clear All Outputs…", "clear-all")));
            send_key(&keys, GDK_KEY_Escape, 0);
            g_assert_false(ioc_notebook_is_dirty(w->book));
        } else {
            send_key(&keys, GDK_KEY_Return, 0);
            check_result(w, 2, 0, 0);
            check_result(w, 3, 0, 0);
            check_result(w, 6, 1, 3);
        }
        g_assert_false(gtk_widget_get_mapped(entry));
        g_assert_cmpint(w->phase, ==, IOC_OFF);
    }
    g_assert_true(g_output_stream_close(keys.input, NULL, NULL));
    g_assert_true(g_subprocess_wait_check(driver, NULL, NULL));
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
    /* Viewerless Broadway can report duplicate frame timings for popovers. */
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    g_test_add_func("/cell-menu/actions", actions);
    g_test_add_func("/cell-menu/selection", selection);
    g_test_add_func("/cell-menu/source", source);
    g_test_add_func("/cell-menu/safe-areas", safe_areas);
    g_test_add_func("/cell-menu/margins", margins);
    g_test_add_func("/cell-menu/hover-scope", hover_scope);
    g_test_add_func("/cell-menu/reading", reading);
    g_test_add_func("/cell-menu/presentation", presentation);
    g_test_add_func("/cell-menu/markers", markers);
    g_test_add_func("/cell-menu/marker-layout", marker_layout);
    g_test_add_func("/cell-menu/lifetime", lifetime);
    g_test_add_func("/commands/search", command_search);
    g_test_add_func("/commands/phrases", command_phrases);
    g_test_add_func("/commands/output", command_output);
    g_test_add_func("/commands/choice", command_choice);
    g_test_add_func("/commands/drafts", command_drafts);
    if (g_getenv("IOC_CELL_POINTER"))
        g_test_add_func("/commands/keys", command_keys);
    g_test_add_func("/commands/activation", command_activation);
    g_test_add_func("/commands/refine", command_refine);
    return g_test_run();
}
