#include "window.h"
#include "image.h"
#include "markdown.h"
#include "outline.h"
#include "results.h"

#include <string.h>

/* Cells and heading levels are frozen together; neither navigation nor a
 * depth change consults the live window. */
typedef struct {
    guint index, level;
} Item;

typedef struct {
    IocNotebook *book;
    GArray *items, *starts;
    guint current, displayed, staged;
    guint next, pending, placement;
    gboolean ready;
    GtkWindow *window;
    GtkStack *stack;
    GtkWidget *blank, *previous, *forward;
    GtkWidget *page, *smaller, *reset, *larger;
    guint automatic, zoom;  /* Zero zoom follows the presentation surface. */
    GtkScrolledWindow *scroll;
    AdwClamp *clamp;
    GtkBox *incoming;  /* Owned, detached until the last image or formula settles. */
    GtkLabel *counter;
} Slides;

static void discard(Slides *s)
{
    g_clear_handle_id(&s->pending, g_source_remove);
    if (s->incoming) {
        g_object_set_data(G_OBJECT(s->incoming), "slides", NULL);
        g_clear_object(&s->incoming);
    }
    s->ready = FALSE;
}

static void slides_free(gpointer data)
{
    Slides *s = data;
    g_clear_handle_id(&s->placement, g_source_remove);
    discard(s);
    ioc_notebook_free(s->book);
    g_array_unref(s->items);
    g_array_unref(s->starts);
    g_free(s);
}

static gboolean has_results(IocCell *cell)
{
    return g_str_equal(ioc_cell_kind(cell), "code") && ioc_cell_output_count(cell);
}

static gboolean collect(Slides *s, IocWindow *self)
{
    for (guint i = 0; i < ioc_notebook_count(self->book); i++) {
        IocCell *cell = ioc_notebook_cell(self->book, i);
        const char *role = ioc_cell_slide_type(cell);
        if (role && (g_str_equal(role, "notes") || g_str_equal(role, "skip")))
            continue;
        if (!role || !g_str_equal(role, "-")) {
            g_autofree char *detail = g_strdup_printf(
                "Cell %u has an explicit slide break, reveal or unrecognized slideshow marker. "
                "Present by Headings only supports notes, skip and continuation markers.", i + 1);
            ioc_window_error(self, "Cannot Present by Headings", detail);
            return FALSE;
        }
        const GString *source = ioc_cell_source(cell);
        if (has_results(cell) ? ioc_cell_outputs_hidden(cell) :
            ioc_cell_source_hidden(cell) || (source && !source->len))
            continue;
        Item item = { i, ioc_outline_heading_level(self, i) };
        g_array_append_val(s->items, item);
    }
    if (!s->items->len)
        ioc_window_error(self, "Nothing to Present", "There are no visible, nonempty cells in this notebook.");
    return s->items->len != 0;
}

/* Don't mount the interactive data browser on a slide. Show a complete
 * small grid or use the producer's alternative, never a sampled dataset. */
static GtkWidget *grid(const IocBlock *block)
{
    yyjson_val *data = ioc_table_data(block->record);
    g_autoptr(IocTable) table = ioc_table_parse(data, IOC_TABLE_RESOURCE);
    if (!table)
        table = ioc_table_parse(data, IOC_TABLE_CSV);
    if (!table || (table->rows + 1) * table->columns > 256)
        return NULL;
    GtkWidget *view = gtk_grid_new();
    gtk_widget_set_halign(view, GTK_ALIGN_CENTER);
    g_object_set(view, "accessible-role", GTK_ACCESSIBLE_ROLE_TABLE, NULL);
    for (guint row = 0; row <= table->rows; row++) {
        for (guint col = 0; col < table->columns; col++) {
            const char *text = row ? ioc_table_cell(table, row - 1, col)->text : table->titles[col];
            GtkWidget *label = gtk_label_new(text ? text : "null");
            g_object_set(label, "accessible-role", row ? GTK_ACCESSIBLE_ROLE_CELL : GTK_ACCESSIBLE_ROLE_COLUMN_HEADER, NULL);
            gtk_widget_add_css_class(label, "markdown-table-cell");
            if (!row)
                gtk_widget_add_css_class(label, "heading");
            else if (!text)
                gtk_widget_add_css_class(label, "dim-label");
            gtk_grid_attach(GTK_GRID(view), label, col, row, 1, 1);
        }
    }
    /* As in Markdown, let the table scroll without forcing wrapped cells
     * to reserve the height they would need at their minimum width. */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    return scroll;
}

static void append_cell(GtkBox *column, IocCell *cell)
{
    if (has_results(cell)) {
        /* Use saved alternatives, never the editor's live widget registry. */
        g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(cell));
        for (guint i = 0; i < blocks->len; i++) {
            IocBlock *block = g_ptr_array_index(blocks, i);
            const char *notice = *block->text ? NULL : "[No static preview]";
            GtkWidget *view = block->data ? ioc_image_result(block, NULL, notice, IOC_IMAGE_RESULT) : NULL;
            if (!view && block->data)
                view = grid(block);
            if (!view)
                view = ioc_result_text(notice ? notice : block->text, block->spans, NULL, NULL);
            gtk_box_append(column, view);
        }
        if (!blocks->len)
            gtk_box_append(column, gtk_label_new("[No static preview]"));
        return;
    }
    const GString *source = ioc_cell_source(cell);
    if (!source || memchr(source->str, 0, source->len)) {
        gtk_box_append(column, gtk_label_new("[Cell cannot be displayed]"));
    } else if (g_str_equal(ioc_cell_kind(cell), "markdown")) {
        GtkWidget *preview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_box_append(column, preview);
        ioc_markdown_show(GTK_BOX(preview), cell);
    } else if (source->len > IOC_OUTPUT_PREVIEW_LIMIT) {
        gtk_box_append(column, gtk_label_new("[Source too long for a slide]"));
    } else {
        GtkWidget *text = ioc_result_text(source->str, NULL, NULL, NULL);
        gtk_widget_add_css_class(text, "markdown-code");
        gtk_box_append(column, text);
    }
}

static guint start(Slides *s, guint slide)
{
    return g_array_index(s->starts, guint, slide);
}

/* Warm at most one batch ahead. A slide may be the entire notebook. */
#define BATCH_CELLS 8

static gboolean short_successor(Slides *s, guint slide)
{
    return slide == s->displayed + 1 && slide < s->starts->len - 1 &&
           start(s, slide + 1) - start(s, slide) <= BATCH_CELLS;
}

static gboolean build(gpointer data);

static void prepare(Slides *s, guint slide)
{
    discard(s);
    s->staged = slide;
    s->next = start(s, slide);
    s->incoming = g_object_ref_sink(GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 14)));
    gtk_widget_set_valign(GTK_WIDGET(s->incoming), GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(GTK_WIDGET(s->incoming), "slide-content");
    g_object_set_data(G_OBJECT(s->incoming), "slides", s);
    s->pending = g_idle_add(build, s);
}

static void prepared(GtkWidget *column)
{
    Slides *s = g_object_get_data(G_OBJECT(column), "slides");
    if (!s)
        return;
    s->ready = TRUE;
    if (s->current != s->staged)
        return;

    guint count = s->starts->len - 1;
    s->displayed = s->current;
    adw_clamp_set_child(s->clamp, column);
    discard(s);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(s->scroll), 0);
    gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(s->scroll), 0);
    g_autofree char *label = g_strdup_printf("Slide %u of %u", s->displayed + 1, count);
    gtk_label_set_text(s->counter, label);
    if (gtk_stack_get_visible_child(s->stack) != s->blank) {
        gtk_accessible_announce(GTK_ACCESSIBLE(s->counter), label, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
        gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
    }
    if (short_successor(s, s->displayed + 1))
        prepare(s, s->displayed + 1);
}

static gboolean build(gpointer data)
{
    Slides *s = data;
    gint64 until = g_get_monotonic_time() + 4000;
    guint end = start(s, s->staged + 1);
    for (guint n = 0; s->next < end && n < BATCH_CELLS; n++) {
        Item item = g_array_index(s->items, Item, s->next++);
        append_cell(s->incoming, ioc_notebook_cell(s->book, item.index));
        if (g_get_monotonic_time() >= until)
            break;
    }
    if (s->next < end)
        return G_SOURCE_CONTINUE;
    s->pending = 0;
    ioc_image_when_ready(GTK_WIDGET(s->incoming), prepared);
    return G_SOURCE_REMOVE;
}

static void show(Slides *s, guint slide)
{
    guint count = s->starts->len - 1;  /* Last entry is the exclusive end. */
    if (slide >= count)
        return;
    /* Repeated keys navigate from the requested position, not the last
     * painted one. The visible slide and counter always change together. */
    s->current = slide;
    gtk_widget_set_sensitive(s->previous, slide > 0);
    gtk_widget_set_sensitive(s->forward, slide + 1 < count);
    if (s->displayed == slide) {
        if (s->incoming && !short_successor(s, s->staged))
            discard(s);
        gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(s->scroll), 0);
    } else if (!s->incoming || s->staged != slide) {
        prepare(s, slide);
    } else if (s->ready) {
        prepared(GTK_WIDGET(s->incoming));
    }
}

static void group(Slides *s, guint depth, guint cell)
{
    guint slide = 0;
    discard(s);
    s->displayed = G_MAXUINT;
    g_array_set_size(s->starts, 0);
    for (guint i = 0; i < s->items->len; i++) {
        Item item = g_array_index(s->items, Item, i);
        if (!i || (item.level && item.level <= depth)) {
            g_array_append_val(s->starts, i);
            if (item.index <= cell)
                slide = s->starts->len - 1;
        }
    }
    g_array_append_val(s->starts, s->items->len);
    show(s, slide);
}

static void regroup(GtkDropDown *menu, GParamSpec *property, Slides *s)
{
    (void)property;
    Item first = g_array_index(s->items, Item, start(s, s->current));
    group(s, gtk_drop_down_get_selected(menu) + 1, first.index);
}

static void step(GtkButton *button, Slides *s)
{
    show(s, GTK_WIDGET(button) == s->previous ? s->current - 1 : s->current + 1);
}

static void unblank(Slides *s)
{
    gtk_stack_set_visible_child_name(s->stack, "slides");
    gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
}

static void fit_width(GdkSurface *surface, GParamSpec *property, GtkWindow *window)
{
    (void)property;
    Slides *s = g_object_get_data(G_OBJECT(window), "slides");
    /* The 1000 px column minus padding occupies 936 of 1080 design pixels.
     * Round to 10% steps. Never fit to a slide or its scrollbar. */
    int width = gdk_surface_get_width(surface);
    s->automatic = CLAMP((width + 54) / 108 * 10, 150, 360);
    if (!s->zoom)
        ioc_page_set_zoom(s->page, s->automatic);
    g_autofree char *tip = g_strdup_printf("Automatic Slide Zoom (%u%%) · Ctrl+0", s->automatic);
    gtk_widget_set_tooltip_text(s->reset, tip);
}

static void zoom(Slides *s, int step)
{
    int current = s->zoom ? s->zoom : s->automatic;
    guint next = step ? CLAMP(current + step, 50, 400) : 0;
    if (next == s->zoom)
        return;
    s->zoom = next;
    ioc_page_set_zoom(s->page, s->zoom ? s->zoom : s->automatic);
    gtk_widget_set_sensitive(s->smaller, s->zoom != 50);
    gtk_widget_set_sensitive(s->larger, s->zoom != 400);
    char label[16] = "Auto";
    if (s->zoom)
        g_snprintf(label, sizeof label, "%u%%", s->zoom);
    gtk_button_set_label(GTK_BUTTON(s->reset), label);
    gtk_accessible_announce(GTK_ACCESSIBLE(s->scroll), label, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

static void zoom_clicked(GtkButton *button, Slides *s)
{
    zoom(s, GTK_WIDGET(button) == s->smaller ? -10 : GTK_WIDGET(button) == s->larger ? 10 : 0);
}

static gboolean key_pressed(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, Slides *s)
{
    (void)keys;
    (void)code;
    state &= gtk_accelerator_get_default_mod_mask();
    GtkWidget *focus = gtk_window_get_focus(s->window);
    if (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER))
        return FALSE;
    if ((!state && key == GDK_KEY_Escape) || (state == GDK_CONTROL_MASK && key == GDK_KEY_w)) {
        gtk_window_close(s->window);
        return TRUE;
    }
    if (state == GDK_CONTROL_MASK || (key == GDK_KEY_plus && state == (GDK_CONTROL_MASK | GDK_SHIFT_MASK))) {
        if (key == GDK_KEY_plus || key == GDK_KEY_equal || key == GDK_KEY_KP_Add)
            zoom(s, 10);
        else if (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract)
            zoom(s, -10);
        else if (key == GDK_KEY_0 || key == GDK_KEY_KP_0)
            zoom(s, 0);
        else
            return FALSE;
        return TRUE;
    }
    if (state && !(key == GDK_KEY_space && state == GDK_SHIFT_MASK))
        return FALSE;
    if (gtk_stack_get_visible_child(s->stack) == s->blank) {
        unblank(s);
    } else if (key == GDK_KEY_b || key == GDK_KEY_w) {
        gtk_widget_set_css_classes(s->blank, (const char *[]){ key == GDK_KEY_b ? "slide-black" : "slide-white", NULL });
        gtk_stack_set_visible_child(s->stack, s->blank);
    } else if (focus && focus != GTK_WIDGET(s->scroll)) {
        return FALSE;  /* Preserve Space and arrow behavior in focused controls. */
    } else if (key == GDK_KEY_Up || key == GDK_KEY_Down) {
        /* Consume even at either edge: GTK would otherwise move focus
         * into a selectable label or the toolbar and steal the next key. */
        GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(s->scroll);
        double step = gtk_adjustment_get_step_increment(adj);
        gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + (key == GDK_KEY_Up ? -step : step));
    } else if (key == GDK_KEY_Home) {
        show(s, 0);
    } else if (key == GDK_KEY_End) {
        show(s, s->starts->len - 2);
    } else if (key == GDK_KEY_Left || key == GDK_KEY_Page_Up || (key == GDK_KEY_space && state)) {
        show(s, s->current - 1);
    } else if (key == GDK_KEY_Right || key == GDK_KEY_Page_Down || key == GDK_KEY_space) {
        show(s, s->current + 1);
    } else {
        return FALSE;
    }
    return TRUE;
}

static GtkWidget *button(const char *icon, const char *label)
{
    GtkWidget *widget = gtk_button_new_from_icon_name(icon);
    gtk_widget_add_css_class(widget, "flat");
    gtk_widget_set_focus_on_click(widget, FALSE);
    gtk_widget_set_tooltip_text(widget, label);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    return widget;
}

static void overflow(GtkAdjustment *adj, GtkWidget *hint)
{
    gtk_widget_set_visible(hint, gtk_adjustment_get_upper(adj) > gtk_adjustment_get_page_size(adj) + 1);
}

static GtkWidget *controls(Slides *s)
{
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(bar, "toolbar");
    const char *levels[] = { "H1", "H1–2", "H1–3", "H1–4", "H1–5", "H1–6", NULL };
    GtkWidget *depth = gtk_drop_down_new_from_strings(levels);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(depth), 1);
    gtk_widget_set_tooltip_text(depth, "Start a slide at these heading levels");
    gtk_accessible_update_property(GTK_ACCESSIBLE(depth), GTK_ACCESSIBLE_PROPERTY_LABEL, "Slide heading levels", -1);
    g_signal_connect(depth, "notify::selected", G_CALLBACK(regroup), s);
    gtk_box_append(GTK_BOX(bar), depth);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    s->smaller = button("zoom-out-symbolic", "Zoom Out (Ctrl+−)");
    s->larger = button("zoom-in-symbolic", "Zoom In (Ctrl++)");
    s->reset = gtk_button_new_with_label("Auto");
    gtk_widget_set_focus_on_click(s->reset, FALSE);
    gtk_widget_add_css_class(s->reset, "flat");
    gtk_widget_add_css_class(s->reset, "zoom-reset");
    gtk_accessible_update_property(GTK_ACCESSIBLE(s->reset), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                   "Automatic Slide Zoom (Ctrl+0)", -1);
    gtk_box_append(GTK_BOX(row), s->smaller);
    gtk_box_append(GTK_BOX(row), s->reset);
    gtk_box_append(GTK_BOX(row), s->larger);
    for (GtkWidget *c = gtk_widget_get_first_child(row); c; c = gtk_widget_get_next_sibling(c))
        g_signal_connect(c, "clicked", G_CALLBACK(zoom_clicked), s);
    gtk_box_append(GTK_BOX(bar), row);
    GtkWidget *hint = gtk_label_new("Scroll for more");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_widget_set_visible(hint, FALSE);
    g_signal_connect_object(gtk_scrolled_window_get_vadjustment(s->scroll), "changed", G_CALLBACK(overflow), hint, 0);
    gtk_box_append(GTK_BOX(bar), hint);
    s->previous = button("go-previous-symbolic", "Previous Slide (Page Up)");
    s->forward = button("go-next-symbolic", "Next Slide (Page Down)");
    g_signal_connect(s->previous, "clicked", G_CALLBACK(step), s);
    g_signal_connect(s->forward, "clicked", G_CALLBACK(step), s);
    gtk_widget_set_hexpand(s->previous, TRUE);
    gtk_widget_set_halign(s->previous, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(bar), s->previous);
    s->counter = GTK_LABEL(gtk_label_new(NULL));
    gtk_box_append(GTK_BOX(bar), GTK_WIDGET(s->counter));
    gtk_box_append(GTK_BOX(bar), s->forward);
    GtkWidget *close = button("view-restore-symbolic", "End Presentation (Escape)");
    g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_close), s->window);
    gtk_box_append(GTK_BOX(bar), close);
    return bar;
}

static void reveal(gpointer data)
{
    Slides *s = data;
    s->placement = 0;
    gtk_widget_set_opacity(GTK_WIDGET(s->stack), 1);
}

static void placed(GtkWindow *window, GParamSpec *property, Slides *s)
{
    (void)property;
    if (s->placement && gtk_window_is_fullscreen(window)) {
        g_clear_handle_id(&s->placement, g_source_remove);
        reveal(s);
    }
}

static gboolean fullscreen(GtkWidget *window, GdkFrameClock *clock, gpointer data)
{
    (void)clock;
    Slides *s = data;
    /* Mutter needs the transient placed first. Avoid showing the initial
     * window-sized layout, but still work if fullscreen is refused. */
    if (!gtk_widget_get_width(window))
        return G_SOURCE_CONTINUE;
    s->placement = g_timeout_add_once(500, reveal, s);
    gtk_window_fullscreen(GTK_WINDOW(window));
    return G_SOURCE_REMOVE;
}

void ioc_slides_present(IocWindow *self, guint start_cell)
{
    Slides *s = g_new0(Slides, 1);
    s->items = g_array_new(FALSE, FALSE, sizeof(Item));
    s->starts = g_array_new(FALSE, FALSE, sizeof(guint));
    if (!collect(s, self)) {
        slides_free(s);
        return;
    }
    s->book = ioc_notebook_snapshot(self->book);
    s->window = GTK_WINDOW(adw_window_new());
    g_object_set_data_full(G_OBJECT(s->window), "slides", s, slides_free);
    gtk_window_set_title(s->window, "Presentation");
    gtk_window_set_transient_for(s->window, GTK_WINDOW(self));
    gtk_window_set_destroy_with_parent(s->window, TRUE);
    gtk_window_set_modal(s->window, TRUE);
    gtk_window_set_default_size(s->window, 960, 640);
    s->stack = GTK_STACK(gtk_stack_new());
    adw_window_set_content(ADW_WINDOW(s->window), GTK_WIDGET(s->stack));
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_stack_add_named(s->stack, body, "slides");
    s->blank = gtk_button_new();
    gtk_accessible_update_property(GTK_ACCESSIBLE(s->blank), GTK_ACCESSIBLE_PROPERTY_LABEL, "Resume Presentation", -1);
    g_signal_connect_swapped(s->blank, "clicked", G_CALLBACK(unblank), s);
    gtk_stack_add_named(s->stack, s->blank, "blank");
    s->scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_widget_set_vexpand(GTK_WIDGET(s->scroll), TRUE);
    gtk_widget_set_focusable(GTK_WIDGET(s->scroll), TRUE);
    s->clamp = ADW_CLAMP(adw_clamp_new());
    adw_clamp_set_unit(s->clamp, ADW_LENGTH_UNIT_PX);
    adw_clamp_set_maximum_size(s->clamp, 1000);
    adw_clamp_set_tightening_threshold(s->clamp, 1000);
    GtkWidget *viewport = gtk_viewport_new(NULL, NULL);
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(viewport), GTK_SCROLL_NATURAL);
    s->page = ioc_page_new(GTK_WIDGET(s->clamp), FALSE);
    gtk_viewport_set_child(GTK_VIEWPORT(viewport), s->page);
    gtk_scrolled_window_set_child(s->scroll, viewport);
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(s->scroll));
    gtk_box_append(GTK_BOX(body), controls(s));
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_name(keys, "iocaste-slides");
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(key_pressed), s);
    gtk_widget_add_controller(GTK_WIDGET(s->window), keys);
    gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
    group(s, 2, start_cell);
    gtk_widget_set_opacity(GTK_WIDGET(s->stack), 0);
    g_signal_connect(s->window, "notify::fullscreened", G_CALLBACK(placed), s);
    gtk_widget_add_tick_callback(GTK_WIDGET(s->window), fullscreen, s, NULL);
    gtk_window_present(s->window);
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(s->window));
    g_signal_connect_object(surface, "notify::width", G_CALLBACK(fit_width), s->window, 0);
    fit_width(surface, NULL, s->window);
}
