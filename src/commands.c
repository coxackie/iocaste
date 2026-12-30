#include "commands.h"

/* Only names and search labels live here. Shortcuts, availability and the
 * operation itself (including any confirmation) belong to the window. */
static const struct { const char *action, *title; } commands[] = {
    { "go-cell", "Go to Cell by Number…" },
    { "outline", "Notebook Outline…" },
    { "go-back", "Back to Previous Location" },
    { "go-edit", "Go to Last Edit" },
    { "go-running", "Go to Running or Queued Cell" },
    { "go-failed", "Go to Last Failed Cell" },
    { "find", "Find in Notebook…" },
    { "replace", "Replace in Sources…" },
    { "find-next", "Next Match" },
    { "find-previous", "Previous Match" },
    { "reading", "Toggle Reading Mode" },
    { "cell-numbers", "Toggle Cell Numbers" },
    { "line-numbers", "Toggle Code Line Numbers" },
    { "zoom-in", "Zoom In" },
    { "zoom-out", "Zoom Out" },
    { "zoom-reset", "Reset Zoom to 100%" },
    { "toggle-source", "Show or Hide Cell Source" },
    { "fold-section", "Fold or Unfold Section" },
    { "unfold-all", "Unfold All Sections" },
    { "previous", "Previous Cell" },
    { "next", "Next Cell" },
    { "extend-up", "Extend Selection Up" },
    { "extend-down", "Extend Selection Down" },
    { "select-cells", "Select All Cells" },
    { "cell-actions", "Cell Actions…" },
    { "insert::code", "Insert Code Below" },
    { "insert::markdown", "Insert Markdown Below" },
    { "insert::raw", "Insert Raw Cell Below" },
    { "insert-above::code", "Insert Code Above" },
    { "insert-above::markdown", "Insert Markdown Above" },
    { "insert-above::raw", "Insert Raw Cell Above" },
    { "convert::code", "Convert to Code" },
    { "convert::markdown", "Convert to Markdown" },
    { "convert::raw", "Convert to Raw" },
    { "copy-cells", "Copy Cells" },
    { "cut-cells", "Cut Cells" },
    { "paste-cells", "Paste Cells Below" },
    { "duplicate", "Duplicate Cells" },
    { "move-up", "Move Cells Up" },
    { "move-down", "Move Cells Down" },
    { "split", "Split at Cursor" },
    { "merge", "Merge Selected Cells" },
    { "delete", "Delete Cells…" },
    { "undo-cells", "Undo Cell Operation" },
    { "redo-cells", "Redo Cell Operation" },
    { "output-options", "Output Options…" },
    { "toggle-outputs", "Show or Hide Outputs" },
    { "clear", "Clear Current Cell Outputs" },
    { "clear-selected", "Clear Selected Outputs" },
    { "clear-all", "Clear All Outputs…" },
    { "run", "Run Active Cell or Preview Markdown" },
    { "run-next", "Run or Preview and Advance" },
    { "run-insert", "Run or Preview and Insert Below" },
    { "run-selected", "Run Selected Cells" },
    { "repeat-selected", "Repeat Last Run of Selected Cells" },
    { "run-section", "Run Section" },
    { "run-above", "Run Cells Above" },
    { "run-below", "Run from Here to End" },
    { "run-all", "Run All Code Cells" },
    { "restart-run-through", "Restart Kernel and Run Through This Cell…" },
    { "restart-run-all", "Restart Kernel and Run All…" },
    { "start", "Start Kernel" },
    { "interrupt", "Interrupt Kernel" },
    { "restart", "Restart Kernel" },
    { "shutdown", "Shut Down Kernel" },
    { "allow-input", "Toggle Allow Input Prompts" },
    { "history", "Kernel History…" },
    { "kernel('')", "Revert to Saved Kernel Selection" },
    { "complete", "Complete Code" },
    { "inspect", "Quick Inspection" },
    { "inspect-full", "Full Inspection" },
    { "indent-newline", "Insert Indented Newline" },
    { "new", "New Notebook" },
    { "open", "Open Notebook…" },
    { "save", "Save Notebook" },
    { "save-as", "Save As…" },
    { "export-report", "Export Report…" },
    { "export-html", "Export HTML Report With Code…" },
    { "export-html-no-code", "Export HTML Report Without Code…" },
    { "drafts", "Toggle Recovery Drafts" },
    { "shortcuts", "Keyboard Shortcuts" },
    { "about", "About Iocaste" },
    { "close", "Close Window" },
};

static void add_command(IocWindow *self, GtkListBox *list, const char *detailed, const char *title)
{
    g_autofree char *name = NULL;
    GVariant *target = NULL;
    g_action_parse_detailed_name(detailed, &name, &target, NULL);
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(self), name);
    GtkWidget *row = gtk_list_box_row_new();
    g_object_set_data_full(G_OBJECT(row), "command", g_steal_pointer(&name), g_free);
    g_object_set_data_full(G_OBJECT(row), "target", target, (GDestroyNotify)g_variant_unref);
    if (action)
        g_object_bind_property(action, "enabled", row, "sensitive", G_BINDING_SYNC_CREATE);
    else
        gtk_widget_set_sensitive(row, FALSE);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *label = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(box), label);
    g_autofree char *full = g_strconcat("win.", detailed, NULL);
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(self));
    g_auto(GStrv) keys = gtk_application_get_accels_for_action(app, full);
    if (keys[0])
        gtk_box_append(GTK_BOX(box), gtk_shortcut_label_new(keys[0]));
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_list_box_append(list, row);
}

static gboolean matches(GtkListBoxRow *row, gpointer data)
{
    const char *query = gtk_editable_get_text(data);
    return !*query || g_str_match_string(query, commands[gtk_list_box_row_get_index(row)].title, TRUE);
}

static void filter(GtkSearchEntry *entry, GtkListBox *list)
{
    /* SearchEntry captures typing even from a focused result. Return focus
     * before refiltering so Enter cannot activate a stale (even hidden) row. */
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(entry));
    GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
    if (focus && gtk_widget_is_ancestor(focus, GTK_WIDGET(list))) {
        gtk_widget_grab_focus(GTK_WIDGET(entry));
        gtk_editable_set_position(GTK_EDITABLE(entry), -1);
    }
    gtk_list_box_invalidate_filter(list);
    GtkListBoxRow *first = NULL;
    for (GtkWidget *row = gtk_widget_get_first_child(GTK_WIDGET(list)); row; row = gtk_widget_get_next_sibling(row)) {
        if (GTK_IS_LIST_BOX_ROW(row) && gtk_widget_get_child_visible(row) && gtk_widget_is_sensitive(row)) {
            first = GTK_LIST_BOX_ROW(row);
            break;
        }
    }
    gtk_list_box_select_row(list, first);
    gtk_adjustment_set_value(gtk_list_box_get_adjustment(list), 0);
}

static void activate(GtkListBox *list, GtkListBoxRow *row, IocWindow *self)
{
    GtkWidget *popup = gtk_widget_get_ancestor(GTK_WIDGET(list), GTK_TYPE_POPOVER);
    if (!popup || !gtk_widget_get_mapped(popup) || !row || !gtk_widget_get_child_visible(GTK_WIDGET(row)) ||
        !gtk_widget_is_sensitive(GTK_WIDGET(row)))
        return;
    /* Release the grab before the action opens another popup or dialog. */
    gtk_popover_popdown(GTK_POPOVER(popup));
    g_action_group_activate_action(G_ACTION_GROUP(self), g_object_get_data(G_OBJECT(row), "command"),
                                   g_object_get_data(G_OBJECT(row), "target"));
}

static void enter(GtkSearchEntry *entry, GtkListBox *list)
{
    (void)entry;
    GtkListBoxRow *row = gtk_list_box_get_selected_row(list);
    if (row)
        gtk_widget_activate(GTK_WIDGET(row));
}

static gboolean search_key(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkListBox *list)
{
    (void)keys;
    (void)code;
    if (state & gtk_accelerator_get_default_mod_mask())
        return key == GDK_KEY_Return || key == GDK_KEY_KP_Enter;
    if (key != GDK_KEY_Down && key != GDK_KEY_Up)
        return FALSE;
    GtkWidget *row = GTK_WIDGET(gtk_list_box_get_selected_row(list));
    while (row) {
        row = key == GDK_KEY_Down ? gtk_widget_get_next_sibling(row) : gtk_widget_get_prev_sibling(row);
        if (GTK_IS_LIST_BOX_ROW(row) && gtk_widget_get_child_visible(row) && gtk_widget_is_sensitive(row)) {
            gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(row));
            gtk_widget_grab_focus(row);
            break;
        }
    }
    return TRUE;
}

static void closed(GtkWidget *popup, IocWindow *self)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if (self->rows && gtk_widget_get_mapped(GTK_WIDGET(self)) &&
        g_action_group_get_action_enabled(G_ACTION_GROUP(self), "commands") &&
        (!focus || gtk_widget_is_ancestor(focus, popup)))
        ioc_editor_refocus(self);
}

static GtkPopover *create_palette(IocWindow *self)
{
    GtkPopover *popup = GTK_POPOVER(gtk_popover_new());
    /* The toolbar box owns the popup, independently of any notebook card. */
    gtk_widget_set_parent(GTK_WIDGET(popup), gtk_widget_get_parent(GTK_WIDGET(self->cell_menu)));
    gtk_popover_set_has_arrow(popup, FALSE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(popup), GTK_ACCESSIBLE_PROPERTY_LABEL, "Commands", -1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_popover_set_child(popup, box);
    GtkWidget *search = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search commands");
    gtk_accessible_update_property(GTK_ACCESSIBLE(search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search commands",
        GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Use arrow keys to choose a command, Enter to activate, Escape to close", -1);
    gtk_box_append(GTK_BOX(box), search);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_policy(scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_width(scroll, 380);
    gtk_scrolled_window_set_max_content_height(scroll, 340);
    gtk_scrolled_window_set_propagate_natural_height(scroll, TRUE);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(scroll));
    GtkListBox *list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_widget_add_css_class(GTK_WIDGET(list), "navigation-sidebar");
    gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Commands", -1);
    gtk_list_box_set_placeholder(list, gtk_label_new("No matching commands"));
    gtk_scrolled_window_set_child(scroll, GTK_WIDGET(list));
    gtk_list_box_set_adjustment(list, gtk_scrolled_window_get_vadjustment(scroll));
    for (guint i = 0; i < G_N_ELEMENTS(commands); i++)
        add_command(self, list, commands[i].action, commands[i].title);
    gtk_list_box_set_filter_func(list, matches, search, NULL);
    g_signal_connect_object(list, "row-activated", G_CALLBACK(activate), self, 0);
    g_signal_connect_object(search, "map", G_CALLBACK(filter), list, 0);
    g_signal_connect_object(search, "changed", G_CALLBACK(filter), list, 0);
    g_signal_connect_object(search, "activate", G_CALLBACK(enter), list, 0);
    g_signal_connect_object(search, "stop-search", G_CALLBACK(gtk_popover_popdown), popup, G_CONNECT_SWAPPED);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect_object(keys, "key-pressed", G_CALLBACK(search_key), list, 0);
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    gtk_widget_add_controller(GTK_WIDGET(popup), keys);
    gtk_search_entry_set_key_capture_widget(GTK_SEARCH_ENTRY(search), GTK_WIDGET(popup));
    g_signal_connect_object(popup, "closed", G_CALLBACK(closed), self, 0);
    return popup;
}

static void open_palette(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    GtkPopover *popup = g_object_get_data(G_OBJECT(self), "command-palette");
    if (!popup) {
        popup = create_palette(self);
        g_object_set_data(G_OBJECT(self), "command-palette", popup);
    }
    GtkWidget *search = gtk_widget_get_first_child(gtk_popover_get_child(popup));
    gtk_editable_set_text(GTK_EDITABLE(search), "");
    gtk_popover_popup(popup);
    gtk_widget_grab_focus(search);
}

void ioc_commands_setup(IocWindow *self)
{
    const GActionEntry actions[] = { { .name = "commands", .activate = open_palette } };
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
}

void ioc_commands_update(IocWindow *self, gboolean ready)
{
    ioc_window_enable(self, "commands", ready);
    GtkPopover *popup = g_object_get_data(G_OBJECT(self), "command-palette");
    if (!ready && popup)
        gtk_popover_popdown(popup);
}
