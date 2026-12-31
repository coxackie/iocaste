#include "table-view.h"
#include "html-view.h"
#include "table-actions.h"

#include <string.h>

/* Rows can outlive the widget (for example through a retained selection model).
 * They share the immutable snapshot. Only panel-bound callbacks use the widgets. */
typedef struct {
    IocTable *table;
    GtkColumnView *grid;
    GtkColumnViewColumn *columns[IOC_TABLE_MAX_COLUMNS];
    GtkLabel *detail;
    GtkTextView *value;
    GtkMenuButton *range;
    GtkSpinButton *first, *last;
    GSimpleAction *copy_value;
    guint row, column;
    gulong focus_handler;
} View;

static void free_table(gpointer data)
{
    View *v = data;
    ioc_table_free(v->table);
}

static void release(gpointer data)
{
    g_rc_box_release_full(data, free_table);
}

static View *view_of(gconstpointer object)
{
    return g_object_get_data(G_OBJECT(object), "table-view");
}

static guint ordinal(gconstpointer item)
{
    return GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "source-row"));
}

static GtkSelectionModel *rows(View *v)
{
    return gtk_column_view_get_model(v->grid);
}

static char *preview(const char *text, guint limit)
{
    const char *end = text;
    for (guint i = 0; i < limit && *end; i++)
        end = g_utf8_next_char(end);
    return *end ? g_strdup_printf("%.*s…", (int)(end - text), text) : g_memdup2(text, end - text + 1);
}

static const char *display(const IocTable *table, const IocTableCell *cell)
{
    if (!cell->text)
        return "Null";
    return !*cell->text && table->kind != IOC_TABLE_HTML ? "Empty string" : cell->text;
}

static void inspect(GtkWindow *window, GParamSpec *spec, GtkWidget *panel)
{
    (void)spec;
    GtkWidget *focus = gtk_window_get_focus(window);
    if (!focus || !gtk_widget_is_ancestor(focus, GTK_WIDGET(view_of(panel)->grid)))
        return;
    GtkWidget *label = gtk_widget_get_first_child(focus);
    guint source = GTK_IS_LABEL(label) ? GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(label), "row")) : 0;
    if (!source)
        return;
    View *v = view_of(panel);
    v->row = source - 1;
    v->column = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(label), "column"));
    const IocTableCell *cell = ioc_table_cell(v->table, v->row, v->column);
    const char *title = v->table->titles[v->column];
    if (!title)
        title = gtk_column_view_column_get_title(v->columns[v->column]);
    g_autofree char *caption = NULL;
    if (v->table->kind == IOC_TABLE_HTML)
        caption = *title ? g_strdup(title) : v->column == 0 && v->table->row_headers ?
            g_strdup("Row heading") : g_strdup_printf("Column %u", v->column + 1);
    else if (v->table->kind == IOC_TABLE_CSV)
        caption = g_strdup_printf("Source row %u · %s", source, title);
    else {
        const char *type = cell->type == IOC_TABLE_NULL ? "Null" : cell->type == IOC_TABLE_NUMBER ? "Number" :
                           cell->type == IOC_TABLE_BOOL ? "Boolean" : *cell->text ? "Text" : "Empty string";
        caption = g_strdup_printf("Source row %u · Column %u · %s · %s", source, v->column + 1, type, title);
    }
    gtk_label_set_text(v->detail, caption);
    gtk_widget_set_tooltip_text(GTK_WIDGET(v->detail), caption);
    gtk_accessible_update_property(GTK_ACCESSIBLE(v->value), GTK_ACCESSIBLE_PROPERTY_LABEL, caption, -1);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(v->value), display(v->table, cell), -1);
    g_simple_action_set_enabled(v->copy_value, cell->text != NULL);
}

/* Track the native grid-cell focus, not the text label or a display index.
 * One observer per mounted view, even for very wide tables. */
static void watch_focus(GtkWidget *panel, gpointer data)
{
    (void)data;
    View *v = view_of(panel);
    GtkRoot *root = gtk_widget_get_root(panel);
    if (gtk_widget_get_mapped(panel)) {
        v->focus_handler = g_signal_connect_object(root, "notify::focus-widget", G_CALLBACK(inspect), panel, 0);
        inspect(GTK_WINDOW(root), NULL, panel);
    } else {
        g_clear_signal_handler(&v->focus_handler, root);
    }
}

static void setup_cell(GtkListItemFactory *factory, GtkColumnViewCell *cell, gpointer data)
{
    (void)data;
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_column_view_cell_set_focusable(cell, TRUE);
    g_object_set_data(G_OBJECT(label), "column", g_object_get_data(G_OBJECT(factory), "column"));
    if (g_object_get_data(G_OBJECT(factory), "row-heading"))
        gtk_widget_add_css_class(label, "heading");
    gtk_column_view_cell_set_child(cell, label);
}

static void bind_cell(GtkListItemFactory *factory, GtkColumnViewCell *cell, GtkWidget *panel)
{
    GtkWidget *label = gtk_column_view_cell_get_child(cell);
    guint column = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(factory), "column"));
    guint row = ordinal(gtk_column_view_cell_get_item(cell));
    const IocTable *table = view_of(panel)->table;
    const IocTableCell *value = ioc_table_cell(table, row, column);
    const char *full = display(table, value);
    g_autofree char *text = preview(full, 128);
    gtk_label_set_text(GTK_LABEL(label), text);
    if (table->styles) {
        guint end = g_str_equal(text, full) ? G_MAXUINT : strlen(text) - strlen("…");
        ioc_html_style_label(GTK_LABEL(label), table->styles[row * table->columns + column], end);
    }
    const char *description = !value->text ? "JSON null" : !*value->text ? "Empty text" :
                              value->type == IOC_TABLE_TEXT ? "Text" : NULL;
    gtk_accessible_update_property(GTK_ACCESSIBLE(label), GTK_ACCESSIBLE_PROPERTY_LABEL, full,
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
    gtk_label_set_xalign(GTK_LABEL(label), value->type == IOC_TABLE_NUMBER ? 1 : 0);
    if (!value->text || !*value->text)
        gtk_widget_add_css_class(label, "dim-label");
    else
        gtk_widget_remove_css_class(label, "dim-label");
    g_object_set_data(G_OBJECT(label), "row", GUINT_TO_POINTER(row + 1));
    GtkWidget *parent = gtk_widget_get_parent(label);
    if (parent && gtk_widget_is_focus(parent))
        inspect(GTK_WINDOW(gtk_widget_get_root(parent)), NULL, panel);
}

static void unbind_cell(GtkListItemFactory *factory, GtkColumnViewCell *cell, gpointer data)
{
    (void)factory;
    (void)data;
    GtkWidget *label = gtk_column_view_cell_get_child(cell);
    g_object_set_data(G_OBJECT(label), "row", NULL);
}

/* The native row gesture can focus the first cell even when another column
 * was clicked. Move focus first, without claiming GTK's selection gesture. */
static void pressed(GtkGestureClick *click, int n, double x, double y, gpointer data)
{
    (void)n;
    (void)data;
    GtkWidget *grid = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
    GtkWidget *hit = gtk_widget_pick(grid, x, y, GTK_PICK_DEFAULT);
    for (GtkWidget *w = hit; w && w != grid; w = gtk_widget_get_parent(w)) {
        if (gtk_accessible_get_accessible_role(GTK_ACCESSIBLE(w)) == GTK_ACCESSIBLE_ROLE_GRID_CELL) {
            gtk_widget_grab_focus(w);
            break;
        }
    }
}

static void setup_row(GtkListItemFactory *factory, GtkColumnViewRow *row, gpointer data)
{
    (void)factory;
    (void)data;
    gtk_column_view_row_set_focusable(row, FALSE);
    gtk_column_view_row_set_activatable(row, FALSE);
}

/* Signed one-based column, zero restores the supplied order. */
static int compare(gconstpointer a, gconstpointer b, gpointer data)
{
    int key = GPOINTER_TO_INT(data);
    const IocTable *table = view_of(a)->table;
    const IocTableCell *left = ioc_table_cell(table, ordinal(a), ABS(key) - 1);
    const IocTableCell *right = ioc_table_cell(table, ordinal(b), ABS(key) - 1);
    return key > 0 ? ioc_table_compare(left, right) : ioc_table_compare(right, left);
}

static void order_changed(GtkColumnViewSorter *headers, GtkSorterChange change, GtkSortListModel *model)
{
    (void)change;
    /* Header clicks keep previous columns as invisible tie-breakers. Follow
     * only the displayed key; GtkSortListModel breaks ties in source order. */
    GtkColumnViewColumn *column = gtk_column_view_sorter_get_primary_sort_column(headers);
    g_autoptr(GtkCustomSorter) sorter = NULL;
    if (column) {
        int key = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(column), "sort-key"));
        if (gtk_column_view_sorter_get_primary_sort_order(headers) == GTK_SORT_DESCENDING)
            key = -key;
        sorter = gtk_custom_sorter_new(compare, GINT_TO_POINTER(key), NULL);
    }
    gtk_sort_list_model_set_sorter(model, GTK_SORTER(sorter));
}

static void sort(GSimpleAction *action, GVariant *parameter, GtkWidget *panel)
{
    (void)action;
    View *v = view_of(panel);
    int key = g_variant_get_int32(parameter);
    int n = v->table->columns;
    if (key < -n || key > n)
        return;
    GtkColumnViewColumn *column = key ? v->columns[ABS(key) - 1] : NULL;
    if (!column || gtk_column_view_column_get_sorter(column))
        gtk_column_view_sort_by_column(v->grid, column, key < 0 ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
}

/* Size once from the header and a bounded sample including both ends.
 * Recycling off-screen rows must not shift columns or undo a manual resize. */
static int column_width(View *v, guint column, const char *title, gboolean sortable)
{
    g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(GTK_WIDGET(v->grid), title);
    int width;
    pango_layout_get_pixel_size(layout, &width, NULL);
    width += sortable ? 40 : 24;  /* Header padding and sort indicator. */
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    guint samples = MIN(v->table->rows, 32u);
    for (guint i = 0; i < samples && width < 300; i++) {
        guint row = samples == 1 ? 0 : i * (v->table->rows - 1) / (samples - 1);
        const IocTableCell *cell = ioc_table_cell(v->table, row, column);
        g_autofree char *text = preview(display(v->table, cell), 128);
        pango_layout_set_text(layout, text, -1);
        int pixels;
        pango_layout_get_pixel_size(layout, &pixels, NULL);
        width = MAX(width, pixels + 24);
    }
    return CLAMP(width, 68, 300);
}

static void add_column(GtkWidget *panel, guint i, GMenu *ascending, GMenu *descending)
{
    View *v = view_of(panel);
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_object_set_data(G_OBJECT(factory), "column", GUINT_TO_POINTER(i));
    if (!i && v->table->row_headers)
        g_object_set_data(G_OBJECT(factory), "row-heading", GINT_TO_POINTER(1));
    g_signal_connect(factory, "setup", G_CALLBACK(setup_cell), NULL);
    g_signal_connect_object(factory, "bind", G_CALLBACK(bind_cell), panel, 0);
    g_signal_connect(factory, "unbind", G_CALLBACK(unbind_cell), NULL);
    const char *name = v->table->titles[i];
    g_autofree char *title = name ? preview(name, 64) : g_strdup_printf("Column %u", i + 1);
    /* HTML can supply a second heading line, but embedded newlines must
     * not grow the fixed header until it crowds out the scrolling rows. */
    char *line = strchr(title, '\n');
    if (line)
        g_strdelimit(line + 1, "\n", ' ');
    g_autoptr(GtkColumnViewColumn) column = gtk_column_view_column_new(title, factory);
    v->columns[i] = column;
    gtk_column_view_column_set_resizable(column, TRUE);
    gboolean sortable = ioc_table_sortable(v->table, i);
    gtk_column_view_column_set_fixed_width(column, column_width(v, i, title, sortable));
    if (sortable) {
        int key = i + 1;
        g_autoptr(GtkCustomSorter) sorter = gtk_custom_sorter_new(compare, GINT_TO_POINTER(key), NULL);
        gtk_column_view_column_set_sorter(column, GTK_SORTER(sorter));
        g_object_set_data(G_OBJECT(column), "sort-key", GINT_TO_POINTER(key));
        g_autofree char *short_name = preview(title, 20);
        g_autofree char *label = g_strdup_printf("%u · %s", i + 1, short_name);
        g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
        g_menu_item_set_action_and_target(item, "table.sort", "i", key);
        g_menu_append_item(ascending, item);
        g_menu_item_set_action_and_target(item, "table.sort", "i", -key);
        g_menu_append_item(descending, item);
    }
    gtk_column_view_append_column(v->grid, column);
}

static void selection_changed(GtkSelectionModel *model, guint first, guint count, GtkWidget *panel)
{
    (void)first;
    (void)count;
    g_autoptr(GtkBitset) set = gtk_selection_model_get_selection(model);
    gtk_widget_set_sensitive(GTK_WIDGET(view_of(panel)->range), !gtk_bitset_is_empty(set));
}

static char *delimited(View *v, GtkBitset *selected, char separator)
{
    guint count = gtk_bitset_get_size(selected);
    if (!count)
        return NULL;
    g_autofree guint *indices = g_new(guint, count);
    for (guint i = 0; i < count; i++) {
        g_autoptr(GObject) item = g_list_model_get_item(G_LIST_MODEL(rows(v)), gtk_bitset_get_nth(selected, i));
        indices[i] = ordinal(item);
    }
    guint first = gtk_spin_button_get_value_as_int(v->first) - 1;
    guint last = gtk_spin_button_get_value_as_int(v->last) - 1;
    return ioc_table_delimited(v->table, indices, count, first, last, separator);
}

static void copy(GSimpleAction *action, GVariant *parameter, GtkWidget *panel)
{
    (void)parameter;
    if (!gtk_widget_get_mapped(panel))
        return;
    View *v = view_of(panel);
    const char *name = g_action_get_name(G_ACTION(action));
    g_autoptr(GtkBitset) selected = gtk_selection_model_get_selection(rows(v));
    gboolean value = g_str_equal(name, "copy-value") ||
                     (g_str_equal(name, "copy") && gtk_bitset_get_size(selected) <= 1);
    g_autofree char *range = NULL;
    const char *text = NULL;
    if (value) {
        if (v->row < v->table->rows)
            text = ioc_table_cell(v->table, v->row, v->column)->text;
    } else {
        range = delimited(v, selected, g_str_equal(name, "copy-csv") ? ',' : '\t');
        text = range;
        gtk_menu_button_popdown(v->range);
    }
    if (text)
        gdk_clipboard_set_text(gtk_widget_get_clipboard(panel), text);
    const char *message = text ? (value ? "Value copied" : "Rows copied") :
        !value && !gtk_bitset_is_empty(selected) ? "Selection too large to copy" : "Nothing to copy";
    gtk_label_set_text(v->detail, message);
    gtk_accessible_announce(GTK_ACCESSIBLE(panel), message, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

static GtkWidget *button(const char *title, const char *action)
{
    GtkWidget *widget = gtk_button_new_with_label(title);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(widget), action);
    return widget;
}

static void bounds_changed(GtkSpinButton *spin, GtkWidget *panel)
{
    View *v = view_of(panel);
    if (gtk_spin_button_get_value(v->first) > gtk_spin_button_get_value(v->last))
        gtk_spin_button_set_value(spin == v->first ? v->last : v->first, gtk_spin_button_get_value(spin));
}

static GtkSpinButton *bound(GtkWidget *panel, GtkBox *box, const char *name, guint initial)
{
    GtkBox *line = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
    GtkWidget *label = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(line, label);
    GtkSpinButton *spin = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(1, view_of(panel)->table->columns, 1));
    gtk_spin_button_set_value(spin, initial);
    gtk_accessible_update_property(GTK_ACCESSIBLE(spin), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    g_signal_connect_object(spin, "value-changed", G_CALLBACK(bounds_changed), panel, 0);
    gtk_box_append(line, GTK_WIDGET(spin));
    gtk_box_append(box, GTK_WIDGET(line));
    return spin;
}

static void toolbar(GtkWidget *panel, GMenu *ascending, GMenu *descending)
{
    View *v = view_of(panel);
    GtkBox *bar = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    gtk_box_append(GTK_BOX(panel), GTK_WIDGET(bar));
    if (g_menu_model_get_n_items(G_MENU_MODEL(ascending))) {
        g_autoptr(GMenu) menu = g_menu_new();
        g_menu_append_submenu(menu, "Ascending", G_MENU_MODEL(ascending));
        g_menu_append_submenu(menu, "Descending", G_MENU_MODEL(descending));
        g_menu_append(menu, "Reset Sort", "table.sort(0)");
        GtkWidget *sort = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(sort), "Sort");
        gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(sort), G_MENU_MODEL(menu));
        gtk_box_append(bar, sort);
    }
    GtkWidget *copy_value = button("Copy Value", "table.copy-value");
    gtk_widget_set_tooltip_text(copy_value, "Ctrl+C copies this value, or multiple selected rows as TSV");
    gtk_widget_set_hexpand(copy_value, TRUE);
    gtk_box_append(bar, copy_value);
    v->range = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_label(v->range, "Copy Rows");
    gtk_widget_set_sensitive(GTK_WIDGET(v->range), FALSE);
    gtk_box_append(bar, GTK_WIDGET(v->range));
    GtkWidget *popover = gtk_popover_new();
    gtk_menu_button_set_popover(v->range, popover);
    GtkBox *box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 6));
    gtk_popover_set_child(GTK_POPOVER(popover), GTK_WIDGET(box));
    gtk_box_append(box, gtk_label_new("Selected rows in display order"));
    v->first = bound(panel, box, "First column", 1);
    v->last = bound(panel, box, "Last column", v->table->columns);
    GtkBox *buttons = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    gtk_box_set_homogeneous(buttons, TRUE);
    gtk_box_append(buttons, button("Copy TSV", "table.copy-tsv"));
    gtk_box_append(buttons, button("Copy CSV", "table.copy-csv"));
    gtk_box_append(box, GTK_WIDGET(buttons));
}

static void actions(GtkWidget *panel)
{
    View *v = view_of(panel);
    g_autoptr(GSimpleActionGroup) group = g_simple_action_group_new();
    const char *names[] = { "copy", "copy-value", "copy-tsv", "copy-csv", "sort" };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        gboolean sorting = g_str_equal(names[i], "sort");
        if (sorting && v->table->kind == IOC_TABLE_HTML)
            continue;
        g_autoptr(GSimpleAction) action = g_simple_action_new(names[i], sorting ? G_VARIANT_TYPE_INT32 : NULL);
        g_signal_connect_object(action, "activate", sorting ? G_CALLBACK(sort) : G_CALLBACK(copy), panel, 0);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
        if (g_str_equal(names[i], "copy-value")) {
            v->copy_value = action;
            g_simple_action_set_enabled(action, FALSE);
        }
    }
    gtk_widget_insert_action_group(panel, "table", G_ACTION_GROUP(group));
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys), gtk_shortcut_new(
        gtk_keyval_trigger_new(GDK_KEY_c, GDK_CONTROL_MASK), gtk_named_action_new("table.copy")));
    gtk_widget_add_controller(GTK_WIDGET(v->grid), keys);
}

static GtkWidget *note(GtkWidget *panel, const char *text)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 64);
    gtk_widget_set_tooltip_text(label, text);
    gtk_widget_add_css_class(label, "caption");
    gtk_box_append(GTK_BOX(panel), label);
    return label;
}

static gboolean short_values(const IocTable *table)
{
    for (guint i = 0; i < table->rows * table->columns; i++) {
        const char *text = table->cells[i].text;
        if (text && (strlen(text) > 24 || strpbrk(text, "\r\n\t")))
            return FALSE;
    }
    return TRUE;
}

GtkWidget *ioc_table_view_new(IocTable *table)
{
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    View *v = g_rc_box_new0(View);
    g_object_set_data_full(G_OBJECT(panel), "table-view", v, release);
    v->table = table;
    v->row = GTK_INVALID_LIST_POSITION;
    gboolean html = table->kind == IOC_TABLE_HTML;
    g_autofree char *scope = html ? g_strdup("Producer preview · May omit or format values") :
        g_strdup_printf("%u %s supplied · Data may be partial or rounded", table->rows, table->rows == 1 ? "row" : "rows");
    GtkWidget *warning = gtk_label_new(scope);
    gtk_label_set_wrap(GTK_LABEL(warning), TRUE);
    gtk_label_set_xalign(GTK_LABEL(warning), 0);
    gtk_widget_add_css_class(warning, "caption");
    gtk_box_append(GTK_BOX(panel), warning);
    if (table->caption)
        note(panel, table->caption);

    GListStore *store = g_list_store_new(G_TYPE_OBJECT);
    for (guint i = 0; i < table->rows; i++) {
        g_autoptr(GObject) row = g_object_new(G_TYPE_OBJECT, NULL);
        g_object_set_data(row, "source-row", GUINT_TO_POINTER(i));
        g_object_set_data_full(row, "table-view", g_rc_box_acquire(v), release);
        g_list_store_append(store, row);
    }
    GtkSortListModel *sorted = gtk_sort_list_model_new(G_LIST_MODEL(store), NULL);
    GtkMultiSelection *selection = gtk_multi_selection_new(G_LIST_MODEL(sorted));
    v->grid = GTK_COLUMN_VIEW(gtk_column_view_new(GTK_SELECTION_MODEL(selection)));
    gtk_widget_add_css_class(GTK_WIDGET(v->grid), "data-table");
    gtk_column_view_set_reorderable(v->grid, FALSE);
    gtk_column_view_set_tab_behavior(v->grid, GTK_LIST_TAB_CELL);
    gtk_column_view_set_show_column_separators(v->grid, TRUE);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
    g_signal_connect(click, "pressed", G_CALLBACK(pressed), NULL);
    gtk_widget_add_controller(GTK_WIDGET(v->grid), GTK_EVENT_CONTROLLER(click));
    gtk_accessible_update_property(GTK_ACCESSIBLE(v->grid), GTK_ACCESSIBLE_PROPERTY_LABEL, scope,
        GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Use arrows to inspect cells. Ctrl+C copies the value or multiple selected rows as TSV.",
        GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Control+C", -1);
    g_autoptr(GtkListItemFactory) factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(setup_row), NULL);
    gtk_column_view_set_row_factory(v->grid, factory);
    g_autoptr(GMenu) ascending = g_menu_new(), descending = g_menu_new();
    for (guint i = 0; i < table->columns; i++)
        add_column(panel, i, ascending, descending);
    g_signal_connect_object(gtk_column_view_get_sorter(v->grid), "changed", G_CALLBACK(order_changed), sorted, 0);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(scroll, "frame");
    gtk_widget_set_halign(scroll, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_max_content_width(GTK_SCROLLED_WINDOW(scroll), 880);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 360);
    /* Avoid reserving a scrollbar's minimum height for a row or two. */
    if (table->rows <= 2)
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(v->grid));
    gtk_box_append(GTK_BOX(panel), scroll);
    if (table->footer)
        note(panel, table->footer);
    v->detail = GTK_LABEL(note(panel, table->rows ? "Focus a cell to inspect its value" : "No values supplied"));
    /* The focused heading must not widen the dialog as the cursor moves. */
    gtk_label_set_max_width_chars(v->detail, 26);
    v->value = GTK_TEXT_VIEW(gtk_text_view_new());
    g_object_set(v->value, "editable", FALSE, "accepts-tab", FALSE, "wrap-mode", GTK_WRAP_CHAR,
                 "im-module", "gtk-im-context-none", "left-margin", 6, "right-margin", 6,
                 "top-margin", 4, "bottom-margin", 4, NULL);
    gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(v->value), FALSE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(v->value), GTK_ACCESSIBLE_PROPERTY_LABEL, "Full cell value", -1);
    GtkWidget *full = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(full), GTK_POLICY_NEVER,
                                   short_values(table) ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(full), GTK_WIDGET(v->value));
    gtk_box_append(GTK_BOX(panel), full);
    actions(panel);
    toolbar(panel, ascending, descending);
    g_signal_connect_object(selection, "selection-changed", G_CALLBACK(selection_changed), panel, 0);
    g_signal_connect(panel, "map", G_CALLBACK(watch_focus), NULL);
    g_signal_connect(panel, "unmap", G_CALLBACK(watch_focus), NULL);
    return panel;
}
