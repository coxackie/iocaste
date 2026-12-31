#include "quick-bar.h"
#include "cell-menu.h"

/* The bar lives in the gap, not on the editor or its results. One overlay
 * follows the hovered card without changing any card's size or tab order. */
static const struct {
    const char *icon, *label, *tip, *action, *kind;
} actions[] = {
    { NULL, "+ Code", "Insert Code Cell Below", "insert", "code" },
    { NULL, "+ Markdown", "Insert Markdown Cell Below", "insert", "markdown" },
    { "edit-copy-symbolic", NULL, "Duplicate Cell", "duplicate", NULL },
    { "go-up-symbolic", NULL, "Move Up", "move-up", NULL },
    { "go-down-symbolic", NULL, "Move Down", "move-down", NULL },
    { "view-more-symbolic", NULL, "Cell Actions (Ctrl+F10)", NULL, NULL },
    { "user-trash-symbolic", NULL, "Delete Cell", "delete", NULL },
};

void ioc_quick_bar_clear(IocWindow *self)
{
    if (!self->hover_card)
        return;
    GtkWidget *old = g_steal_pointer(&self->hover_card);
    gtk_widget_remove_css_class(old, "cell-hover");
    gtk_widget_set_visible(self->quick_bar, FALSE);
}

static gboolean hovered(IocWindow *self, guint *index)
{
    return self->rows && self->hover_card && gtk_widget_get_mapped(self->hover_card) &&
           g_ptr_array_find(self->rows, self->hover_card, index);
}

static void set_tip(GtkWidget *button, const char *tip)
{
    if (g_strcmp0(gtk_widget_get_tooltip_text(button), tip) == 0)
        return;
    gtk_widget_set_tooltip_text(button, tip);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
}

void ioc_quick_bar_update(IocWindow *self, gboolean ready)
{
    if (!self->hover_card)
        return;
    guint index;
    if (!ready || self->reading || !hovered(self, &index)) {
        ioc_quick_bar_clear(self);
        return;
    }
    gboolean selected = gtk_bitset_contains(self->selection, index);
    guint count = selected ? gtk_bitset_get_size(self->selection) : 1;
    for (GtkWidget *child = gtk_widget_get_first_child(self->quick_bar); child;
         child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_BUTTON(child))
            continue;
        guint i = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(child), "quick-action"));
        const char *name = actions[i].action;
        gboolean deleting = g_strcmp0(name, "delete") == 0;
        gboolean enabled = TRUE;
        if (selected && name)
            enabled = g_action_group_get_action_enabled(G_ACTION_GROUP(self), name);
        else if (g_strcmp0(name, "move-up") == 0)
            enabled = index > 0;
        else if (g_strcmp0(name, "move-down") == 0)
            enabled = index + 1 < ioc_notebook_count(self->book);
        else if (deleting)
            enabled = ioc_cell_deletable(ioc_notebook_cell(self->book, index)) &&
                      !ioc_execution_pending(self, self->hover_card);
        if (deleting || g_strcmp0(name, "duplicate") == 0) {
            char tip[48];
            if (count > 1)
                g_snprintf(tip, sizeof tip, "%s %u Cells", deleting ? "Delete" : "Duplicate", count);
            set_tip(child, count > 1 ? tip : actions[i].tip);
        }
        gtk_widget_set_sensitive(child, enabled);
    }
}

static void clicked(GtkWidget *button, IocWindow *self)
{
    guint index;
    if (self->reading || !hovered(self, &index) || !gtk_widget_is_sensitive(button) ||
        !g_action_group_get_action_enabled(G_ACTION_GROUP(self), "cell-actions"))
        return;
    guint i = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "quick-action"));
    if (!actions[i].action) {
        ioc_cell_menu_popup(self, self->hover_card, button, gtk_widget_get_width(button) / 2., 0);
        return;
    }
    GtkWidget *card = self->hover_card;
    ioc_editor_context(self, index);
    if (self->selected != index || index >= self->rows->len || g_ptr_array_index(self->rows, index) != card)
        return;
    GVariant *value = actions[i].kind ? g_variant_new_string(actions[i].kind) : NULL;
    g_action_group_activate_action(G_ACTION_GROUP(self), actions[i].action, value);
}

static gboolean position(GtkOverlay *overlay, GtkWidget *bar, GdkRectangle *rect, IocWindow *self)
{
    graphene_rect_t bounds;
    if (!self->hover_card || !gtk_widget_compute_bounds(self->hover_card, GTK_WIDGET(overlay), &bounds))
        return FALSE;
    gtk_widget_measure(bar, GTK_ORIENTATION_HORIZONTAL, -1, NULL, &rect->width, NULL, NULL);
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, rect->width, NULL, &rect->height, NULL, NULL);
    rect->x = bounds.origin.x + 6;
    if (gtk_widget_get_direction(bar) != GTK_TEXT_DIR_RTL)
        rect->x += bounds.size.width - rect->width - 12;
    double gap = gtk_box_get_spacing(self->column) * (self->zoom / 100.);
    rect->y = bounds.origin.y + bounds.size.height + (gap - rect->height) / 2;
    return TRUE;
}

static void motion(GtkEventControllerMotion *controller, double x, double y, IocWindow *self)
{
    if (self->reading || !self->rows || !g_action_group_get_action_enabled(G_ACTION_GROUP(self), "cell-actions") ||
        (gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(controller)) & GDK_BUTTON1_MASK))
        return;
    GtkWidget *parent = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
    GtkWidget *hit = gtk_widget_pick(parent, x, y, GTK_PICK_INSENSITIVE);
    if (hit && (hit == self->quick_bar || gtk_widget_is_ancestor(hit, self->quick_bar)))
        return;
    /* The entire gap belongs to the cell above, including the short path
     * between its bottom edge and a button. */
    GtkWidget *column = GTK_WIDGET(self->column);
    if (hit == column || hit == gtk_widget_get_parent(column)) {
        double gap = gtk_box_get_spacing(self->column) * (self->zoom / 100.);
        /* At low zoom a card can be shorter than the gap. */
        graphene_rect_t r;
        if (self->hover_card && gtk_widget_compute_bounds(self->hover_card, parent, &r) &&
            x >= r.origin.x && x < r.origin.x + r.size.width &&
            y >= r.origin.y + r.size.height && y < r.origin.y + r.size.height + gap)
            return;
        hit = gtk_widget_pick(parent, x, y - gap, GTK_PICK_INSENSITIVE);
    }
    while (hit && gtk_widget_get_parent(hit) != column)
        hit = gtk_widget_get_parent(hit);
    if (hit && hit != self->empty)
        hit = gtk_widget_get_last_child(hit);
    if (hit == self->hover_card)
        return;
    ioc_quick_bar_clear(self);
    if (!hit || !gtk_widget_has_css_class(hit, "notebook-cell"))
        return;
    self->hover_card = hit;
    gtk_widget_add_css_class(hit, "cell-hover");
    gtk_widget_set_visible(self->quick_bar, TRUE);
    ioc_quick_bar_update(self, TRUE);
}

void ioc_quick_bar_layout(IocWindow *self)
{
    /* The floating bar stays at toolbar scale, even after the last card. */
    int gap = self->reading ? 12 : (30 * 100 + self->zoom - 1) / self->zoom;
    gtk_box_set_spacing(self->column, gap);
    gtk_widget_set_margin_bottom(GTK_WIDGET(self->column), self->reading ? 12 : gap + 12);
}

GtkWidget *ioc_quick_bar_wrap(IocWindow *self)
{
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), self->page);
    GtkWidget *bar = self->quick_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_widget_add_css_class(bar, "card");
    gtk_widget_add_css_class(bar, "cell-quick-bar");
    for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
        GtkWidget *button = actions[i].icon ? gtk_button_new_from_icon_name(actions[i].icon)
                                            : gtk_button_new_with_label(actions[i].label);
        gtk_widget_add_css_class(button, "flat");
        gtk_widget_set_focusable(button, FALSE);
        if (g_strcmp0(actions[i].action, "delete") == 0) {
            gtk_box_append(GTK_BOX(bar), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
            gtk_widget_add_css_class(button, "cell-delete");
        }
        set_tip(button, actions[i].tip);
        g_object_set_data(G_OBJECT(button), "quick-action", GUINT_TO_POINTER(i));
        g_signal_connect_object(button, "clicked", G_CALLBACK(clicked), self, 0);
        gtk_box_append(GTK_BOX(bar), button);
    }
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), bar);
    ioc_quick_bar_layout(self);
    gtk_widget_set_visible(bar, FALSE);
    g_signal_connect_object(overlay, "get-child-position", G_CALLBACK(position), self, 0);
    GtkEventController *hover = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(hover, GTK_PHASE_CAPTURE);
    g_signal_connect_object(hover, "enter", G_CALLBACK(motion), self, 0);
    g_signal_connect_object(hover, "motion", G_CALLBACK(motion), self, 0);
    g_signal_connect_object(hover, "leave", G_CALLBACK(ioc_quick_bar_clear), self, G_CONNECT_SWAPPED);
    gtk_widget_add_controller(overlay, hover);
    return overlay;
}
