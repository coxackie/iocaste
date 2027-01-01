#include "window.h"
#include "cell-menu.h"
#include "quick-bar.h"
#include "markdown.h"
#include "navigation.h"
#include "find.h"
#include "outline.h"

#include <gtksourceview/gtksource.h>
#include <string.h>

static GtkWidget *card_at(IocWindow *self, guint index)
{
    return index < self->rows->len ? g_ptr_array_index(self->rows, index) : NULL;
}

GtkWidget *ioc_editor_input(IocWindow *self, guint index)
{
    GtkWidget *card = card_at(self, index);
    return card ? g_object_get_data(G_OBJECT(card), "input") : NULL;
}

void ioc_editor_selection(IocWindow *self, guint *first, guint *end)
{
    if (gtk_bitset_is_empty(self->selection)) {
        *first = *end = 0;
        return;
    }
    *first = gtk_bitset_get_minimum(self->selection);
    *end = gtk_bitset_get_maximum(self->selection) + 1;
}

static void mark_cells(IocWindow *self, const GtkBitset *set)
{
    GtkBitsetIter iter;
    guint i;
    for (gboolean valid = gtk_bitset_iter_init_first(&iter, set, &i); valid;
         valid = gtk_bitset_iter_next(&iter, &i)) {
        GtkWidget *card = card_at(self, i);
        if (gtk_bitset_contains(self->selection, i))
            gtk_widget_add_css_class(card, "selected");
        else
            gtk_widget_remove_css_class(card, "selected");
    }
}

static void clear_selection(IocWindow *self)
{
    GtkWidget *active = card_at(self, self->selected);
    if (active)
        gtk_widget_remove_css_class(active, "active-cell");
    g_autoptr(GtkBitset) old = self->selection;
    self->selection = gtk_bitset_new_empty();
    mark_cells(self, old);
}

static GtkViewport *viewport(IocWindow *self)
{
    return GTK_VIEWPORT(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(self->scroll)));
}

static gboolean in_view(IocWindow *self, GtkWidget *widget, graphene_rect_t *bounds)
{
    return gtk_widget_get_mapped(widget) && gtk_widget_compute_bounds(widget, self->scroll, bounds) &&
           bounds->size.height > 0 && bounds->origin.y + bounds->size.height > 0 &&
           bounds->origin.y < gtk_widget_get_height(self->scroll);
}

static GtkWidget *first_visible(IocWindow *self, graphene_rect_t *bounds)
{
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *card = card_at(self, i);
        if (in_view(self, card, bounds))
            return card;
    }
    return NULL;
}

static void forget(IocWindow *self, GtkWidget *card)
{
    if (g_queue_remove(&self->back, card))
        g_object_set_data(G_OBJECT(card), "back-position", NULL);
    if (self->find_origin == card)
        self->find_origin = NULL;
}

typedef enum { VISIT_SELECT, VISIT_JUMP, VISIT_MATCH } Visit;

static void visit(IocWindow *self, GtkWidget *destination, Visit kind)
{
    GtkWidget *from = self->visited;
    if (kind != VISIT_MATCH)
        self->find_origin = NULL;
    if (kind == VISIT_SELECT && from == destination)
        return;

    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
    double value = gtk_adjustment_get_value(adj);
    graphene_rect_t bounds;
    /* Closing Go To can already have requested a scroll back to the editor.
     * Use what is still displayed, excluding both the last visit's frame
     * and its pending adjustment when jumping again before layout settles. */
    double offset = gtk_widget_compute_bounds(gtk_viewport_get_child(viewport(self)), self->scroll, &bounds) ?
                    -bounds.origin.y : value;
    gboolean visible = from && in_view(self, from, &bounds);
    if (from && !visible && kind != VISIT_SELECT &&
        ABS(offset - self->visit_offset) >= 1 && ABS(offset - self->visit_value) >= 1) {
        GtkWidget *top = first_visible(self, &bounds);
        if (top && (top != destination || bounds.size.height > gtk_adjustment_get_page_size(adj))) {
            from = top;
            visible = TRUE;
        }
    }
    self->visit_offset = offset;
    self->visit_value = value;
    self->visited = destination;
    if (from != destination)
        forget(self, destination);
    else if (!visible || bounds.size.height <= gtk_adjustment_get_page_size(adj) ||
             (kind == VISIT_JUMP && bounds.origin.y >= 0))
        return;  /* Only a tall card can have a distinct in-cell return. */

    if (!from || from == self->find_origin)
        return;
    forget(self, from);
    if (visible)
        g_object_set_data_full(G_OBJECT(from), "back-position", g_memdup2(&bounds, sizeof bounds), g_free);
    g_queue_push_head(&self->back, from);
    /* Reserve one of the existing slots for the start of a Find traversal. */
    if (kind == VISIT_MATCH && !self->find_origin)
        self->find_origin = from;
    if (self->back.length > 32) {
        GList *tail = self->back.tail;
        forget(self, tail->data == self->find_origin ? tail->prev->data : tail->data);
    }
}

static void select_set(IocWindow *self, const GtkBitset *set, guint anchor, guint last, Visit kind)
{
    GtkWidget *destination = card_at(self, last);
    visit(self, destination, kind);
    GtkWidget *active = card_at(self, self->selected);
    if (active && active != destination)
        gtk_widget_remove_css_class(active, "active-cell");
    self->anchor = anchor;
    self->selected = last;
    if (set != self->selection) {
        g_autoptr(GtkBitset) changed = self->selection;
        self->selection = gtk_bitset_copy(set);
        gtk_bitset_difference(changed, set);
        mark_cells(self, changed);
    }
    if (destination)
        gtk_widget_add_css_class(destination, "active-cell");
    ioc_cell_menu_selection(self);
    ioc_window_update(self);
}

static void select_cells(IocWindow *self, guint anchor, guint last, Visit kind)
{
    guint first = MIN(anchor, last);
    g_autoptr(GtkBitset) set = gtk_bitset_new_range(first, self->rows->len ? MAX(anchor, last) - first + 1 : 0);
    select_set(self, set, anchor, last, kind);
}

static GtkWidget *preview_for(GtkWidget *card)
{
    return g_object_get_data(G_OBJECT(card), "markdown-preview");
}

typedef enum { SCROLL_FOCUS, SCROLL_PAGE, SCROLL_CARET } ScrollMode;

struct IocScroll {
    GtkWidget *target, *keep_focus;
    guint frames;
    gulong resize;
    ScrollMode mode;
    double offset, value;
    double anchor_height;
};

static void cancel_scroll(IocWindow *self)
{
    if (self->scroll_tick) {
        gtk_widget_remove_tick_callback(self->scroll, self->scroll_tick);
        self->scroll_tick = 0;
    }
    struct IocScroll *pending = g_steal_pointer(&self->scroll_target);
    if (pending) {
        GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
        g_clear_signal_handler(&pending->resize, adj);
        g_clear_weak_pointer(&pending->target);
        g_clear_weak_pointer(&pending->keep_focus);
        g_free(pending);
    }
}

typedef struct {
    IocNotebook *book;
    IocCell *cell;
    guint64 revision;
    guint index;
    IocJumpReady ready;
} Jump;

static Jump *pending_jump(IocWindow *self)
{
    return g_object_get_data(G_OBJECT(self), "iocaste-jump");
}

void ioc_editor_cancel_jump(IocWindow *self)
{
    if (pending_jump(self))
        g_object_set_data(G_OBJECT(self), "iocaste-jump", NULL);
    cancel_scroll(self);
    ioc_find_interrupt_navigation(self);
}

/* The outer viewport, not GtkTextView, owns the notebook scroll. */
static void caret_bounds(IocWindow *self, GtkWidget *target, graphene_rect_t *bounds)
{
    GtkTextView *view = GTK_TEXT_VIEW(target);
    GdkRectangle r;
    gtk_text_view_get_cursor_locations(view, NULL, &r, NULL);
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    bounds->origin.y += r.y * (self->zoom / 100.);
    bounds->size.height = r.height * (self->zoom / 100.);
}

/* For a tall editor it is the insertion line, not just some part of the
 * source, that must already be visible to follow it through a mode change. */
static gboolean focus_bounds(IocWindow *self, GtkWidget *target, graphene_rect_t *bounds)
{
    if (!gtk_widget_get_mapped(target) || !gtk_widget_compute_bounds(target, self->scroll, bounds) ||
        bounds->size.height <= 0)
        return FALSE;
    if (bounds->size.height > gtk_widget_get_height(self->scroll) - 24) {
        if (GTK_IS_TEXT_VIEW(target))
            caret_bounds(self, target, bounds);
        else
            bounds->size.height = 1;  /* Don't rewind a partly read preview. */
    }
    return TRUE;
}

/* GtkViewport scrolls on focus, but newly constructed targets have no
 * bounds yet. Allow the initial allocation and the text views' subsequent
 * height-for-width pass before setting the final scroll position. */
static gboolean finish_scroll(GtkWidget *scroll, GdkFrameClock *clock, gpointer data)
{
    (void)clock;
    IocWindow *self = data;
    struct IocScroll *pending = self->scroll_target;
    gboolean caret = pending->mode == SCROLL_CARET;
    gboolean anchor = pending->mode == SCROLL_PAGE;
    /* Follow each allocation during repeated zoom, not just the last one. */
    gboolean settling = ++pending->frames < (caret ? 2u : 3u);
    if (settling && !anchor)
        return G_SOURCE_CONTINUE;
    if (!settling)
        self->scroll_tick = 0;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    double value = gtk_adjustment_get_value(adj);
    /* Shrinking the page can clamp the adjustment. Other moves take priority. */
    double expected = pending->value;
    if (anchor)
        expected = MIN(expected, gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj));
    graphene_rect_t bounds;
    if (!pending->target || !gtk_widget_get_mapped(pending->target) ||
        (!anchor && !gtk_widget_is_focus(pending->target)) || value != expected ||
        !gtk_widget_compute_bounds(pending->target, scroll, &bounds)) {
        cancel_scroll(self);
        return G_SOURCE_REMOVE;
    }
    double y = value + bounds.origin.y;
    double desired = value;
    double page = gtk_adjustment_get_page_size(adj);
    if (caret) {
        /* Keep the editor in place when a notice appears or disappears above it. */
        desired = y - pending->offset;
        caret_bounds(self, pending->target, &bounds);
    } else if (anchor) {
        /* Keep a visible gap in viewport pixels, but preserve the fraction
         * already read inside a tall card as it scales and wraps. */
        double offset = pending->offset;
        if (offset < 0)
            offset *= bounds.size.height / pending->anchor_height;
        desired = y - CLAMP(offset, 1 - bounds.size.height, page - 24);
    }
    if (!anchor || (pending->keep_focus && gtk_widget_is_focus(pending->keep_focus) &&
                    focus_bounds(self, pending->keep_focus, &bounds))) {
        double height = MIN(bounds.size.height, page - 24);
        double top = value + bounds.origin.y;
        desired = CLAMP(desired, top + height + 12 - page, top - 12);
    }
    gtk_adjustment_set_value(adj, desired);
    if (self->scroll_target == pending) {
        pending->value = gtk_adjustment_get_value(adj);
        if (!anchor || pending->target == self->visited)
            self->visit_offset = self->visit_value = pending->value;
        if (settling)
            return G_SOURCE_CONTINUE;
        pending->offset = y - pending->value;
    }
    return G_SOURCE_REMOVE;
}

/* Rich outputs can acquire their height long after the last stable frame.
 * Only revisit the focused target when the document actually resizes. */
static void reflow(GtkAdjustment *adj, GParamSpec *property, IocWindow *self)
{
    (void)property;
    if (self->scroll_tick)
        return;
    if (gtk_adjustment_get_value(adj) != self->scroll_target->value)
        cancel_scroll(self);
    else
        self->scroll_tick = gtk_widget_add_tick_callback(self->scroll, finish_scroll, self, NULL);
}

static void defer_scroll(IocWindow *self, GtkWidget *target, ScrollMode mode, double offset)
{
    cancel_scroll(self);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
    struct IocScroll *pending = self->scroll_target = g_new0(struct IocScroll, 1);
    g_set_weak_pointer(&pending->target, target);
    pending->mode = mode;
    pending->value = gtk_adjustment_get_value(adj);
    pending->offset = offset;
    if (mode != SCROLL_PAGE)
        pending->resize = g_signal_connect_object(adj, "notify::upper", G_CALLBACK(reflow), self, 0);
    self->scroll_tick = gtk_widget_add_tick_callback(self->scroll, finish_scroll, self, NULL);
}

static void anchor_page(IocWindow *self, GtkWidget *card, const graphene_rect_t *bounds)
{
    defer_scroll(self, card, SCROLL_PAGE, bounds->origin.y);
    self->scroll_target->anchor_height = bounds->size.height;
}

static GtkWidget *focus_target(IocWindow *self, guint index)
{
    GtkWidget *card = card_at(self, index);
    GtkWidget *preview = preview_for(card);
    GtkWidget *reveal = g_object_get_data(G_OBJECT(card), "show-source");
    if (reveal)
        return reveal;
    return preview && gtk_widget_get_visible(preview) ? preview : ioc_editor_input(self, index);
}

static gboolean focus_without_scroll(IocWindow *self, GtkWidget *target)
{
    GtkViewport *view = viewport(self);
    gtk_viewport_set_scroll_to_focus(view, FALSE);
    gboolean focused = gtk_widget_grab_focus(target);
    gtk_viewport_set_scroll_to_focus(view, TRUE);
    return focused;
}

void ioc_editor_select_range(IocWindow *self, guint anchor, guint last)
{
    ioc_editor_cancel_jump(self);
    guint count = ioc_notebook_count(self->book);
    if (!count) {
        select_cells(self, 0, 0, VISIT_SELECT);
        return;
    }
    if (MAX(anchor, last) >= count)
        return;
    ioc_editor_ensure(self, MAX(anchor, last));
    select_cells(self, anchor, last, VISIT_SELECT);
    ioc_editor_refocus(self);
}

void ioc_editor_select_set(IocWindow *self, const GtkBitset *set, guint anchor, guint last)
{
    if (!gtk_bitset_contains(set, anchor) || !gtk_bitset_contains(set, last) ||
        gtk_bitset_get_maximum(set) >= ioc_notebook_count(self->book))
        return;
    ioc_editor_cancel_jump(self);
    ioc_editor_ensure(self, gtk_bitset_get_maximum(set));
    select_set(self, set, anchor, last, VISIT_SELECT);
    ioc_editor_refocus(self);
}

void ioc_editor_context(IocWindow *self, guint index)
{
    if (!card_at(self, index))
        return;
    ioc_editor_cancel_jump(self);
    if (!gtk_bitset_contains(self->selection, index))
        select_cells(self, index, index, VISIT_SELECT);
    else if (index != self->selected)
        select_set(self, self->selection, self->anchor, index, VISIT_SELECT);
    focus_without_scroll(self, focus_target(self, index));
}

void ioc_editor_refocus_in_place(IocWindow *self)
{
    self->find_origin = NULL;
    cancel_scroll(self);
    if (gtk_bitset_contains(self->selection, self->selected))
        focus_without_scroll(self, focus_target(self, self->selected));
}

void ioc_editor_refocus(IocWindow *self)
{
    guint last = self->selected;
    if (!card_at(self, last))
        return;
    GtkWidget *target = focus_target(self, last);
    if (gtk_widget_get_width(target)) {
        gtk_widget_grab_focus(target);
    } else {
        GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
        if (focus_without_scroll(self, target) && (last || gtk_adjustment_get_value(adj) > 0))
            defer_scroll(self, target, SCROLL_FOCUS, 0);
    }
}

void ioc_editor_focus(IocWindow *self, guint index)
{
    ioc_editor_select_range(self, index, index);
}

static IocWindow *locate(GtkWidget *card, guint *index)
{
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
    if (!self || self->busy || !self->rows || !g_ptr_array_find(self->rows, card, index))
        return NULL;
    return self;
}

static void focus_enter(GtkEventControllerFocus *controller, GtkWidget *card)
{
    (void)controller;
    guint index;
    IocWindow *self = locate(card, &index);
    if (!self)
        return;
    if (index != self->selected || pending_jump(self))
        ioc_editor_cancel_jump(self);
    if (index != self->selected)
        select_cells(self, index, index, VISIT_SELECT);
}


static void show_markdown(GtkWidget *preview, IocCell *cell)
{
    ioc_markdown_show(GTK_BOX(preview), cell);
    /* Limit the reading measure of paragraphs, not tables or attachments. */
    for (GtkWidget *w = gtk_widget_get_first_child(preview); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *label = GTK_IS_OVERLAY(w) ? gtk_overlay_get_child(GTK_OVERLAY(w)) : w;
        if (GTK_IS_LABEL(label) && !gtk_widget_has_css_class(label, "markdown-code")) {
            gtk_label_set_max_width_chars(GTK_LABEL(label), 96);
            gtk_widget_set_halign(w, GTK_ALIGN_START);
        }
    }
}

static void markdown_mode(GtkWidget *card, IocCell *cell, gboolean render)
{
    GtkWidget *preview = preview_for(card);
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    GtkButton *toggle = g_object_get_data(G_OBJECT(card), "markdown-toggle");
    gtk_widget_set_visible(input, !render);
    gtk_widget_set_visible(preview, render);
    show_markdown(preview, render ? cell : NULL);
    gtk_button_set_label(toggle, render ? "Edit" : "Preview");
    gtk_widget_set_tooltip_text(GTK_WIDGET(toggle), render ? "Edit Markdown (Enter)" : "Preview Markdown (Ctrl+Enter)");
}

static void toggle_markdown(GtkButton *button, GtkWidget *card)
{
    (void)button;
    guint index;
    IocWindow *self = locate(card, &index);
    if (!self || self->reading)
        return;
    markdown_mode(card, ioc_notebook_cell(self->book, index), !gtk_widget_get_visible(preview_for(card)));
    if (index == self->selected)
        ioc_editor_select_set(self, self->selection, self->anchor, index);
    else
        ioc_editor_focus(self, index);
}

void ioc_editor_preview(IocWindow *self)
{
    guint index = self->selected;
    GtkWidget *card = card_at(self, index);
    GtkWidget *preview = preview_for(card);
    if (preview && !gtk_widget_get_visible(preview))
        markdown_mode(card, ioc_notebook_cell(self->book, index), TRUE);
}

static void toggle_cell(IocWindow *self, guint index, gboolean extend, gboolean reveal)
{
    g_autoptr(GtkBitset) set = gtk_bitset_copy(self->selection);
    guint anchor = self->anchor, last = index;
    if (extend) {
        gtk_bitset_add_range_closed(set, MIN(anchor, index), MAX(anchor, index));
    } else if (gtk_bitset_add(set, index)) {
        anchor = index;
    } else if (gtk_bitset_get_size(set) > 1) {
        gtk_bitset_remove(set, index);
        last = self->selected;
        if (last == index) {
            GtkBitsetIter iter;
            if (!gtk_bitset_iter_init_at(&iter, set, index, &last))
                last = gtk_bitset_get_maximum(set);
        }
        if (index == anchor)
            anchor = last;
    }
    if (reveal) {
        ioc_editor_select_set(self, set, anchor, last);
    } else {
        select_set(self, set, anchor, last, VISIT_SELECT);
        focus_without_scroll(self, focus_target(self, last));
    }
}

void ioc_editor_toggle_member(IocWindow *self, guint index)
{
    toggle_cell(self, index, FALSE, TRUE);
}

void ioc_editor_add_range(IocWindow *self, guint index)
{
    toggle_cell(self, index, TRUE, TRUE);
}

static void cell_clicked(GtkGestureClick *gesture, int presses, double x, double y, GtkWidget *card)
{
    (void)x;
    (void)y;
    guint index;
    IocWindow *self = locate(card, &index);
    if (!self)
        return;
    ioc_editor_cancel_jump(self);
    GtkEventController *controller = GTK_EVENT_CONTROLLER(gesture);
    GtkWidget *target = gtk_event_controller_get_widget(controller);
    gboolean editor = target == ioc_editor_input(self, index);
    GdkModifierType state = gtk_event_controller_get_current_event_state(controller);
    gboolean extend = state & GDK_SHIFT_MASK;
    if (state & GDK_CONTROL_MASK) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        toggle_cell(self, index, extend, FALSE);
        return;
    }
    /* Claim a cross-cell Shift+click before GtkTextView moves focus and
     * resets the anchor. Within the active editor leave text selection alone. */
    if (extend && (!editor || index != self->selected)) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        ioc_editor_select_range(self, self->anchor, index);
    } else if (editor) {
        if (!extend && index == self->selected && gtk_bitset_get_size(self->selection) > 1)
            select_cells(self, index, index, VISIT_SELECT);
    } else if (target == preview_for(card) && presses == 2) {
        toggle_markdown(NULL, card);
    } else {
        ioc_editor_focus(self, index);
    }
}

static void selection_changed(GtkTextBuffer *buffer, GParamSpec *property, GtkWidget *card)
{
    (void)buffer;
    (void)property;
    guint index;
    IocWindow *self = locate(card, &index);
    if (self && self->selected == index)
        ioc_window_update(self);
}

static void source_changed(GtkTextBuffer *buffer, GtkWidget *card)
{
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
    if (!self || !self->rows)
        return;
    ioc_editor_cancel_jump(self);
    /* A paste already requested before a save may complete while the editor
     * is insensitive. Replay it against the new baseline, not on the worker. */
    if (self->busy) {
        g_object_set_data(G_OBJECT(card), "pending-edit", GINT_TO_POINTER(1));
        return;
    }
    guint index;
    if (!g_ptr_array_find(self->rows, card, &index))
        return;
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_autoptr(GError) error = NULL;
    IocCell *cell = ioc_notebook_cell(self->book, index);
    GtkWidget *preview = preview_for(card);
    /* For saved results we only know the source as opened, not what ran. */
    if (!g_object_get_data(G_OBJECT(card), "output-source"))
        ioc_editor_result_source(card, cell, ioc_cell_source(cell)->str);
    if (!ioc_cell_set_source(cell, text, -1, &error)) {
        ioc_window_error(self, "Cannot Edit Cell", error->message);
    } else {
        self->last_edit = card;
        GtkWidget *input = ioc_editor_input(self, index);
        graphene_rect_t bounds;
        if (!self->reading && gtk_widget_is_focus(input) && gtk_widget_compute_bounds(input, self->scroll, &bounds))
            defer_scroll(self, input, SCROLL_CARET, bounds.origin.y);
        if (preview && gtk_widget_get_visible(preview))
            show_markdown(preview, cell);
        else if (g_object_get_data(G_OBJECT(card), "output-source") && !ioc_execution_pending(self, card))
            ioc_editor_status(card, "");
    }
    ioc_window_update(self);
}

void ioc_editor_flush(IocWindow *self)
{
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *card = card_at(self, i);
        if (g_object_steal_data(G_OBJECT(card), "pending-edit")) {
            GtkTextView *input = GTK_TEXT_VIEW(ioc_editor_input(self, i));
            source_changed(gtk_text_view_get_buffer(input), card);
        }
    }
}

static void apply_scheme(AdwStyleManager *manager, GParamSpec *property, GtkSourceBuffer *buffer)
{
    (void)property;
    const char *id = adw_style_manager_get_dark(manager) ? "Adwaita-dark" : "Adwaita";
    GtkSourceStyleSchemeManager *schemes = gtk_source_style_scheme_manager_get_default();
    gtk_source_buffer_set_style_scheme(buffer, gtk_source_style_scheme_manager_get_scheme(schemes, id));
}

static GtkSourceLanguage *language(const char *name)
{
    if (!name || !*name)
        return NULL;
    g_autofree char *id = g_ascii_strdown(name, -1);
    return gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(),
                                                   g_str_equal(id, "python") ? "python3" : id);
}

void ioc_editor_line_numbers(IocWindow *self, gboolean enabled)
{
    g_object_set_data(G_OBJECT(self), "iocaste-line-numbers", GINT_TO_POINTER(enabled));
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *input = ioc_editor_input(self, i);
        if (GTK_SOURCE_IS_VIEW(input) && g_str_equal(ioc_cell_kind(ioc_notebook_cell(self->book, i)), "code"))
            gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(input), enabled);
    }
}

void ioc_editor_highlight(IocWindow *self, const CylleneKernelInfo *info)
{
    GtkSourceLanguage *syntax = language(ioc_notebook_language(self->book));
    if (!syntax) {
        /* A dialect may have no grammar of its own. Use Jupyter's hints only
         * for presentation, never to change the selected kernel or metadata. */
        syntax = language(info ? info->language_name : ioc_notebook_language_info(self->book, "name"));
        const char *mime = info ? info->mimetype : ioc_notebook_language_info(self->book, "mimetype");
        if (!syntax && mime && *mime)
            syntax = gtk_source_language_manager_guess_language(gtk_source_language_manager_get_default(), NULL, mime);
    }
    if (syntax == self->code_syntax)
        return;
    self->code_syntax = syntax;
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *input = ioc_editor_input(self, i);
        if (GTK_SOURCE_IS_VIEW(input) && g_str_equal(ioc_cell_kind(ioc_notebook_cell(self->book, i)), "code")) {
            GtkTextBuffer *text = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
            gtk_source_buffer_set_language(GTK_SOURCE_BUFFER(text), syntax);
        }
    }
}


/* Capture before GtkTextView can turn Shift+Enter into a literal newline. */
static gboolean editor_key(GtkEventControllerKey *key, guint keyval, guint keycode,
                           GdkModifierType state, gpointer data)
{
    (void)keycode;
    GtkWidget *input = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(key));
    state &= gtk_accelerator_get_default_mod_mask();
    if (GPOINTER_TO_INT(data) && ioc_assist_key(input, keyval, state))
        return TRUE;
    /* GtkSourceView can consume Alt+arrows as line moves. Even at a cell
     * boundary the notebook shortcut must not modify the buffer instead. */
    if ((keyval == GDK_KEY_Up || keyval == GDK_KEY_Down) && (state & GDK_ALT_MASK)) {
        gboolean up = keyval == GDK_KEY_Up;
        const char *action = NULL;
        if (state == GDK_ALT_MASK)
            action = up ? "win.previous" : "win.next";
        else if (state == (GDK_ALT_MASK | GDK_SHIFT_MASK))
            action = up ? "win.extend-up" : "win.extend-down";
        else if (state == (GDK_ALT_MASK | GDK_CONTROL_MASK))
            action = up ? "win.move-up" : "win.move-down";
        if (action) {
            gtk_widget_activate_action(input, action, NULL);
            return TRUE;
        }
    }
    if (keyval == GDK_KEY_Escape && !state) {
        IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(input, IOC_TYPE_WINDOW));
        if (self && gtk_bitset_get_size(self->selection) > 1) {
            ioc_editor_focus(self, self->selected);
            return TRUE;
        }
    }
    if (keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter)
        return FALSE;
    if (!state && GTK_IS_BOX(input)) {
        GtkWidget *focus = gtk_root_get_focus(gtk_widget_get_root(input));
        if (GTK_IS_LABEL(focus) && gtk_label_get_current_uri(GTK_LABEL(focus)))
            return FALSE;
        toggle_markdown(NULL, gtk_widget_get_parent(input));
        return TRUE;
    }
    const char *action = state == GDK_CONTROL_MASK ? "win.run" :
                         state == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) ? "win.run-selected" :
                         state == GDK_ALT_MASK ? "win.run-insert" : state == GDK_SHIFT_MASK ? "win.run-next" : NULL;
    if (!action)
        return FALSE;
    gtk_widget_activate_action(input, action, NULL);
    return TRUE;
}

static void add_editor_keys(GtkWidget *widget, gboolean code)
{
    GtkEventController *key = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
    g_signal_connect(key, "key-pressed", G_CALLBACK(editor_key), GINT_TO_POINTER(code));
    gtk_event_controller_set_name(key, "iocaste-editor");
    gtk_widget_add_controller(widget, key);
}

static GtkWidget *make_input(IocWindow *self, IocCell *cell, GtkWidget *card)
{
    const GString *source = ioc_cell_source(cell);
    const char *kind = ioc_cell_kind(cell);
    if (!source || source->len > G_MAXINT || memchr(source->str, '\0', source->len)) {
        const char *reason = !source ? "Unknown cell type" : "Source cannot be displayed safely";
        g_autofree char *message = g_strdup_printf("%s. Preserved read-only.", reason);
        GtkWidget *label = gtk_label_new(message);
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_widget_add_css_class(label, "read-only");
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        /* GtkLabel only accepts keyboard focus for selectable text or links. */
        gtk_label_set_selectable(GTK_LABEL(label), TRUE);
        return label;
    }

    g_autoptr(GtkSourceBuffer) buffer = gtk_source_buffer_new(NULL);
    GtkTextBuffer *text = GTK_TEXT_BUFFER(buffer);
    gtk_source_buffer_set_implicit_trailing_newline(buffer, FALSE);
    gboolean code = g_str_equal(kind, "code");
    if (code || g_str_equal(kind, "markdown"))
        gtk_source_buffer_set_language(buffer, code ? self->code_syntax : language("markdown"));
    AdwStyleManager *style = adw_style_manager_get_default();
    apply_scheme(style, NULL, buffer);
    g_signal_connect_object(style, "notify::dark", G_CALLBACK(apply_scheme), buffer, 0);
    gtk_text_buffer_set_text(text, source->str, (int)source->len);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(text, &start);
    gtk_text_buffer_place_cursor(text, &start);

    GtkWidget *input = gtk_source_view_new_with_buffer(buffer);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(input), ioc_cell_editable(cell));
    add_editor_keys(input, code);
    GtkSourceView *view = GTK_SOURCE_VIEW(input);
    gtk_source_view_set_auto_indent(view, code);
    gtk_source_view_set_tab_width(view, 4);
    gtk_source_view_set_insert_spaces_instead_of_tabs(view, TRUE);
    gtk_source_view_set_indent_on_tab(view, code);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 9);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 9);
    /* A platform input method can retain the text buffer after its card is gone. */
    g_signal_connect_object(text, "changed", G_CALLBACK(source_changed), card, 0);
    if (code)
        g_signal_connect_object(text, "notify::has-selection", G_CALLBACK(selection_changed), card, 0);
    return input;
}

static void select_on_click(GtkWidget *widget, GtkWidget *card)
{
    GtkGesture *click = gtk_gesture_click_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
    g_signal_connect_object(click, "pressed", G_CALLBACK(cell_clicked), card, 0);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(click));
}

static GtkWidget *rail_row(GtkWidget *card, GtkWidget *content, const char *style, const char *key)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(row, style);
    GtkWidget *rail = gtk_label_new(NULL);
    gtk_widget_add_css_class(rail, "cell-rail");
    gtk_widget_add_css_class(rail, key);

    gtk_label_set_yalign(GTK_LABEL(rail), 0);
    select_on_click(rail, card);
    g_object_set_data(G_OBJECT(card), key, rail);
    gtk_box_append(GTK_BOX(row), rail);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_box_append(GTK_BOX(row), content);
    gtk_box_append(GTK_BOX(card), row);
    return row;
}

/* An execution count identifies a run. The number of output records is
 * descriptive only and can change without a new execution. */
void ioc_editor_update_prompt(GtkWidget *card, IocCell *cell)
{
    GtkWidget *input = g_object_get_data(G_OBJECT(card), "input");
    GtkLabel *prompt = g_object_get_data(G_OBJECT(card), "prompt");
    GtkLabel *status = g_object_get_data(G_OBJECT(card), "status");
    GtkLabel *in = g_object_get_data(G_OBJECT(card), "input-rail");
    GtkLabel *out = g_object_get_data(G_OBJECT(card), "output-rail");
    guint64 count = 0;
    gboolean counted = ioc_cell_execution_count(cell, &count);
    guint n = ioc_cell_output_count(cell);
    const char *state = gtk_label_get_text(status);
    gboolean stacked = count > 999;
    /* The fixed gutter carries activity; keep its text for accessibility
     * without shifting every cell vertically when a batch is queued. */
    gboolean transient = g_object_get_data(G_OBJECT(card), "cell-indicator") &&
                         (g_str_equal(state, "Queued") || g_str_equal(state, "Running…"));
    gtk_widget_set_visible(gtk_widget_get_parent(GTK_WIDGET(prompt)), stacked || (*state && !transient));
    gtk_widget_set_visible(GTK_WIDGET(prompt), stacked);
    gtk_widget_set_visible(GTK_WIDGET(in), !stacked);

    g_autofree char *number = counted ? g_strdup_printf("[%" G_GUINT64_FORMAT "]", count) : NULL;
    gtk_label_set_text(in, number ? number : "[ ]");
    gtk_label_set_text(prompt, number ? number : "[ ]");
    gtk_label_set_text(out, "↳");
    g_autofree char *execution = counted ? g_strdup_printf("Execution %" G_GUINT64_FORMAT, count) : NULL;
    g_autofree char *summary = g_strdup_printf("%u output%s", n, n == 1 ? "" : "s");
    gtk_widget_set_tooltip_text(GTK_WIDGET(in), execution ? execution : "No execution count");
    gtk_widget_set_tooltip_text(GTK_WIDGET(out), summary);
    g_autofree char *description = g_strdup_printf("%s, %s%s%s", execution ? execution : "No execution count",
                                                   summary, *state ? ", " : "", state);
    gtk_accessible_update_property(GTK_ACCESSIBLE(card), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
}

static void prompt_changed(GtkLabel *label, GParamSpec *property, GtkWidget *card)
{
    (void)property;
    guint index;
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
    if (!self || !self->rows || !g_ptr_array_find(self->rows, card, &index))
        return;
    ioc_editor_update_prompt(card, ioc_notebook_cell(self->book, index));
    /* Don't read out the whole queue or announce individual stream updates. */
    const char *state = gtk_label_get_text(label);
    if (self->selected == index && *state) {
        g_autofree char *message = g_strdup_printf("Cell %u: %s", index + 1, state);
        gtk_accessible_announce(GTK_ACCESSIBLE(card), message, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
    }
}

void ioc_editor_result_source(GtkWidget *card, IocCell *cell, const char *source)
{
    guint64 count;
    gboolean result = ioc_cell_output_count(cell) || ioc_cell_execution_count(cell, &count);
    g_object_set_data_full(G_OBJECT(card), "output-source", result ? g_strdup(source) : NULL, g_free);
}

void ioc_editor_status(GtkWidget *card, const char *status)
{
    GtkLabel *label = g_object_get_data(G_OBJECT(card), "status");
    const char *source = g_object_get_data(G_OBJECT(card), "output-source");
    gboolean skipped = g_object_get_data(G_OBJECT(card), "run-skipped") != NULL;
    if (!*status && (source || skipped)) {
        /* Completion can race a save, while user interaction is disabled. */
        IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(card, IOC_TYPE_WINDOW));
        guint index;
        if (self && self->rows && g_ptr_array_find(self->rows, card, &index)) {
            IocCell *cell = ioc_notebook_cell(self->book, index);
            guint64 count;
            if (source && !g_str_equal(source, ioc_cell_source(cell)->str)) {
                if (ioc_cell_output_count(cell))
                    status = skipped ? "Skipped · Output from earlier source" : "Output from earlier source";
                else
                    status = skipped ? "Skipped · Count from earlier source" : "Count from earlier source";
            } else if (skipped) {
                status = ioc_cell_output_count(cell) ? "Skipped · Previous output" :
                         ioc_cell_execution_count(cell, &count) ? "Skipped · Previous execution" : "Skipped";
            }
        }
    }
    if (g_strcmp0(gtk_label_get_text(label), status))
        gtk_label_set_text(label, status);
}

static void outputs_changed(GtkWidget *output, GParamSpec *property, GtkWidget *card)
{
    (void)property;
    GtkWidget *button = g_object_get_data(G_OBJECT(card), "show-outputs");
    gboolean visible = gtk_widget_get_visible(output);
    gtk_widget_set_visible(gtk_widget_get_parent(output), visible && !button);
    if (button)
        gtk_widget_set_visible(button, visible);
}

static void reveal_row(GtkWidget *card, gboolean outputs)
{
    GtkWidget *button = g_object_steal_data(G_OBJECT(card), outputs ? "show-outputs" : "show-source");
    if (!button)
        return;
    if (outputs)
        outputs_changed(g_object_get_data(G_OBJECT(card), "output"), NULL, card);
    else
        gtk_widget_set_visible(g_object_get_data(G_OBJECT(card), "input"), TRUE);
    gtk_box_remove(GTK_BOX(gtk_widget_get_parent(button)), button);
}

static void show_part(IocWindow *self, guint index, gboolean outputs)
{
    ioc_editor_ensure(self, index);
    GtkWidget *card = card_at(self, index);
    reveal_row(card, outputs);
    GtkWidget *preview = preview_for(card);
    if (!outputs && preview && gtk_widget_get_visible(preview))
        markdown_mode(card, ioc_notebook_cell(self->book, index), FALSE);
}

void ioc_editor_show_source(IocWindow *self, guint index)
{
    show_part(self, index, FALSE);
    ioc_editor_focus(self, index);
}

void ioc_editor_show_outputs(IocWindow *self, guint index)
{
    show_part(self, index, TRUE);
    ioc_editor_focus(self, index);
}

void ioc_editor_reveal_match(IocWindow *self, guint index, gboolean outputs, gboolean focus)
{
    show_part(self, index, outputs);
    select_cells(self, index, index, VISIT_MATCH);
    if (focus)
        focus_without_scroll(self, focus_target(self, index));
}

static void show_clicked(GtkWidget *button, GtkWidget *card)
{
    guint index;
    IocWindow *self = locate(card, &index);
    if (self && button == g_object_get_data(G_OBJECT(card), "show-source"))
        ioc_editor_show_source(self, index);
    else if (self && button == g_object_get_data(G_OBJECT(card), "show-outputs"))
        ioc_editor_show_outputs(self, index);
}

/* Notebook metadata supplies an initial view, not a persistent UI toggle. */
static void hide_part(GtkWidget *card, GtkWidget *part, gboolean outputs)
{
    GtkWidget *button = gtk_button_new_with_label(outputs ? "Show Outputs" : "Show Source");
    gtk_widget_set_halign(button, GTK_ALIGN_START);
    gtk_widget_add_css_class(button, "flat");
    g_object_set_data(G_OBJECT(card), outputs ? "show-outputs" : "show-source", button);
    g_signal_connect_object(button, "clicked", G_CALLBACK(show_clicked), card, 0);
    gtk_box_insert_child_after(GTK_BOX(gtk_widget_get_parent(part)), button, part);
    gtk_widget_set_visible(part, FALSE);
}

static void name_cells(IocWindow *self, guint first, guint end);

void ioc_editor_toggle_outputs(IocWindow *self)
{
    guint index = self->selected;
    GtkWidget *card = card_at(self, index);
    GtkWidget *output = card ? g_object_get_data(G_OBJECT(card), "output") : NULL;
    if (!output || !gtk_widget_get_visible(output))
        return;
    if (g_object_get_data(G_OBJECT(card), "show-outputs")) {
        ioc_editor_show_outputs(self, index);
        return;
    }
    hide_part(card, gtk_widget_get_parent(output), TRUE);
    name_cells(self, index, index + 1);
    ioc_editor_focus(self, index);
}

void ioc_editor_toggle_source(IocWindow *self)
{
    guint index = self->selected;
    GtkWidget *card = card_at(self, index);
    if (!card || !self->reading)
        return;
    GtkWidget *input = ioc_editor_input(self, index);
    if (!gtk_widget_get_visible(input)) {
        ioc_editor_show_source(self, index);
        return;
    }
    if (preview_for(card))
        markdown_mode(card, ioc_notebook_cell(self->book, index), TRUE);
    else
        hide_part(card, input, FALSE);
    name_cells(self, index, index + 1);
    ioc_editor_focus(self, index);
}

static void add_code(GtkWidget *card, GtkWidget *input, IocCell *cell)
{
    GtkBox *state = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
    gtk_widget_add_css_class(GTK_WIDGET(state), "cell-state");
    select_on_click(GTK_WIDGET(state), card);
    GtkWidget *prompt = gtk_label_new(NULL);
    GtkWidget *status = gtk_label_new(NULL);
    gtk_label_set_wrap(GTK_LABEL(prompt), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(prompt), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_wrap(GTK_LABEL(status), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(status), PANGO_WRAP_WORD_CHAR);
    gtk_widget_add_css_class(status, "heading");
    g_object_set_data(G_OBJECT(card), "prompt", prompt);
    g_object_set_data(G_OBJECT(card), "status", status);
    gtk_box_append(state, prompt);
    gtk_box_append(state, status);
    gtk_box_append(GTK_BOX(card), GTK_WIDGET(state));
    GtkWidget *source = rail_row(card, input, "source-row", "input-rail");
    ioc_execution_add_indicator(card, source);

    /* Reserve the same slot container for both restored and live results.
     * Only results.c changes its children and visibility. */
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    g_object_set(box, "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(box), GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell results", -1);
    gtk_widget_add_css_class(box, "output");
    g_object_set_data(G_OBJECT(card), "output", box);
    GtkWidget *row = rail_row(card, box, "result-row", "output-rail");
    if (ioc_cell_outputs_hidden(cell))
        hide_part(card, row, TRUE);
    g_signal_connect_object(box, "notify::visible", G_CALLBACK(outputs_changed), card, 0);
    ioc_results_show(card, cell, NULL);
    outputs_changed(box, NULL, card);

    g_signal_connect_object(status, "notify::label", G_CALLBACK(prompt_changed), card, 0);
}

static void release_input(gpointer data)
{
    /* GTK 4.24 + IBus 1.5.35 can keep the text view and its IM context
     * alive through each other. Only detach when the owning card is gone. */
    if (GTK_IS_TEXT_VIEW(data) && !gtk_widget_get_parent(data))
        g_object_set(data, "im-module", "gtk-im-context-none", NULL);
    g_object_unref(data);
}

static void add_markdown(GtkWidget *card, IocCell *cell, gboolean inserted)
{
    /* Only the selected cell lends its button to the window toolbar. */
    GtkWidget *toggle = gtk_button_new();
    g_signal_connect_object(toggle, "clicked", G_CALLBACK(toggle_markdown), card, 0);
    g_object_set_data_full(G_OBJECT(card), "markdown-toggle", g_object_ref_sink(toggle), g_object_unref);

    GtkWidget *preview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    g_object_set(preview, "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
    gtk_widget_add_css_class(preview, "markdown-preview");
    gtk_widget_set_focusable(preview, TRUE);

    add_editor_keys(preview, FALSE);
    select_on_click(preview, card);
    gtk_box_append(GTK_BOX(card), preview);
    g_object_set_data(G_OBJECT(card), "markdown-preview", preview);
    markdown_mode(card, cell, !inserted);
}

/* Row order: optional presentation marker, optional number, then the card. */
void ioc_editor_update_marker(IocWindow *self, guint index)
{
    GtkWidget *card = card_at(self, index);
    if (!card)
        return;
    GtkBox *row = GTK_BOX(gtk_widget_get_parent(card));
    GtkWidget *first = gtk_widget_get_first_child(GTK_WIDGET(row));
    GtkWidget *button = GTK_IS_BUTTON(first) ? first : NULL;
    if (!self->slide_markers || self->reading) {
        if (button) {
            gtk_box_remove(row, button);
            gtk_box_set_spacing(row, 14);
        }
        return;
    }
    GtkWidget *marker = ioc_cell_menu_marker(card, button, ioc_notebook_cell(self->book, index), index);
    if (!button) {
        gtk_box_set_spacing(row, 8);
        gtk_box_prepend(row, marker);
    }
}

void ioc_editor_slide_markers(IocWindow *self, gboolean enabled)
{
    if (self->slide_markers == enabled)
        return;
    ioc_editor_anchor_page(self);
    self->slide_markers = enabled;
    for (guint i = 0; i < self->rows->len; i++)
        ioc_editor_update_marker(self, i);
}

static void number_cell(IocWindow *self, GtkWidget *card, guint index, int digits)
{
    GtkBox *row = GTK_BOX(gtk_widget_get_parent(card));
    GtkWidget *label = gtk_widget_get_prev_sibling(card);
    if (!GTK_IS_LABEL(label))
        label = NULL;
    if (!self->cell_numbers || self->reading) {
        if (label)
            gtk_box_remove(row, label);
        return;
    }
    if (!label) {
        label = gtk_label_new(NULL);
        /* The accessible name of the card already includes its position. */
        g_object_set(label, "accessible-role", GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
        gtk_widget_add_css_class(label, "dim-label");
        gtk_widget_add_css_class(label, "caption");
        gtk_widget_add_css_class(label, "monospace");
        gtk_widget_set_valign(label, GTK_ALIGN_START);
        gtk_widget_set_margin_top(label, 10);
        gtk_label_set_xalign(GTK_LABEL(label), 1);
        select_on_click(label, card);
        gtk_box_insert_child_after(row, label, gtk_widget_get_prev_sibling(card));
    }
    char text[16];
    g_snprintf(text, sizeof text, "%u", index + 1);
    gtk_label_set_width_chars(GTK_LABEL(label), digits);
    gtk_label_set_text(GTK_LABEL(label), text);
}

static void name_cells(IocWindow *self, guint first, guint end)
{
    guint total = ioc_notebook_count(self->book);
    char text[16];
    int digits = g_snprintf(text, sizeof text, "%u", total);
    for (guint i = first; i < end; i++) {
        GtkWidget *card = card_at(self, i);
        GtkWidget *input = ioc_editor_input(self, i);
        GtkWidget *preview = preview_for(card);
        number_cell(self, card, i, digits);
        if (self->slide_markers)
            ioc_editor_update_marker(self, i);
        const char *kind = ioc_cell_kind(ioc_notebook_cell(self->book, i));
        const char *type = g_str_equal(kind, "code") ? "Code" : g_str_equal(kind, "markdown") ? "Markdown" :
                           g_str_equal(kind, "raw") ? "Raw" : "Unknown";
        g_autofree char *name = g_strdup_printf("%s cell %u of %u%s", type, i + 1, total,
                                               GTK_IS_TEXT_VIEW(input) && gtk_text_view_get_editable(GTK_TEXT_VIEW(input))
                                                   ? "" : ", read-only");
        gtk_accessible_update_property(GTK_ACCESSIBLE(card), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
        GtkWidget *source = g_object_get_data(G_OBJECT(card), "show-source");
        GtkWidget *outputs = g_object_get_data(G_OBJECT(card), "show-outputs");
        if (source)
            gtk_accessible_update_property(GTK_ACCESSIBLE(source), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, name, -1);
        if (outputs)
            gtk_accessible_update_property(GTK_ACCESSIBLE(outputs), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, name, -1);
        if (preview) {
            g_autofree char *label = g_strconcat(name, ", preview", NULL);
            gtk_accessible_update_property(GTK_ACCESSIBLE(preview), GTK_ACCESSIBLE_PROPERTY_LABEL, label,
                                           GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, self->reading ? "Markdown preview" :
                                           ioc_cell_editable(ioc_notebook_cell(self->book, i)) ? "Press Enter to edit Markdown" :
                                           "Press Enter to view Markdown source", -1);
        }
    }
}

void ioc_editor_renumber(IocWindow *self)
{
    name_cells(self, 0, self->rows->len);
}

void ioc_editor_cell_numbers(IocWindow *self, gboolean enabled)
{
    ioc_editor_anchor_page(self);
    self->cell_numbers = enabled;
    ioc_editor_renumber(self);
}

/* Only presentation flags are saved. Keep the same editors, their undo
 * histories, output widgets and any in-flight execution throughout. */
static void reading_row(IocWindow *self, guint index)
{
    enum { EDITING = 1, SOURCE_HIDDEN = 2, OUTPUTS_HIDDEN = 4 };
    GtkWidget *card = card_at(self, index);
    IocCell *cell = ioc_notebook_cell(self->book, index);
    GtkWidget *input = ioc_editor_input(self, index);
    GtkWidget *preview = preview_for(card);
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    gboolean source_hidden = g_object_get_data(G_OBJECT(card), "show-source") != NULL;
    gboolean outputs_hidden = g_object_get_data(G_OBJECT(card), "show-outputs") != NULL;
    ioc_execution_indicator_reading(card, self->reading);
    if (GTK_IS_TEXT_VIEW(input)) {
        gtk_text_view_set_editable(GTK_TEXT_VIEW(input), !self->reading && ioc_cell_editable(cell));
        gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(input), !self->reading);
    }
    if (self->reading) {
        guint flags = (source_hidden ? SOURCE_HIDDEN : 0) | (outputs_hidden ? OUTPUTS_HIDDEN : 0);
        if (preview && !gtk_widget_get_visible(preview)) {
            flags |= EDITING;
            markdown_mode(card, cell, TRUE);
        } else if (!source_hidden && !outputs_hidden && output && gtk_widget_get_visible(output)) {
            hide_part(card, input, FALSE);
        }
        g_object_set_data(G_OBJECT(card), "reading-state", GUINT_TO_POINTER(flags));
    } else {
        guint flags = GPOINTER_TO_UINT(g_object_steal_data(G_OBJECT(card), "reading-state"));
        if (preview) {
            gboolean render = !(flags & EDITING);
            if (gtk_widget_get_visible(preview) != render)
                markdown_mode(card, cell, render);
        } else if (!(flags & SOURCE_HIDDEN)) {
            reveal_row(card, FALSE);
        } else if (!source_hidden) {
            hide_part(card, input, FALSE);
        }
        if ((flags & OUTPUTS_HIDDEN) && !outputs_hidden) {
            hide_part(card, gtk_widget_get_parent(output), TRUE);
            outputs_changed(output, NULL, card);
        } else if (!(flags & OUTPUTS_HIDDEN) && outputs_hidden) {
            reveal_row(card, TRUE);
        }
    }
}

void ioc_editor_anchor_page(IocWindow *self)
{
    if (!self->rows || pending_jump(self))
        return;
    /* Don't replace an explicit reveal or sample a partially reflowed page. */
    if (self->scroll_tick) {
        if (self->scroll_target->mode == SCROLL_PAGE)
            self->scroll_target->frames = 0;
        return;
    }
    /* The user may have scrolled well past the keyboard selection. */
    graphene_rect_t bounds;
    GtkWidget *card = first_visible(self, &bounds);
    if (card)
        anchor_page(self, card, &bounds);
}

void ioc_editor_reading(IocWindow *self, gboolean reading)
{
    ioc_assist_dismiss(self);
    ioc_editor_cancel_jump(self);
    ioc_editor_anchor_page(self);
    graphene_rect_t bounds;
    gboolean keep = self->scroll_target && focus_bounds(self, focus_target(self, self->selected), &bounds) &&
                    bounds.origin.y + bounds.size.height > 0 && bounds.origin.y < gtk_widget_get_height(self->scroll);
    GtkViewport *view = viewport(self);
    gtk_viewport_set_scroll_to_focus(view, FALSE);
    self->reading = reading;
    ioc_quick_bar_layout(self);
    for (guint i = 0; i < self->rows->len; i++)
        reading_row(self, i);
    ioc_editor_renumber(self);
    ioc_window_update(self);
    if (self->rows->len) {
        GtkWidget *target = focus_target(self, self->selected);
        if (gtk_widget_grab_focus(target) && keep && self->scroll_target)
            g_set_weak_pointer(&self->scroll_target->keep_focus, target);
    } else {
        gtk_widget_child_focus(self->toolbar, GTK_DIR_TAB_FORWARD);
    }
    gtk_viewport_set_scroll_to_focus(view, TRUE);
}

static void build_row(IocWindow *self, guint index, gboolean inserted)
{
    IocCell *cell = ioc_notebook_cell(self->book, index);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_set(card, "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
    gtk_widget_add_css_class(card, "notebook-cell");
    gtk_widget_set_overflow(card, GTK_OVERFLOW_HIDDEN);
    GtkWidget *input = make_input(self, cell, card);
    select_on_click(input, card);
    gtk_widget_add_css_class(input, "cell-input");
    g_object_set_data_full(G_OBJECT(card), "input", g_object_ref(input), release_input);
    const char *kind = ioc_cell_kind(cell);
    if (g_str_equal(kind, "markdown") && GTK_IS_TEXT_VIEW(input)) {
        gtk_box_append(GTK_BOX(card), input);
        add_markdown(card, cell, inserted);
    } else {
        gtk_widget_add_css_class(card, "card");
        if (g_str_equal(kind, "code")) {
            if (GTK_SOURCE_IS_VIEW(input) && g_object_get_data(G_OBJECT(self), "iocaste-line-numbers"))
                gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(input), TRUE);
            add_code(card, input, cell);
        } else {
            rail_row(card, input, "source-row", "input-rail");
            GtkLabel *rail = g_object_get_data(G_OBJECT(card), "input-rail");
            gtk_label_set_text(rail, g_str_equal(kind, "raw") ? "Raw" : g_str_equal(kind, "markdown") ? "MD" : "?");
        }
    }

    if (!preview_for(card) && ioc_cell_source_hidden(cell))
        hide_part(card, input, FALSE);

    GtkWidget *previous = index ? gtk_widget_get_parent(card_at(self, index - 1)) : NULL;
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect_object(focus, "enter", G_CALLBACK(focus_enter), card, 0);
    gtk_widget_add_controller(row, focus);
    gtk_widget_set_hexpand(card, TRUE);
    gtk_box_append(GTK_BOX(row), card);
    g_object_bind_property(card, "visible", row, "visible", G_BINDING_SYNC_CREATE);
    g_ptr_array_insert(self->rows, index, card);
    if (self->reading)
        reading_row(self, index);
    name_cells(self, index, index + 1);
    gtk_box_insert_child_after(self->column, row, previous);
}

/* Use idle priority, not frame ticks: compositors may throttle even a mapped
 * window. Edits to the visible prefix shift the unbuilt cells with it. */
static void build_batch(IocWindow *self, guint end)
{
    gint64 until = g_get_monotonic_time() + 4000;
    for (guint i = 0; i < 8 && self->rows->len < end; i++) {
        build_row(self, self->rows->len, FALSE);
        if (g_get_monotonic_time() >= until || g_source_is_destroyed(g_main_current_source()))
            break;
    }
}

static gboolean build_more(gpointer data)
{
    IocWindow *self = data;
    if (self->busy)
        return G_SOURCE_CONTINUE;
    guint count = ioc_notebook_count(self->book);
    build_batch(self, count);
    if (g_source_is_destroyed(g_main_current_source()))
        return G_SOURCE_REMOVE;
    if (self->rows->len == count)
        self->build_source = 0;
    ioc_window_update(self);
    return self->build_source ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void schedule_build(IocWindow *self)
{
    self->build_source = g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, 8, build_more, self, NULL);
}

static gboolean jump_valid(IocWindow *self, const Jump *jump)
{
    return !self->busy && !self->closing && !self->picker && jump->book == self->book &&
           jump->revision == ioc_notebook_revision(self->book) &&
           jump->cell == ioc_notebook_cell(self->book, jump->index) &&
           !adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self));
}

/* Keep a single builder. Skip the inter-batch delay on the way to a user
 * destination, but still yield to input, layout and paint between batches. */
static gboolean build_to_jump(gpointer data)
{
    IocWindow *self = data;
    Jump *jump = pending_jump(self);
    if (jump && jump_valid(self, jump)) {
        build_batch(self, jump->index + 1);
        /* GTK signals during construction may have superseded this request. */
        if (g_source_is_destroyed(g_main_current_source()))
            return G_SOURCE_REMOVE;
        jump = pending_jump(self);
    }
    if (jump && !jump_valid(self, jump)) {
        ioc_editor_cancel_jump(self);
        jump = NULL;
    }
    if (jump && self->rows->len <= jump->index) {
        ioc_window_update(self);
        return G_SOURCE_CONTINUE;
    }
    self->build_source = 0;
    if (self->rows->len < ioc_notebook_count(self->book))
        schedule_build(self);
    g_autofree Jump *arrived = g_object_steal_data(G_OBJECT(self), "iocaste-jump");
    if (arrived)
        arrived->ready(self, arrived->index);
    else if (!self->busy)
        ioc_window_update(self);
    return G_SOURCE_REMOVE;
}

gboolean ioc_editor_defer_jump(IocWindow *self, guint index, IocJumpReady ready)
{
    ioc_editor_cancel_jump(self);
    /* Keep nearby moves synchronous, even with the background builder stopped. */
    if (index < self->rows->len || index - self->rows->len < 4)
        return FALSE;
    Jump *jump = g_new(Jump, 1);
    *jump = (Jump){self->book, ioc_notebook_cell(self->book, index),
                   ioc_notebook_revision(self->book), index, ready};
    g_object_set_data_full(G_OBJECT(self), "iocaste-jump", jump, g_free);
    g_clear_handle_id(&self->build_source, g_source_remove);
    self->build_source = g_idle_add(build_to_jump, self);
    return TRUE;
}

static void jump_ready(IocWindow *self, guint index)
{
    ioc_editor_ensure(self, index);
    GtkWidget *card = card_at(self, index);
    /* go_recent clears visited for Back only. Take the position before
     * selection removes this card from the distinct-location queue. */
    g_autofree graphene_rect_t *position = self->visited ? NULL : g_object_steal_data(G_OBJECT(card), "back-position");
    select_cells(self, index, index, VISIT_JUMP);
    /* An already allocated editor may still be offscreen, even focused, or
     * have stale coordinates just after revealing a folded ancestor. */
    GtkWidget *target = focus_target(self, index);
    if (!focus_without_scroll(self, target))
        return;
    if (position)
        anchor_page(self, card, position);
    else
        defer_scroll(self, target, SCROLL_FOCUS, 0);
}

void ioc_editor_jump(IocWindow *self, guint index)
{
    if (!self->book || self->busy || self->closing || self->picker || !ioc_notebook_cell(self->book, index))
        return;
    if (!ioc_editor_defer_jump(self, index, jump_ready))
        jump_ready(self, index);
}

void ioc_editor_stop(IocWindow *self)
{
    ioc_editor_cancel_jump(self);
    ioc_assist_dismiss(self);
    g_clear_handle_id(&self->build_source, g_source_remove);
}

void ioc_editor_reset(IocWindow *self, IocNotebook *book)
{
    g_return_if_fail(self->phase == IOC_OFF);
    self->structure_epoch++;
    ioc_editor_stop(self);
    ioc_quick_bar_clear(self);
    clear_selection(self);
    ioc_find_reset(self);
    ioc_outline_reset(self);
    ioc_structure_reset(self);
    self->visited = self->last_edit = self->find_origin = NULL;
    g_queue_clear(&self->back);
    gtk_window_set_focus(GTK_WINDOW(self), NULL);
    while (self->rows->len) {
        GtkWidget *card = g_ptr_array_steal_index(self->rows, self->rows->len - 1);
        gtk_box_remove(self->column, gtk_widget_get_parent(card));
    }
    ioc_notebook_free(self->book);
    self->book = book;
    ioc_editor_highlight(self, NULL);
    self->recovered = FALSE;
    self->backing_conflict = FALSE;
    guint count = ioc_notebook_count(book);
    if (count)
        build_row(self, 0, FALSE);
    if (count > 1)
        schedule_build(self);
    ioc_editor_focus(self, 0);
}

void ioc_editor_ensure(IocWindow *self, guint index)
{
    guint count = ioc_notebook_count(self->book);
    while (self->rows->len <= index && self->rows->len < count)
        build_row(self, self->rows->len, FALSE);
    if (self->rows->len == count && !pending_jump(self))
        g_clear_handle_id(&self->build_source, g_source_remove);
}

void ioc_editor_splice(IocWindow *self, guint first, guint remove, guint insert, gboolean edit)
{
    self->structure_epoch++;
    ioc_editor_cancel_jump(self);
    ioc_assist_dismiss(self);
    ioc_quick_bar_clear(self);
    clear_selection(self);
    for (guint i = remove; i; i--) {
        GtkWidget *card = g_ptr_array_steal_index(self->rows, first + i - 1);
        if (self->last_edit == card)
            self->last_edit = NULL;
        if (self->visited == card)
            self->visited = NULL;
        forget(self, card);
        ioc_execution_forget(self, card);
        gtk_box_remove(self->column, gtk_widget_get_parent(card));
    }
    for (guint i = 0; i < insert; i++)
        build_row(self, first + i, edit);
}

void ioc_editor_reorder(IocWindow *self, guint from, guint to)
{
    self->structure_epoch++;
    ioc_editor_cancel_jump(self);
    ioc_quick_bar_clear(self);
    clear_selection(self);
    GtkWidget *card = g_ptr_array_steal_index(self->rows, from);
    g_ptr_array_insert(self->rows, to, card);
    GtkWidget *previous = to ? gtk_widget_get_parent(card_at(self, to - 1)) : NULL;
    gtk_box_reorder_child_after(self->column, gtk_widget_get_parent(card), previous);
    name_cells(self, MIN(from, to), MAX(from, to) + 1);
}

void ioc_editor_advance(IocWindow *self)
{
    guint next = ioc_outline_neighbor(self, self->selected, FALSE);
    if (next != G_MAXUINT) {
        ioc_editor_focus(self, next);
    } else {
        ioc_editor_focus(self, ioc_notebook_count(self->book) - 1);
        gtk_widget_activate_action(GTK_WIDGET(self), "win.insert", "s", "code");
    }
}
