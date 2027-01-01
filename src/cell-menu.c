#include "cell-menu.h"

#include <gtksourceview/gtksource.h>

static const struct { const char *type, *label, *icon, *style; } roles[] = {
    { "-", "Continue", "list-remove-symbolic", "dim-label" },
    { "slide", "Slide", "go-next-symbolic", "accent" },
    { "subslide", "Subslide", "go-down-symbolic", "accent" },
    { "fragment", "Fragment", "list-add-symbolic", "accent" },
    { "notes", "Speaker notes", "document-edit-symbolic", "dim-label" },
    { "skip", "Skip", "view-conceal-symbolic", "dim-label" },
};

static GMenuModel *role_menu(IocWindow *self)
{
    return g_object_get_data(G_OBJECT(self), "slide-roles");
}

void ioc_cell_menu_selection(IocWindow *self)
{
    GMenu *section = g_object_get_data(G_OBJECT(self), "presentation-section");
    gboolean single = gtk_bitset_get_size(self->selection) == 1;
    if (single == (g_menu_model_get_n_items(G_MENU_MODEL(section)) != 0))
        return;
    if (single)
        g_menu_append_submenu(section, "Sl_ide Role", role_menu(self));
    else
        g_menu_remove_all(section);
}

static void types(GMenu *menu, const char *label, const char *action)
{
    static const struct { const char *label, *kind; } kinds[] = {
        { "_Code", "code" }, { "_Markdown", "markdown" }, { "_Raw", "raw" },
    };
    g_autoptr(GMenu) choices = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
        g_autoptr(GMenuItem) item = g_menu_item_new(kinds[i].label, NULL);
        g_menu_item_set_action_and_target(item, action, "s", kinds[i].kind);
        g_menu_append_item(choices, item);
    }
    g_menu_append_submenu(menu, label, G_MENU_MODEL(choices));
}

static void output_items(GMenu *menu)
{
    g_menu_append(menu, "Show or Hide _Outputs", "win.toggle-outputs");
    g_menu_append(menu, "Output Options…", "win.output-options");
}

static GMenu *build_menu(IocWindow *self, gboolean reading, guint count, gboolean gaps, gboolean code, gboolean markdown)
{
    GMenu *menu = g_menu_new();
    gboolean many = count > 1;
    const char *copy = many ? "_Copy Cells" : "_Copy Cell";
    if (reading) {
        g_menu_append(menu, copy, "win.copy-cells");
        if (!many) {
            g_menu_append(menu, "Show or Hide _Source", "win.toggle-source");
            if (code)
                output_items(menu);
        }
        return menu;
    }

    if (many)
        g_menu_append(menu, "_Run Selected Cells", "win.run-selected");
    else if (code || markdown)
        g_menu_append(menu, code ? "_Run Cell" : "P_review Markdown", "win.run");
    g_autoptr(GMenu) run = g_menu_new();
    g_menu_append(run, "Run Cells _Above", "win.run-above");
    g_menu_append(run, "Run from _Here to End", "win.run-below");
    g_menu_append(run, "Run _Section", "win.run-section");
    g_menu_append(run, "Repeat Last Selection", "win.repeat-selected");
    g_menu_append(run, "Restart Kernel and Run Through This Cell…", "win.restart-run-through");
    g_menu_append_submenu(menu, "Run Ran_ge", G_MENU_MODEL(run));

    g_autoptr(GMenu) insert = g_menu_new();
    types(insert, "Insert _Above", "win.insert-above");
    types(insert, "Insert _Below", "win.insert");
    if (!gaps)
        types(insert, "Con_vert To", "win.convert");
    if (count == 1)
        g_menu_append_submenu(insert, "Sl_ide Role", role_menu(self));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(insert));

    g_autoptr(GMenu) edit = g_menu_new();
    g_menu_append(edit, many ? "Cu_t Cells" : "Cu_t Cell", "win.cut-cells");
    g_menu_append(edit, copy, "win.copy-cells");
    g_menu_append(edit, "_Paste Cells Below", "win.paste-cells");
    g_autofree char *duplicate = many ? g_strdup_printf("_Duplicate %u Cells", count) : NULL;
    g_menu_append(edit, many ? duplicate : "_Duplicate Cell", "win.duplicate");
    if (!gaps) {
        g_autoptr(GMenu) move = g_menu_new();
        g_menu_append(move, "Move _Up", "win.move-up");
        g_menu_append(move, "Move _Down", "win.move-down");
        if (many)
            g_menu_append(move, "_Merge Selected Cells", "win.merge");
        else
            g_menu_append(move, "_Split at Cursor", "win.split");
        g_menu_append_submenu(edit, many ? "_Move or Merge" : "_Move or Split", G_MENU_MODEL(move));
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(edit));

    g_autoptr(GMenu) last = g_menu_new();
    if (many) {
        g_menu_append(last, "Clear Selected _Outputs", "win.clear-selected");
    } else if (code) {
        g_autoptr(GMenu) outputs = g_menu_new();
        output_items(outputs);
        g_menu_append(outputs, "_Clear Outputs", "win.clear");
        g_menu_append_submenu(last, "_Outputs", G_MENU_MODEL(outputs));
    }
    g_autofree char *remove = many ? g_strdup_printf("D_elete %u Cells…", count) : NULL;
    g_menu_append(last, many ? remove : "D_elete Cell…", "win.delete");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(last));
    return menu;
}

/* Keep one model per shape, not one per possible selection size. GTK tracks sensitivity. */
static GMenuModel *model_for(IocWindow *self, GtkWidget *card, gboolean reading, guint count)
{
    gboolean many = count > 1;
    gboolean code = g_object_get_data(G_OBJECT(card), "output") != NULL;
    gboolean markdown = g_object_get_data(G_OBJECT(card), "markdown-preview") != NULL;
    gboolean gaps = many && count !=
        gtk_bitset_get_maximum(self->selection) - gtk_bitset_get_minimum(self->selection) + 1;
    const char *key = reading ? (many ? "read-cells-menu" : code ? "read-code-menu" : "read-cell-menu") :
                      gaps ? "disjoint-menu" : many ? "cells-menu" : code ? "code-menu" :
                      markdown ? "markdown-menu" : "raw-menu";
    GMenu *menu = g_object_get_data(G_OBJECT(self), key);
    if (!menu || (!reading && many && GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(menu), "count")) != count)) {
        menu = build_menu(self, reading, count, gaps, code, markdown);
        g_object_set_data(G_OBJECT(menu), "count", GUINT_TO_POINTER(count));
        g_object_set_data_full(G_OBJECT(self), key, menu, g_object_unref);
    }
    return G_MENU_MODEL(menu);
}

static gboolean target(IocWindow *self, GtkWidget *card, gboolean single)
{
    guint index;
    if (!self->rows || !gtk_widget_get_mapped(card) || gtk_widget_get_root(card) != GTK_ROOT(self) ||
        !g_action_group_get_action_enabled(G_ACTION_GROUP(self), "cell-actions") ||
        !g_ptr_array_find(self->rows, card, &index))
        return FALSE;
    if (single && gtk_bitset_contains(self->selection, index) && gtk_bitset_get_size(self->selection) > 1)
        ioc_editor_focus(self, index);
    else
        ioc_editor_context(self, index);
    return self->selected == index && gtk_bitset_contains(self->selection, index) &&
           index < self->rows->len && g_ptr_array_index(self->rows, index) == card;
}

static void release_menu(gpointer data)
{
    GtkWidget *menu = data;
    if (gtk_widget_get_parent(menu))
        gtk_widget_unparent(menu);
    g_object_unref(menu);
}

static void closed(GtkWidget *menu, IocWindow *self)
{
    /* GtkModelButton closes before dispatching win.* through the parent. */
    g_idle_add_once(release_menu, g_object_ref(menu));
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if (focus && gtk_widget_is_ancestor(focus, menu) && self->rows && self->selected < self->rows->len) {
        GtkWidget *card = g_ptr_array_index(self->rows, self->selected);
        if (card == gtk_widget_get_parent(menu) && gtk_widget_get_mapped(card))
            ioc_editor_context(self, self->selected);
    }
}

/* GTK's autohide handles outside clicks, not programmatic navigation. */
static void focus_changed(IocWindow *self, GParamSpec *property, gpointer data)
{
    (void)property;
    (void)data;
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    GtkWidget *old = g_object_get_data(G_OBJECT(self), "active-cell-popup");
    if (old && focus && gtk_widget_is_ancestor(focus, old))
        return;
    if (old) {
        g_autoptr(GtkWidget) previous = g_object_steal_data(G_OBJECT(self), "active-cell-popup");
        /* popdown() would refocus the old text view, undoing navigation. */
        if (gtk_widget_get_mapped(previous))
            gtk_widget_set_visible(previous, FALSE);
    }
    GtkWidget *menu = focus ? gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER_MENU) : NULL;
    GtkWidget *owner = menu ? gtk_widget_get_parent(menu) : NULL;
    if (owner && gtk_widget_has_css_class(owner, "notebook-cell"))
        g_object_set_data_full(G_OBJECT(self), "active-cell-popup", g_object_ref(menu), g_object_unref);
}

static void popup(IocWindow *self, GtkWidget *card, GtkWidget *relative_to, double x, double y, gboolean marker)
{
    /* Focusing the card can move or hide a floating button. */
    graphene_point_t point;
    if (!gtk_widget_compute_point(relative_to, card, &GRAPHENE_POINT_INIT(x, y), &point) || !target(self, card, marker))
        return;
    if (marker && !g_action_group_get_action_enabled(G_ACTION_GROUP(self), "slide-role"))
        return;
    GMenuModel *model = marker ? role_menu(self) :
                        model_for(self, card, self->reading, gtk_bitset_get_size(self->selection));
    GtkWidget *menu = gtk_popover_menu_new_from_model(model);
    gtk_widget_set_parent(menu, card);
    gtk_popover_set_has_arrow(GTK_POPOVER(menu), FALSE);
    gtk_popover_set_pointing_to(GTK_POPOVER(menu), &(GdkRectangle){ point.x, point.y, 1, 1 });
    gtk_accessible_update_property(GTK_ACCESSIBLE(menu), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   marker ? "Slide Role" : "Cell Actions", -1);
    g_signal_connect_object(menu, "closed", G_CALLBACK(closed), self, 0);

    g_signal_connect_object(marker ? relative_to : card, "unmap", G_CALLBACK(gtk_popover_popdown), menu, G_CONNECT_SWAPPED);
    gtk_popover_popup(GTK_POPOVER(menu));
}

void ioc_cell_menu_popup(IocWindow *self, GtkWidget *card, GtkWidget *relative_to, double x, double y)
{
    popup(self, card, relative_to, x, y, FALSE);
}

static void marker_clicked(GtkWidget *button, GtkWidget *card)
{
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(button, IOC_TYPE_WINDOW));
    if (self && self->slide_markers && !self->reading &&
        gtk_widget_get_mapped(button) && gtk_widget_is_sensitive(button))
        popup(self, card, button, gtk_widget_get_width(button) / 2., gtk_widget_get_height(button), TRUE);
}

GtkWidget *ioc_cell_menu_marker(GtkWidget *card, GtkWidget *button, IocCell *cell, guint index)
{
    if (!button) {
        button = gtk_button_new();
        gtk_widget_set_valign(button, GTK_ALIGN_START);
        gtk_widget_set_focus_on_click(button, FALSE);
        g_signal_connect_object(button, "clicked", G_CALLBACK(marker_clicked), card, 0);
    }
    const char *type = ioc_cell_slide_type(cell);
    guint i = 0;
    while (i < G_N_ELEMENTS(roles) && g_strcmp0(type, roles[i].type))
        i++;
    gboolean valid = i < G_N_ELEMENTS(roles);
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    gboolean editable = valid && GTK_IS_TEXT_VIEW(input) && gtk_text_view_get_editable(GTK_TEXT_VIEW(input));
    const char *icon = valid ? roles[i].icon : "dialog-warning-symbolic";
    if (g_strcmp0(gtk_button_get_icon_name(GTK_BUTTON(button)), icon)) {
        gtk_button_set_icon_name(GTK_BUTTON(button), icon);
        GtkWidget *image = gtk_button_get_child(GTK_BUTTON(button));
        gtk_widget_set_css_classes(image, (const char *[]){ valid ? roles[i].style : "warning", NULL });
        const char *style = !valid ? "warning" : g_str_equal(type, "-") ? "continue" : type;
        gtk_widget_set_css_classes(button, (const char *[]){ "flat", "image-button", "slide-marker", style, NULL });
    }
    gtk_widget_set_sensitive(button, editable);
    g_autofree char *tip = g_strdup_printf("Cell %u · Slide role: %s%s", index + 1,
        valid ? roles[i].label : "Invalid marker", editable ? "" : " (read-only)");
    gtk_widget_set_tooltip_text(button, tip);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, tip,
                                   GTK_ACCESSIBLE_PROPERTY_HAS_POPUP, TRUE, -1);
    return button;
}

/* At capture time gtk_label_get_current_uri() can report the caret's link
 * instead of the pointer's. Match the rendered byte index, not the markup. */
static gboolean text_menu(GtkLabel *label, GtkWidget *column, graphene_point_t point)
{
    GtkBitset *links = g_object_get_data(G_OBJECT(label), "markdown-links");
    int start, end;
    gboolean selected = gtk_label_get_selection_bounds(label, &start, &end);
    if (!selected && !links)
        return FALSE;
    if (!gtk_widget_compute_point(column, GTK_WIDGET(label), &point, &point))
        return TRUE;
    int x, y, index;
    gtk_label_get_layout_offsets(label, &x, &y);
    if (!pango_layout_xy_to_index(gtk_label_get_layout(label), (point.x - x) * PANGO_SCALE,
                                  (point.y - y) * PANGO_SCALE, &index, NULL))
        return FALSE;
    if (links && gtk_bitset_contains(links, index))
        return TRUE;
    const char *text = gtk_label_get_text(label);
    glong offset = g_utf8_pointer_to_offset(text, text + index);
    return selected && start <= offset && offset < end;
}

static gboolean background(GtkWidget *card, GtkWidget *hit, GtkWidget *column, graphene_point_t point)
{
    /* Results can use the same labels and boxes as Markdown. */
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    if (output && (hit == output || gtk_widget_is_ancestor(hit, output)))
        return FALSE;
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    if (gtk_widget_is_ancestor(hit, input))
        return gtk_widget_get_ancestor(hit, GTK_SOURCE_TYPE_GUTTER) != NULL;
    /* The run indicator occupies part of the source gutter. */
    GtkWidget *slot = gtk_widget_get_ancestor(hit, GTK_TYPE_OVERLAY);
    GtkWidget *row = gtk_widget_get_parent(input);
    if (slot && gtk_widget_get_parent(slot) == row && gtk_widget_has_css_class(row, "source-row"))
        return TRUE;
    GtkWidget *preview = g_object_get_data(G_OBJECT(card), "markdown-preview");
    if (GTK_IS_LABEL(hit) && preview && gtk_widget_is_ancestor(hit, preview)) {
        GtkLabel *label = GTK_LABEL(hit);
        if (gtk_label_get_extra_menu(label) || text_menu(label, column, point))
            return FALSE;
        hit = gtk_widget_get_parent(hit);
        if (GTK_IS_OVERLAY(hit))
            hit = gtk_widget_get_parent(hit);
    }
    for (GtkWidget *w = hit; w != card; w = gtk_widget_get_parent(w)) {
        if (GTK_IS_BOX(w) || GTK_IS_SEPARATOR(w))
            continue;
        if (GTK_IS_LABEL(w) && !gtk_label_get_selectable(GTK_LABEL(w)) && !gtk_widget_get_focusable(w) &&
            !gtk_label_get_extra_menu(GTK_LABEL(w)))
            continue;
        return FALSE;
    }
    return TRUE;
}

static void pressed(GtkGestureClick *click, int n, double x, double y, IocWindow *self)
{
    (void)n;
    GtkWidget *column = GTK_WIDGET(self->column);
    graphene_point_t p;
    if (!gtk_widget_compute_point(self->page, column, &GRAPHENE_POINT_INIT(x, y), &p))
        return;
    /* Project side margins into the column, never across a vertical gap.
     * Include non-targetable pictures laid over inline Markdown equations. */
    int width = gtk_widget_get_width(column);
    gboolean margin = p.x < 0 || p.x >= width;
    GtkWidget *hit = gtk_widget_pick(column, margin ? width / 2. : p.x, p.y,
                                     GTK_PICK_INSENSITIVE | GTK_PICK_NON_TARGETABLE);
    GtkWidget *row = hit;
    while (row && row != column && gtk_widget_get_parent(row) != column)
        row = gtk_widget_get_parent(row);
    if (!row || row == column || row == self->empty)
        return;
    GtkWidget *card = gtk_widget_get_last_child(row);
    if (!margin && hit == g_object_get_data(G_OBJECT(card), "input") && GTK_IS_TEXT_VIEW(hit)) {
        /* Keep the cell selection in sync, but leave the editor's menu to GTK. */
        target(self, card, FALSE);
        return;
    }
    if (!margin && gtk_widget_is_ancestor(hit, card) && !background(card, hit, column, p))
        return;
    gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
    GtkWidget *marker = gtk_widget_get_first_child(row);
    if (!margin && GTK_IS_BUTTON(marker) && (hit == marker || gtk_widget_is_ancestor(hit, marker)))
        marker_clicked(marker, card);
    else
        ioc_cell_menu_popup(self, card, self->page, x, y);
}

static void keyboard(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    if (!self->rows || self->selected >= self->rows->len)
        return;
    GtkWidget *card = g_ptr_array_index(self->rows, self->selected);
    graphene_rect_t view;
    if (gtk_widget_compute_bounds(self->scroll, card, &view)) {
        double y = CLAMP(18., view.origin.y + 1, view.origin.y + view.size.height - 1);
        double x = gtk_widget_get_direction(card) == GTK_TEXT_DIR_RTL ? gtk_widget_get_width(card) - 24 : 24;
        ioc_cell_menu_popup(self, card, card, x, y);
    }
}

void ioc_cell_menu_setup(IocWindow *self)
{
    GMenu *choices = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        g_autoptr(GMenuItem) item = g_menu_item_new(roles[i].label, NULL);
        g_menu_item_set_action_and_target(item, "win.slide-role", "s", roles[i].type);
        g_menu_append_item(choices, item);
    }
    g_object_set_data_full(G_OBJECT(self), "slide-roles", choices, g_object_unref);
    GMenu *section = g_menu_new();
    g_menu_append_section(self->edit_actions, NULL, G_MENU_MODEL(section));
    g_object_set_data_full(G_OBJECT(self), "presentation-section", section, g_object_unref);

    g_autoptr(GSimpleAction) action = g_simple_action_new("cell-actions", NULL);
    g_signal_connect_object(action, "activate", G_CALLBACK(keyboard), self, 0);
    /* Go to Cell has the same prerequisite: a ready window with a row. */
    GAction *go = g_action_map_lookup_action(G_ACTION_MAP(self), "go-cell");
    g_object_bind_property(go, "enabled", action, "enabled", G_BINDING_SYNC_CREATE);
    g_action_map_add_action(G_ACTION_MAP(self), G_ACTION(action));
    g_signal_connect(self, "notify::focus-widget", G_CALLBACK(focus_changed), NULL);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
    g_signal_connect_object(click, "pressed", G_CALLBACK(pressed), self, 0);
    gtk_widget_add_controller(self->page, GTK_EVENT_CONTROLLER(click));
}
