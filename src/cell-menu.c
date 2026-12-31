#include "cell-menu.h"

#include <gtksourceview/gtksource.h>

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

static GMenu *build_menu(gboolean reading, guint count, gboolean gaps, gboolean code, gboolean markdown)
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
        menu = build_menu(reading, count, gaps, code, markdown);
        g_object_set_data(G_OBJECT(menu), "count", GUINT_TO_POINTER(count));
        g_object_set_data_full(G_OBJECT(self), key, menu, g_object_unref);
    }
    return G_MENU_MODEL(menu);
}

static void source_menu(IocWindow *self, GtkWidget *card, gboolean reading, guint count)
{
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    if (!GTK_IS_TEXT_VIEW(input))
        return;
    GMenuModel *model = model_for(self, card, reading, count);
    GMenuModel *previous = g_object_get_data(G_OBJECT(input), "cell-actions-model");
    if (previous == model)
        return;
    if (!previous) {
        GMenuModel *original = gtk_text_view_get_extra_menu(GTK_TEXT_VIEW(input));
        if (original)
            g_object_set_data_full(G_OBJECT(input), "source-extra-menu", g_object_ref(original), g_object_unref);
    }
    /* Preserve GtkSourceView's own additions. Replace rather than mutate the
     * extra menu: GtkTextView caches the popover, including its submenu pages. */
    g_autoptr(GMenu) extra = g_menu_new();
    GMenuModel *original = g_object_get_data(G_OBJECT(input), "source-extra-menu");
    if (original)
        g_menu_append_section(extra, NULL, original);
    g_menu_append_submenu(extra, "Cell Actions", model);
    gtk_text_view_set_extra_menu(GTK_TEXT_VIEW(input), G_MENU_MODEL(extra));
    g_object_set_data(G_OBJECT(input), "cell-actions-model", model);
}

void ioc_cell_menu_focus(IocWindow *self, GtkWidget *card)
{
    /* Native menu activation can bypass both the key and pointer handlers.
     * Prepare the focused card, not every source view in a large notebook. */
    source_menu(self, card, self->reading, gtk_bitset_get_size(self->selection));
}

static void reading_changed(IocWindow *self, const char *name, GVariant *state, gpointer data)
{
    (void)name;
    (void)data;
    gboolean reading = g_variant_get_boolean(state);
    guint count = gtk_bitset_get_size(self->selection);
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *card = g_ptr_array_index(self->rows, i);
        GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
        if (g_object_get_data(G_OBJECT(input), "cell-actions-model"))
            source_menu(self, card, reading, gtk_bitset_contains(self->selection, i) ? count : 1);
    }
}

static gboolean target(IocWindow *self, GtkWidget *card)
{
    guint index;
    if (!self->rows || !gtk_widget_get_mapped(card) || gtk_widget_get_root(card) != GTK_ROOT(self) ||
        !g_action_group_get_action_enabled(G_ACTION_GROUP(self), "cell-actions") ||
        !g_ptr_array_find(self->rows, card, &index))
        return FALSE;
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

/* GTK's autohide handles outside clicks, not programmatic navigation. The
 * native text menu also contains win.* actions and must not outlive its target. */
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
    if (owner && (gtk_widget_has_css_class(owner, "notebook-cell") ||
                  g_object_get_data(G_OBJECT(owner), "cell-actions-model")))
        g_object_set_data_full(G_OBJECT(self), "active-cell-popup", g_object_ref(menu), g_object_unref);
}

void ioc_cell_menu_popup(IocWindow *self, GtkWidget *card, GtkWidget *relative_to, double x, double y)
{
    /* Focusing the card can move or hide a floating button. */
    graphene_point_t point;
    if (!gtk_widget_compute_point(relative_to, card, &GRAPHENE_POINT_INIT(x, y), &point) || !target(self, card))
        return;
    GMenuModel *model = model_for(self, card, self->reading, gtk_bitset_get_size(self->selection));
    GtkWidget *menu = gtk_popover_menu_new_from_model(model);
    gtk_widget_set_parent(menu, card);
    gtk_popover_set_has_arrow(GTK_POPOVER(menu), FALSE);
    gtk_popover_set_pointing_to(GTK_POPOVER(menu), &(GdkRectangle){ point.x, point.y, 1, 1 });
    gtk_accessible_update_property(GTK_ACCESSIBLE(menu), GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell Actions", -1);
    g_signal_connect_object(menu, "closed", G_CALLBACK(closed), self, 0);

    g_signal_connect_object(card, "unmap", G_CALLBACK(gtk_popover_popdown), menu, G_CONNECT_SWAPPED);
    gtk_popover_popup(GTK_POPOVER(menu));
}

static gboolean background(GtkWidget *card, GtkWidget *hit)
{
    /* Only bare layout and non-interactive labels. Never descend into a
     * result, even if a plot, text output or live control uses plain boxes. */
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    if (output && gtk_widget_is_ancestor(hit, output))
        return FALSE;
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    if (gtk_widget_is_ancestor(hit, input))
        return gtk_widget_get_ancestor(hit, GTK_SOURCE_TYPE_GUTTER) != NULL;
    /* The run indicator occupies part of the source gutter. */
    GtkWidget *slot = gtk_widget_get_ancestor(hit, GTK_TYPE_OVERLAY);
    GtkWidget *row = gtk_widget_get_parent(input);
    if (slot && gtk_widget_get_parent(slot) == row && gtk_widget_has_css_class(row, "source-row"))
        return TRUE;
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
    GtkWidget *card = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
    GtkWidget *hit = gtk_widget_pick(card, x, y, GTK_PICK_INSENSITIVE);
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    if (hit == input && GTK_IS_TEXT_VIEW(input)) {
        /* Capture before GtkTextView opens its own menu, but don't claim. */
        if (target(self, card))
            ioc_cell_menu_focus(self, card);
        return;
    }
    if (!hit || !background(card, hit))
        return;
    gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
    ioc_cell_menu_popup(self, card, card, x, y);
}

void ioc_cell_menu_attach(IocWindow *self, GtkWidget *card)
{
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
    g_signal_connect_object(click, "pressed", G_CALLBACK(pressed), self, 0);
    gtk_widget_add_controller(card, GTK_EVENT_CONTROLLER(click));
}

static gboolean source_key(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, IocWindow *self)
{
    (void)keys;
    (void)code;
    gboolean context = key == GDK_KEY_Menu || key == GDK_KEY_ContextMenu ||
                       (key == GDK_KEY_F10 && (state & GDK_SHIFT_MASK));
    if (context && self->rows && self->selected < self->rows->len &&
        gtk_window_get_focus(GTK_WINDOW(self)) == ioc_editor_input(self, self->selected)) {
        ioc_cell_menu_focus(self, g_ptr_array_index(self->rows, self->selected));
    }
    return FALSE;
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
    g_autoptr(GSimpleAction) action = g_simple_action_new("cell-actions", NULL);
    g_signal_connect_object(action, "activate", G_CALLBACK(keyboard), self, 0);
    /* Go to Cell has the same prerequisite: a ready window with a row. */
    GAction *go = g_action_map_lookup_action(G_ACTION_MAP(self), "go-cell");
    g_object_bind_property(go, "enabled", action, "enabled", G_BINDING_SYNC_CREATE);
    g_action_map_add_action(G_ACTION_MAP(self), G_ACTION(action));
    g_signal_connect(self, "action-state-changed::reading", G_CALLBACK(reading_changed), NULL);
    g_signal_connect(self, "notify::focus-widget", G_CALLBACK(focus_changed), NULL);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_object(keys, "key-pressed", G_CALLBACK(source_key), self, 0);
    gtk_widget_add_controller(GTK_WIDGET(self), keys);
}
