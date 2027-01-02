#include "window.h"
#include "deck.h"
#include "image.h"
#include "markdown.h"
#include "mesh.h"
#include "outline.h"
#include "results.h"
#include "slide-settings.h"
#include "viewer.h"

#include <string.h>

typedef struct {
    IocNotebook *book;
    guint *levels, depth;
    IocDeck *deck;
    guint current, displayed;  /* Requested and mounted steps, not slide numbers. */
    guint staged, staged_end, next, pending, unsettled, placement;
    gboolean ready, reverse, position;
    double *offsets, top, bottom;
    GtkWidget **rows;  /* Borrowed, indexed by deck item in the mounted and staged slides only. */
    GtkWindow *window;
    GtkStack *stack;
    GtkWidget *blank, *previous, *forward, *above, *below;
    GtkWidget *page, *toolbar, *smaller, *reset, *larger;
    guint automatic, zoom;  /* Zero zoom follows the presentation surface. */
    GtkScrolledWindow *scroll;
    AdwClamp *clamp;
    GtkBox *incoming;  /* Owned, detached until plots, images and formulas settle. */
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

static void clear_deck(Slides *s)
{
    discard(s);
    ioc_deck_free(s->deck);
    g_free(s->rows);
    g_free(s->offsets);
}

static void slides_free(gpointer data)
{
    Slides *s = data;
    g_clear_handle_id(&s->placement, g_source_remove);
    clear_deck(s);
    ioc_notebook_free(s->book);
    g_free(s->levels);
    g_free(s);
}

/* Don't mount the interactive data browser on a slide. Show a complete
 * small grid or use the producer's alternative, never a sampled dataset. */
static GtkWidget *grid(const IocTable *table)
{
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

/* Keep only the parsed alternative until the image or formula resolves.
 * A later texture eviction must not replace an already selected picture. */
static void grid_fallback(AdwClamp *slot, GParamSpec *spec, gpointer data)
{
    (void)spec;
    (void)data;
    g_autoptr(IocTable) table = g_object_steal_data(G_OBJECT(slot), "slide-table");
    if (table && ioc_result_is_text(adw_clamp_get_child(slot)))
        adw_clamp_set_child(slot, grid(table));
}

static void append_source(GtkBox *column, IocCell *cell)
{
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

static void prepared(GtkWidget *column);

/* Construction and each plot hold one count. A rejected mesh can start a
 * deferred fallback, so collect the image jobs only after the last choice. */
static void settled(GtkWidget *column)
{
    Slides *s = g_object_get_data(G_OBJECT(column), "slides");
    if (s && --s->unsettled == 0)
        ioc_image_when_ready(column, prepared);
}

static void append_outputs(Slides *s, GtkBox *column, IocCell *cell)
{
    /* Use saved alternatives, never the editor's live widget registry. */
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(cell));
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = g_ptr_array_index(blocks, i);
        const char *notice = *block->text ? NULL : "[No static preview]";
        yyjson_val *plot = yyjson_obj_get(block->data, IOC_MESH_MIME);
        IocImageMode mode = yyjson_is_obj(plot) ? IOC_IMAGE_ALTERNATIVE : IOC_IMAGE_RESULT;
        GtkWidget *view = block->data ? ioc_image_result(block, NULL, notice, mode) : NULL;
        g_autoptr(IocTable) table = ioc_table_slide(block->record);
        if (table && !view) {
            view = grid(table);
        } else if (table) {
            g_object_set_data_full(G_OBJECT(view), "slide-table", g_steal_pointer(&table), (GDestroyNotify)ioc_table_free);
            if (adw_clamp_get_child(ADW_CLAMP(view)))
                grid_fallback(ADW_CLAMP(view), NULL, NULL);
            else
                g_signal_connect(view, "notify::child", G_CALLBACK(grid_fallback), NULL);
        }
        if (!view)
            view = ioc_result_text(notice ? notice : block->text, block->spans, NULL, NULL);
        if (yyjson_is_obj(plot)) {
            s->unsettled++;
            view = ioc_viewer_slide(plot, view, GTK_WIDGET(s->incoming), settled);
        }
        gtk_box_append(column, view);
    }
    if (!blocks->len)
        gtk_box_append(column, gtk_label_new("[No static preview]"));
}

static void expose(GtkWidget *row, gboolean visible)
{
    /* Unlike :visible, child-visible changes mapping without changing GtkBox
     * measurement. Exclude the whole subtree from picking, focus and AT too. */
    gtk_widget_set_can_target(row, visible);
    gtk_widget_set_can_focus(row, visible);
    gtk_accessible_update_state(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_STATE_HIDDEN, !visible, -1);
    gtk_widget_set_child_visible(row, visible);
}

static void overflow(GtkAdjustment *adj, GtkWindow *window)
{
    Slides *s = g_object_get_data(G_OBJECT(window), "slides");
    if (s->displayed == G_MAXUINT)
        return;
    double y = gtk_adjustment_get_value(adj);
    gtk_widget_set_visible(s->above, y > s->top + 1);
    gtk_widget_set_visible(s->below, y + gtk_adjustment_get_page_size(adj) + 1 < s->bottom);
}

static void layout(GdkFrameClock *clock, GtkWindow *window)
{
    (void)clock;
    Slides *s = g_object_get_data(G_OBJECT(window), "slides");
    if (s->displayed == G_MAXUINT || !gtk_widget_get_mapped(s->page) ||
        !gtk_widget_get_width(adw_clamp_get_child(s->clamp)))
        return;  /* A second key can arrive before the first allocation. */
    const IocDeckStep *step = &s->deck->steps[s->displayed];
    const IocDeckSlide *slide = &s->deck->slides[step->slide];
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(s->scroll);
    double height = gtk_adjustment_get_page_size(adj);
    graphene_rect_t first, last;
    s->top = s->bottom = 0;
    /* Page coordinates include the zoom transform but not the scroll offset. */
    if (step->end > slide->begin && gtk_widget_compute_bounds(s->rows[slide->begin], s->page, &first) &&
        gtk_widget_compute_bounds(s->rows[step->end - 1], s->page, &last)) {
        s->top = first.origin.y;
        s->bottom = last.origin.y + last.size.height;
    }
    /* The viewport allocates the complete slide, including unrevealed rows.
     * Don't let the scrollbar or wheel lead into that reserved space. */
    double end = step->end == slide->end ? gtk_widget_get_height(s->page) : s->bottom;
    gtk_adjustment_set_upper(adj, MAX(height, end));
    double y = gtk_adjustment_get_value(adj);
    if (s->position) {
        s->position = FALSE;
        if (s->reverse && s->offsets[s->displayed] >= 0)
            y = s->offsets[s->displayed];
        else if (s->displayed == slide->begin_step)
            y = 0;
        else if (step->begin < step->end && gtk_widget_compute_bounds(s->rows[step->begin], s->page, &first))
            y = MIN(first.origin.y, MAX(y, s->bottom - height));
    }
    gtk_adjustment_set_value(adj, y);  /* Also clamp after zoom or resize. */
    overflow(adj, window);
}

/* Warm at most one batch ahead. A slide may be the entire notebook. */
#define BATCH_CELLS 8

static gboolean short_successor(Slides *s, guint slide)
{
    if (s->displayed == G_MAXUINT || slide >= s->deck->n_slides || slide != s->deck->steps[s->displayed].slide + 1)
        return FALSE;
    const IocDeckSlide *next = &s->deck->slides[slide];
    return next->end - next->begin <= BATCH_CELLS;
}

static gboolean build(gpointer data);

static void prepare(Slides *s, guint slide)
{
    discard(s);
    s->staged = slide;
    s->unsettled = 1;
    const IocDeckStep *step = &s->deck->steps[s->current];
    s->staged_end = step->slide == slide ? step->end : s->deck->steps[s->deck->slides[slide].begin_step].end;
    s->next = s->deck->slides[slide].begin;
    s->incoming = g_object_ref_sink(GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 14)));
    gtk_widget_set_valign(GTK_WIDGET(s->incoming), GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(GTK_WIDGET(s->incoming), "slide-content");
    g_object_set_data(G_OBJECT(s->incoming), "slides", s);
    s->pending = g_idle_add(build, s);
}

/* An edge rebound can overwrite a new position on the next frame. Stop
 * GTK's current motion only on explicit navigation, not during layout. */
static GtkAdjustment *interrupt_scroll(Slides *s)
{
    if (gtk_scrolled_window_get_kinetic_scrolling(s->scroll)) {
        gtk_scrolled_window_set_kinetic_scrolling(s->scroll, FALSE);
        gtk_scrolled_window_set_kinetic_scrolling(s->scroll, TRUE);
    }
    return gtk_scrolled_window_get_vadjustment(s->scroll);
}

static void display(Slides *s, gboolean mounting)
{
    const IocDeckStep *step = &s->deck->steps[s->current];
    const IocDeckSlide *slide = &s->deck->slides[step->slide];
    GtkAdjustment *adj = interrupt_scroll(s);
    if (s->displayed != G_MAXUINT)
        s->offsets[s->displayed] = gtk_adjustment_get_value(adj);
    /* New columns are detached. Set their exact reveal state before parenting,
     * even if the requested step changed while images were in flight. */
    guint old = mounting ? s->staged_end : s->deck->steps[s->displayed].end;
    for (guint i = MIN(old, step->end); i < MAX(old, step->end); i++)
        expose(s->rows[i], i < step->end);
    s->displayed = s->current;
    s->position = TRUE;
    if (mounting) {
        s->top = s->bottom = 0;
        gtk_adjustment_set_value(adj, 0);
        gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(s->scroll), 0);
        adw_clamp_set_child(s->clamp, GTK_WIDGET(s->incoming));
        discard(s);
    } else {
        layout(NULL, s->window);
    }
    g_autoptr(GString) label = g_string_new(NULL);
    g_string_printf(label, "Slide %u of %u", step->slide + 1, s->deck->n_slides);
    guint count = slide->end_step - slide->begin_step;
    if (count > 1) {
        /* Reserve the last step's digits so a reveal cannot wrap the toolbar. */
        char total[16];
        int digits = g_snprintf(total, sizeof total, "%u", count);
        g_string_append(label, " · Step ");
        gtk_label_set_width_chars(s->counter, g_utf8_strlen(label->str, -1) + 2 * digits + strlen(" of "));
        g_string_append_printf(label, "%u of %s", s->current - slide->begin_step + 1, total);
    } else {
        gtk_label_set_width_chars(s->counter, -1);
    }
    gtk_label_set_text(s->counter, label->str);
    if (gtk_stack_get_visible_child(s->stack) != s->blank && !adw_window_get_visible_dialog(ADW_WINDOW(s->window))) {
        gtk_accessible_announce(GTK_ACCESSIBLE(s->counter), label->str, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
        gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
    }
    if (!s->incoming && short_successor(s, step->slide + 1))
        prepare(s, step->slide + 1);
}

static void prepared(GtkWidget *column)
{
    Slides *s = g_object_get_data(G_OBJECT(column), "slides");
    if (!s)
        return;
    s->ready = TRUE;
    if (s->deck->steps[s->current].slide == s->staged)
        display(s, TRUE);
}

static gboolean build(gpointer data)
{
    Slides *s = data;
    /* The first prepare() precedes the initial surface and Auto zoom. */
    ioc_page_stage(s->page, GTK_WIDGET(s->incoming));
    gint64 until = g_get_monotonic_time() + 4000;
    guint end = s->deck->slides[s->staged].end;
    for (guint n = 0; s->next < end && n < BATCH_CELLS; n++) {
        const IocDeckItem *item = &s->deck->items[s->next];
        IocCell *cell = ioc_notebook_cell(s->book, item->cell);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        if (item->source)
            append_source(GTK_BOX(row), cell);
        if (item->outputs)
            append_outputs(s, GTK_BOX(row), cell);
        gtk_box_append(s->incoming, row);
        if (s->next >= s->staged_end)
            expose(row, FALSE);
        s->rows[s->next++] = row;
        if (g_get_monotonic_time() >= until)
            break;
    }
    if (s->next < end)
        return G_SOURCE_CONTINUE;
    s->pending = 0;
    settled(GTK_WIDGET(s->incoming));
    return G_SOURCE_REMOVE;
}

static void show(Slides *s, guint step, gboolean reverse)
{
    /* Rapid keys advance from the request, never from the last paint. */
    s->current = step;
    s->reverse = reverse;
    gtk_widget_set_sensitive(s->previous, step > 0);
    gtk_widget_set_sensitive(s->forward, step + 1 < s->deck->n_steps);
    guint slide = s->deck->steps[step].slide;
    if (s->displayed != G_MAXUINT && s->deck->steps[s->displayed].slide == slide) {
        if (s->incoming && !short_successor(s, s->staged))
            discard(s);
        if (s->displayed != step)
            display(s, FALSE);
    } else if (!s->incoming || s->staged != slide) {
        prepare(s, slide);
    } else if (s->ready) {
        display(s, TRUE);
    }
}

static void move(Slides *s, IocDeckMove direction)
{
    guint step = ioc_deck_move(s->deck, s->current, direction);
    if (step != s->current)
        show(s, step, direction == IOC_DECK_PREVIOUS);
    else if (direction == IOC_DECK_HOME)
        gtk_adjustment_set_value(interrupt_scroll(s), 0);
}

static void install(Slides *s, IocDeck *deck, guint cell)
{
    s->displayed = G_MAXUINT;
    /* In particular, never leave the old code on screen while rebuilding
     * a results-only projection. */
    adw_clamp_set_child(s->clamp, NULL);
    gtk_label_set_text(s->counter, "");
    gtk_widget_set_visible(s->above, FALSE);
    gtk_widget_set_visible(s->below, FALSE);
    if (deck != s->deck)
        clear_deck(s);
    s->deck = deck;
    s->rows = g_new(GtkWidget *, deck->n_items);
    s->offsets = g_new(double, deck->n_steps);
    for (guint i = 0; i < deck->n_steps; i++)
        s->offsets[i] = -1;
    show(s, deck->cell_step[cell], FALSE);
}

static void regroup(GtkDropDown *menu, GParamSpec *property, Slides *s)
{
    (void)property;
    s->depth = gtk_drop_down_get_selected(menu) + 1;
    ioc_slide_settings()->depth = s->depth;
    IocDeck *deck = ioc_deck_new(s->book, s->levels, s->depth, TRUE,
                                 s->deck->code ? IOC_DECK_CODE_AND_RESULTS : IOC_DECK_RESULTS_ONLY, NULL);
    install(s, deck, s->deck->steps[s->current].cell);
}

static void toggle_code(GtkToggleButton *button, Slides *s)
{
    gboolean code = gtk_toggle_button_get_active(button);
    if (s->deck->code == code)
        return;
    IocDeck *deck = ioc_deck_new(s->book, s->levels, s->depth, !s->deck->markers,
                                 code ? IOC_DECK_CODE_AND_RESULTS : IOC_DECK_RESULTS_ONLY, NULL);
    if (!deck) {
        gtk_toggle_button_set_active(button, s->deck->code);
        AdwDialog *dialog = adw_alert_dialog_new("Nothing to Present",
            "Results only would leave this presentation empty. Show Code is still on.");
        adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "_Close");
        adw_dialog_present(dialog, GTK_WIDGET(s->window));
        return;
    }
    install(s, deck, s->deck->steps[s->current].cell);
}

static void step(GtkButton *button, Slides *s)
{
    move(s, GTK_WIDGET(button) == s->previous ? IOC_DECK_PREVIOUS : IOC_DECK_NEXT);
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

static void apply_zoom(Slides *s)
{
    ioc_page_set_zoom(s->page, s->zoom ? s->zoom : s->automatic);
    gtk_widget_set_sensitive(s->smaller, s->zoom != 50);
    gtk_widget_set_sensitive(s->larger, s->zoom != 400);
    char label[16] = "Auto";
    if (s->zoom)
        g_snprintf(label, sizeof label, "%u%%", s->zoom);
    gtk_button_set_label(GTK_BUTTON(s->reset), label);
}

static void zoom(Slides *s, int step)
{
    int current = s->zoom ? s->zoom : s->automatic;
    guint next = step ? CLAMP(current + step, 50, 400) : 0;
    if (next == s->zoom)
        return;
    ioc_slide_settings()->zoom = s->zoom = next;
    apply_zoom(s);
    gtk_accessible_announce(GTK_ACCESSIBLE(s->scroll), gtk_button_get_label(GTK_BUTTON(s->reset)),
                            GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

static void zoom_clicked(GtkButton *button, Slides *s)
{
    zoom(s, GTK_WIDGET(button) == s->smaller ? -10 : GTK_WIDGET(button) == s->larger ? 10 : 0);
}

AdwShortcutsSection *ioc_slides_shortcuts(void)
{
    static const struct { const char *title, *keys; } items[] = {
        { "Next Step", "Right Page_Down space" },
        { "Previous Step", "Left Page_Up <Shift>space" },
        { "Previous or Next Main Slide", "<Control>Left <Control>Right" },
        { "Move Between Subslides", "<Control>Up <Control>Down" },
        { "Scroll Within a Slide", "Up Down" },
        { "First or Last Step", "Home End" },
        { "Blank to Black or White", "b w" },
        { "Zoom In or Out", "<Control>plus <Control>minus" },
        { "Automatic Slide Zoom", "<Control>0" },
        { "Focus Slide Content", "Tab" },
        { "Switch Between Slide and Toolbar", "F6" },
        { "Return to Navigation or End Presentation", "Escape" },
    };
    AdwShortcutsSection *section = adw_shortcuts_section_new("During a Presentation");
    for (guint i = 0; i < G_N_ELEMENTS(items); i++)
        adw_shortcuts_section_add(section, adw_shortcuts_item_new(items[i].title, items[i].keys));
    return section;
}

static gboolean key_pressed(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, Slides *s)
{
    (void)keys;
    (void)code;
    state &= gtk_accelerator_get_default_mod_mask();
    GtkWidget *focus = gtk_window_get_focus(s->window);
    if (adw_window_get_visible_dialog(ADW_WINDOW(s->window)) || (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER)))
        return FALSE;
    gboolean blank = gtk_stack_get_visible_child(s->stack) == s->blank;
    if (!blank && key == GDK_KEY_question && (state & ~GDK_SHIFT_MASK) == GDK_CONTROL_MASK) {
        AdwDialog *dialog = adw_shortcuts_dialog_new();
        adw_shortcuts_dialog_add(ADW_SHORTCUTS_DIALOG(dialog), ioc_slides_shortcuts());
        adw_dialog_present(dialog, GTK_WIDGET(s->window));
        return TRUE;
    }
    gboolean toolbar = focus && gtk_widget_is_ancestor(focus, s->toolbar);
    if (!blank && !state && key == GDK_KEY_F6 && !toolbar)
        return gtk_widget_child_focus(s->toolbar, GTK_DIR_TAB_FORWARD);
    if (!state && ((key == GDK_KEY_Escape && focus && gtk_widget_is_ancestor(focus, s->page)) ||
                   (toolbar && (key == GDK_KEY_Escape || key == GDK_KEY_F6)))) {
        gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
        return TRUE;
    }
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
        else if (focus && focus != GTK_WIDGET(s->scroll))
            return FALSE;
        else if (key == GDK_KEY_Left || key == GDK_KEY_Right)
            move(s, key == GDK_KEY_Left ? IOC_DECK_LEFT : IOC_DECK_RIGHT);
        else if (key == GDK_KEY_Up || key == GDK_KEY_Down)
            move(s, key == GDK_KEY_Up ? IOC_DECK_UP : IOC_DECK_DOWN);
        else
            return FALSE;
        return TRUE;
    }
    if (state && !(key == GDK_KEY_space && state == GDK_SHIFT_MASK))
        return FALSE;
    if (blank) {
        unblank(s);
    } else if (key == GDK_KEY_b || key == GDK_KEY_w) {
        gtk_widget_set_css_classes(s->blank, (const char *[]){ key == GDK_KEY_b ? "slide-black" : "slide-white", NULL });
        gtk_stack_set_visible_child(s->stack, s->blank);
    } else if (key == GDK_KEY_Tab && focus == GTK_WIDGET(s->scroll)) {
        /* From a focused GtkScrolledWindow GTK would visit the entire
         * toolbar before entering its viewport. Start in the slide. */
        return gtk_widget_child_focus(s->page, GTK_DIR_TAB_FORWARD);
    } else if (focus && focus != GTK_WIDGET(s->scroll) &&
               !(GTK_IS_GL_AREA(focus) && (key == GDK_KEY_Page_Up || key == GDK_KEY_Page_Down))) {
        return FALSE;  /* Preserve Space and arrow behavior in focused controls. */
    } else if (key == GDK_KEY_Up || key == GDK_KEY_Down) {
        /* Consume even at either edge: GTK would otherwise move focus
         * into a selectable label or the toolbar and steal the next key. */
        GtkAdjustment *adj = interrupt_scroll(s);
        double step = gtk_adjustment_get_step_increment(adj);
        gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + (key == GDK_KEY_Up ? -step : step));
    } else if (key == GDK_KEY_Home || key == GDK_KEY_End) {
        move(s, key == GDK_KEY_Home ? IOC_DECK_HOME : IOC_DECK_END);
    } else if (key == GDK_KEY_Left || key == GDK_KEY_Page_Up || (key == GDK_KEY_space && state)) {
        move(s, IOC_DECK_PREVIOUS);
    } else if (key == GDK_KEY_Right || key == GDK_KEY_Page_Down || key == GDK_KEY_space) {
        move(s, IOC_DECK_NEXT);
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

static GtkWidget *hint(GtkOverlay *overlay, gboolean above)
{
    GtkWidget *icon = gtk_image_new_from_icon_name(above ? "pan-up-symbolic" : "pan-down-symbolic");
    gtk_widget_set_halign(icon, GTK_ALIGN_END);
    gtk_widget_set_valign(icon, above ? GTK_ALIGN_START : GTK_ALIGN_END);
    gtk_widget_set_margin_end(icon, 12);
    gtk_widget_set_margin_top(icon, 6);
    gtk_widget_set_margin_bottom(icon, 6);
    gtk_widget_add_css_class(icon, "dim-label");
    gtk_widget_set_can_target(icon, FALSE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(icon), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   above ? "More above" : "More below", -1);
    gtk_widget_set_visible(icon, FALSE);
    gtk_overlay_add_overlay(overlay, icon);
    return icon;
}

static void plot_focus(GtkWindow *window, GParamSpec *spec, GtkWidget *label)
{
    (void)spec;
    gtk_widget_set_visible(label, GTK_IS_GL_AREA(gtk_window_get_focus(window)));
}

static GtkWidget *controls(Slides *s)
{
    GtkWidget *bar = adw_wrap_box_new();
    g_object_set(bar, "accessible-role", GTK_ACCESSIBLE_ROLE_TOOLBAR, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(bar), GTK_ACCESSIBLE_PROPERTY_LABEL, "Presentation",
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "F6", -1);
    gtk_widget_add_css_class(bar, "toolbar");
    adw_wrap_box_set_child_spacing(ADW_WRAP_BOX(bar), 6);
    if (!s->deck->markers) {
        const char *levels[] = { "H1", "H1–2", "H1–3", "H1–4", "H1–5", "H1–6", NULL };
        GtkWidget *depth = gtk_drop_down_new_from_strings(levels);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(depth), s->depth - 1);
        gtk_widget_set_tooltip_text(depth, "Start a slide at these heading levels");
        gtk_accessible_update_property(GTK_ACCESSIBLE(depth), GTK_ACCESSIBLE_PROPERTY_LABEL, "Slide heading levels", -1);
        g_signal_connect(depth, "notify::selected", G_CALLBACK(regroup), s);
        adw_wrap_box_append(ADW_WRAP_BOX(bar), depth);
    }
    GtkWidget *code = gtk_toggle_button_new_with_label("Show Code");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(code), s->deck->code);
    gtk_widget_set_focus_on_click(code, FALSE);
    const char *tip = "On: Code and results. Off: Results only. Applies to this presentation only.";
    gtk_widget_set_tooltip_text(code, tip);
    gtk_accessible_update_property(GTK_ACCESSIBLE(code), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, tip, -1);
    g_signal_connect(code, "toggled", G_CALLBACK(toggle_code), s);
    adw_wrap_box_append(ADW_WRAP_BOX(bar), code);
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
    adw_wrap_box_append(ADW_WRAP_BOX(bar), row);
    GtkBox *nav = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    adw_wrap_box_append(ADW_WRAP_BOX(bar), GTK_WIDGET(nav));
    /* A focus hint must not wrap the toolbar and move the focused plot. */
    GtkWidget *space = gtk_overlay_new();
    gtk_widget_set_hexpand(space, TRUE);
    gtk_box_append(nav, space);
    GtkWidget *help = gtk_label_new("3D plot · Esc to return · Drag or use arrows to rotate · Home to reset");
    gtk_label_set_ellipsize(GTK_LABEL(help), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(help, "dim-label");
    gtk_widget_set_visible(help, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(space), help);
    gtk_overlay_set_clip_overlay(GTK_OVERLAY(space), help, TRUE);
    g_signal_connect_object(s->window, "notify::focus-widget", G_CALLBACK(plot_focus), help, 0);
    s->previous = button("go-previous-symbolic", "Previous Step (Page Up)");
    s->forward = button("go-next-symbolic", "Next Step (Page Down)");
    g_signal_connect(s->previous, "clicked", G_CALLBACK(step), s);
    g_signal_connect(s->forward, "clicked", G_CALLBACK(step), s);
    gtk_box_append(nav, s->previous);
    s->counter = GTK_LABEL(gtk_label_new(NULL));
    gtk_box_append(nav, GTK_WIDGET(s->counter));
    gtk_box_append(nav, s->forward);
    GtkWidget *close = button("view-restore-symbolic", "End Presentation (Escape)");
    g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_close), s->window);
    gtk_box_append(nav, close);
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

void ioc_slides_present(IocWindow *self, guint start_cell, gboolean headings)
{
    Slides *s = g_new0(Slides, 1);
    s->book = ioc_notebook_snapshot(self->book);
    guint count = ioc_notebook_count(s->book);
    s->levels = g_new(guint, count);
    for (guint i = 0; i < count; i++)
        s->levels[i] = ioc_outline_heading_level(self, i);
    s->depth = ioc_slide_settings()->depth;
    s->zoom = ioc_slide_settings()->zoom;
    g_autoptr(GError) error = NULL;
    s->deck = ioc_deck_new(s->book, s->levels, s->depth, headings, IOC_DECK_DEFAULT, &error);
    if (!s->deck) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
            ioc_window_error(self, "Nothing to Present", "No visible content in this presentation. "
                             "Presentations by headings show results without code. Hidden content stays hidden.");
        else
            ioc_window_error(self, "Cannot Present", error->message);
        slides_free(s);
        return;
    }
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
    gtk_scrolled_window_set_policy(s->scroll, GTK_POLICY_AUTOMATIC, GTK_POLICY_EXTERNAL);
    gtk_widget_set_vexpand(GTK_WIDGET(s->scroll), TRUE);
    gtk_widget_set_focusable(GTK_WIDGET(s->scroll), TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(s->scroll), GTK_ACCESSIBLE_PROPERTY_LABEL, "Slide navigation",
        GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Left and Right change steps. Up and Down scroll. F6 focuses the toolbar.", -1);
    s->clamp = ADW_CLAMP(adw_clamp_new());
    adw_clamp_set_unit(s->clamp, ADW_LENGTH_UNIT_PX);
    adw_clamp_set_maximum_size(s->clamp, 1000);
    adw_clamp_set_tightening_threshold(s->clamp, 1000);
    GtkWidget *viewport = gtk_viewport_new(NULL, NULL);
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(viewport), GTK_SCROLL_NATURAL);
    s->page = ioc_page_new(GTK_WIDGET(s->clamp), FALSE);
    gtk_viewport_set_child(GTK_VIEWPORT(viewport), s->page);
    gtk_scrolled_window_set_child(s->scroll, viewport);
    GtkOverlay *overlay = GTK_OVERLAY(gtk_overlay_new());
    gtk_overlay_set_child(overlay, GTK_WIDGET(s->scroll));
    s->above = hint(overlay, TRUE);
    s->below = hint(overlay, FALSE);
    g_signal_connect_object(gtk_scrolled_window_get_vadjustment(s->scroll), "value-changed",
                            G_CALLBACK(overflow), s->window, 0);
    gtk_box_append(GTK_BOX(body), GTK_WIDGET(overlay));
    s->toolbar = controls(s);
    gtk_box_append(GTK_BOX(body), s->toolbar);
    if (s->zoom)
        apply_zoom(s);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_name(keys, "iocaste-slides");
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(key_pressed), s);
    gtk_widget_add_controller(GTK_WIDGET(s->window), keys);
    gtk_window_set_focus(s->window, GTK_WIDGET(s->scroll));
    install(s, s->deck, start_cell);
    gtk_widget_set_opacity(GTK_WIDGET(s->stack), 0);
    g_signal_connect(s->window, "notify::fullscreened", G_CALLBACK(placed), s);
    gtk_widget_add_tick_callback(GTK_WIDGET(s->window), fullscreen, s, NULL);
    gtk_window_present(s->window);
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(s->window));
    g_signal_connect_object(surface, "notify::width", G_CALLBACK(fit_width), s->window, 0);
    g_signal_connect_object(gdk_surface_get_frame_clock(surface), "layout", G_CALLBACK(layout), s->window, G_CONNECT_AFTER);
    fit_width(surface, NULL, s->window);
}
