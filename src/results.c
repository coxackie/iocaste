#include "window.h"
#include "results.h"
#include "image.h"
#include "mesh.h"
#include "presentation.h"
#include "text-attrs.h"
#include "viewer.h"
#include "widgets.h"

#include <string.h>



/* Wrapping a large GtkLabel repeatedly measures the entire log at several
 * widths. A bounded text viewport lays out the visible lines first. */
static GtkWidget *log_view(GtkWidget *old, const char *text)
{
    GtkWidget *scroll = old;
    if (!GTK_IS_SCROLLED_WINDOW(scroll)) {
        scroll = gtk_scrolled_window_new();
        GtkWidget *view = gtk_text_view_new();
        /* Word fallback repeatedly scans unbroken streams at the provisional
         * one-pixel width. Use character wrapping as in the full reader. */
        g_object_set(view, "editable", FALSE, "accepts-tab", FALSE, "monospace", TRUE,
                     "im-module", "gtk-im-context-none", "wrap-mode", GTK_WRAP_CHAR, NULL);
        gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, "Scrollable text output",
                                       GTK_ACCESSIBLE_PROPERTY_HAS_POPUP, TRUE, -1);
        gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), FALSE);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 240);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    }
    GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    const char *prior = g_object_get_data(G_OBJECT(view), "log-text");
    if (prior && g_str_has_prefix(text, prior)) {
        const char *suffix = text + strlen(prior);
        if (!*suffix)
            return scroll;
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, suffix, -1);
    } else {
        gtk_text_buffer_set_text(buffer, text, -1);
    }
    g_object_set_data_full(G_OBJECT(view), "log-text", g_strdup(text), g_free);
    return scroll;
}

/* Use Adwaita's foreground palette, not terminal RGBs designed for a
 * particular background. In high contrast leave the foreground to GTK. */
static GdkRGBA foreground(AdwStyleManager *manager, guint code)
{
    static const AdwAccentColor colors[] = {
        ADW_ACCENT_COLOR_SLATE, ADW_ACCENT_COLOR_RED, ADW_ACCENT_COLOR_GREEN, ADW_ACCENT_COLOR_YELLOW,
        ADW_ACCENT_COLOR_BLUE, ADW_ACCENT_COLOR_PURPLE, ADW_ACCENT_COLOR_TEAL, ADW_ACCENT_COLOR_SLATE
    };
    GdkRGBA color;
    adw_accent_color_to_standalone_rgba(colors[code - 30], adw_style_manager_get_dark(manager), &color);
    return color;
}


static void style_label(GtkLabel *label, GArray *spans, AdwStyleManager *manager)
{
    g_autoptr(PangoAttrList) attrs = spans ? pango_attr_list_new() : NULL;
    for (guint i = 0; spans && i < spans->len; i++) {
        const IocSpan *span = &g_array_index(spans, IocSpan, i);
        if (span->bold)
            ioc_add_attr(attrs, span->start, span->end, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        if (span->foreground && !adw_style_manager_get_high_contrast(manager)) {
            GdkRGBA c = foreground(manager, span->foreground);
            ioc_add_attr(attrs, span->start, span->end,
                         pango_attr_foreground_new(c.red * 65535, c.green * 65535, c.blue * 65535));
        }
    }
    gtk_label_set_attributes(label, attrs);
}

static void style_log(GtkTextView *view, GArray *spans, AdwStyleManager *manager)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_remove_all_tags(buffer, &start, &end);
    if (!spans)
        return;
    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
    GtkTextTag *bold = gtk_text_tag_table_lookup(table, "bold");
    if (!bold)
        bold = gtk_text_buffer_create_tag(buffer, "bold", "weight", PANGO_WEIGHT_BOLD, NULL);
    GtkTextTag *colors[8] = { NULL };
    const char *text = g_object_get_data(G_OBJECT(view), "log-text");
    guint byte = 0;
    int offset = 0;
    for (guint i = 0; i < spans->len; i++) {
        const IocSpan *span = &g_array_index(spans, IocSpan, i);
        /* Pango takes byte indices, GtkTextBuffer takes character offsets. */
        offset += g_utf8_strlen(text + byte, span->start - byte);
        gtk_text_buffer_get_iter_at_offset(buffer, &start, offset);
        offset += g_utf8_strlen(text + span->start, span->end - span->start);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, offset);
        byte = span->end;
        if (span->bold)
            gtk_text_buffer_apply_tag(buffer, bold, &start, &end);
        if (span->foreground && !adw_style_manager_get_high_contrast(manager)) {
            GtkTextTag **tag = &colors[span->foreground - 30];
            if (!*tag) {
                char name[16];
                g_snprintf(name, sizeof name, "sgr-%u", span->foreground);
                *tag = gtk_text_tag_table_lookup(table, name);
                if (!*tag)
                    *tag = gtk_text_buffer_create_tag(buffer, name, NULL);
                GdkRGBA color = foreground(manager, span->foreground);
                g_object_set(*tag, "foreground-rgba", &color, NULL);
            }
            gtk_text_buffer_apply_tag(buffer, *tag, &start, &end);
        }
    }
}

static void restyle(AdwStyleManager *manager, GParamSpec *spec, GtkWidget *view)
{
    (void)spec;
    GArray *spans = g_object_get_data(G_OBJECT(view), "output-spans");
    if (GTK_IS_LABEL(view))
        style_label(GTK_LABEL(view), spans, manager);
    else
        style_log(GTK_TEXT_VIEW(view), spans, manager);
}

static void copy_plain(GSimpleAction *action, GVariant *parameter, GtkWidget *view)
{
    (void)action;
    (void)parameter;
    const char *plain = g_object_get_data(G_OBJECT(view), "output-plain");
    if (plain && gtk_widget_get_mapped(view))
        gdk_clipboard_set_text(gtk_widget_get_clipboard(view), plain);
}

static void plain_menu(GtkWidget *view, const char *plain)
{
    const char *prior = g_object_get_data(G_OBJECT(view), "output-plain");
    if (!g_strcmp0(prior, plain))
        return;
    gboolean toggle = !prior || !plain;
    /* Several widget views can share one large clipboard alternative. */
    g_object_set_data_full(G_OBJECT(view), "output-plain", plain ? g_ref_string_new_intern(plain) : NULL,
                           (GDestroyNotify)g_ref_string_release);
    if (!toggle)
        return;
    g_autoptr(GMenu) menu = NULL;
    g_autoptr(GSimpleActionGroup) group = NULL;
    if (plain) {
        menu = g_menu_new();
        g_menu_append(menu, "Copy Plain Text", "output.copy-plain");
        group = g_simple_action_group_new();
        g_autoptr(GSimpleAction) action = g_simple_action_new("copy-plain", NULL);
        g_signal_connect_object(action, "activate", G_CALLBACK(copy_plain), view, 0);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
        const char *hint = "Right-click or press Shift+F10 for Copy Plain Text";
        gtk_widget_set_tooltip_text(view, hint);
        gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, hint,
                                       GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Shift+F10 Menu", -1);
    } else {
        gtk_widget_set_tooltip_text(view, NULL);
        gtk_accessible_reset_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION);
        gtk_accessible_reset_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS);
    }
    gtk_widget_insert_action_group(view, "output", G_ACTION_GROUP(group));
    if (GTK_IS_LABEL(view))
        gtk_label_set_extra_menu(GTK_LABEL(view), G_MENU_MODEL(menu));
    else
        gtk_text_view_set_extra_menu(GTK_TEXT_VIEW(view), G_MENU_MODEL(menu));
}

GtkWidget *ioc_result_text(const char *text, GArray *spans, const char *plain, GtkWidget *old)
{
    GtkWidget *widget, *view;
    if (strlen(text) > 4096) {
        widget = log_view(old, text);
        view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(widget));
    } else if (GTK_IS_LABEL(old)) {
        widget = view = old;
        if (!g_str_equal(gtk_label_get_text(GTK_LABEL(old)), text))
            gtk_label_set_text(GTK_LABEL(old), text);
    } else {
        widget = view = gtk_label_new(text);
        gtk_label_set_selectable(GTK_LABEL(widget), TRUE);
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        gtk_label_set_wrap(GTK_LABEL(widget), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(widget), PANGO_WRAP_WORD_CHAR);
        gtk_widget_add_css_class(widget, "monospace");
    }
    if (spans || g_object_get_data(G_OBJECT(view), "output-spans")) {
        AdwStyleManager *manager = adw_style_manager_get_default();
        if (!g_object_get_data(G_OBJECT(view), "output-theme")) {
            g_signal_connect_object(manager, "notify::dark", G_CALLBACK(restyle), view, 0);
            g_signal_connect_object(manager, "notify::high-contrast", G_CALLBACK(restyle), view, 0);
            g_object_set_data(G_OBJECT(view), "output-theme", GINT_TO_POINTER(1));
        }
        g_object_set_data_full(G_OBJECT(view), "output-spans", spans ? g_array_ref(spans) : NULL,
                               (GDestroyNotify)g_array_unref);
        restyle(manager, NULL, view);
    }
    plain_menu(view, plain);
    return widget;
}

/* The displayed slot owns at most one unparented replacement. Keep it out
 * of layout until ready: even one empty frame moves subsequent cells up. */
typedef struct {
    GtkWidget *previous;  /* Borrowed while previous owns this slot. */
    GtkWidget *next;
    GtkWidget *table_link;  /* Owned until we know whether a literal fallback is needed. */
    IocResultGroup *group;  /* Borrowed only while staged and loading. */
    gboolean loading;
} Frame;

static Frame *frame_of(GtkWidget *slot)
{
    return slot ? g_object_get_data(G_OBJECT(slot), "ioc-frame") : NULL;
}

static void discard_next(Frame *frame)
{
    if (frame->next) {
        frame_of(frame->next)->previous = NULL;
        g_clear_object(&frame->next);
    }
}

static void frame_free(gpointer data)
{
    Frame *frame = data;
    discard_next(frame);
    g_clear_object(&frame->table_link);
    g_free(frame);
}

static void frame_parent(GtkWidget *slot, GParamSpec *spec, Frame *frame)
{
    (void)spec;
    if (!gtk_widget_get_parent(slot))
        discard_next(frame);
}

void ioc_result_loading(GtkWidget *slot)
{
    Frame *frame = g_new0(Frame, 1);
    frame->loading = TRUE;
    g_object_set_data_full(G_OBJECT(slot), "ioc-frame", frame, frame_free);
    g_signal_connect(slot, "notify::parent", G_CALLBACK(frame_parent), frame);
}

gboolean ioc_result_pending(GtkWidget *slot)
{
    Frame *frame = frame_of(slot);
    return frame && (frame->loading || frame->next);
}

/* A direct Output update is a snapshot, unlike a series of captured streams.
 * Own only the candidate slots; the destination can disappear independently. */
struct IocResultGroup {
    GList *views;
    guint waiting;
    gboolean held;
};

typedef struct {
    IocResultGroup *group;
    GtkWidget *box;
    GPtrArray *slots;
} StagedView;

IocResultGroup *ioc_result_group_new(void)
{
    return g_new0(IocResultGroup, 1);
}

gboolean ioc_result_group_pending(const IocResultGroup *group)
{
    return group && (group->waiting || group->held);
}

static void view_gone(gpointer data, GObject *object);

static void unstage(StagedView *view)
{
    IocResultGroup *group = view->group;
    group->views = g_list_remove(group->views, view);
    if (view->box) {
        g_object_set_data(G_OBJECT(view->box), "ioc-staged-view", NULL);
        g_signal_handlers_disconnect_by_data(view->box, view);
        g_object_weak_unref(G_OBJECT(view->box), view_gone, view);
    }
    for (guint i = 0; i < view->slots->len; i++) {
        Frame *frame = frame_of(view->slots->pdata[i]);
        if (frame && frame->group == group) {
            frame->group = NULL;
            group->waiting--;
        }
    }
    g_ptr_array_unref(view->slots);
    g_free(view);
}

void ioc_result_group_free(IocResultGroup *group)
{
    if (!group)
        return;
    while (group->views)
        unstage(group->views->data);
    g_free(group);
}

static void promote(IocResultGroup *group)
{
    while (!ioc_result_group_pending(group) && group->views) {
        StagedView *view = group->views->data;
        GtkWidget *box = view->box;
        GtkWidget *old = gtk_widget_get_first_child(box);
        for (guint i = 0; i < view->slots->len; i++) {
            GtkWidget *slot = view->slots->pdata[i];
            GtkWidget *next = old ? gtk_widget_get_next_sibling(old) : NULL;
            if (slot != old) {
                if (old)
                    ioc_viewer_inherit(slot, old);
                gtk_box_insert_child_after(GTK_BOX(box), slot, old ? old : gtk_widget_get_last_child(box));
                if (old)
                    gtk_box_remove(GTK_BOX(box), old);
            }
            old = next;
        }
        while (old) {
            GtkWidget *next = gtk_widget_get_next_sibling(old);
            gtk_box_remove(GTK_BOX(box), old);
            old = next;
        }
        unstage(view);
    }
}

static void view_gone(gpointer data, GObject *object)
{
    (void)object;
    StagedView *view = data;
    IocResultGroup *group = view->group;
    view->box = NULL;
    unstage(view);
    promote(group);
}

static void view_parent(GtkWidget *box, GParamSpec *spec, StagedView *view)
{
    (void)spec;
    if (!gtk_widget_get_parent(box)) {
        IocResultGroup *group = view->group;
        unstage(view);
        promote(group);
    }
}

/* Hidden 3D alternatives normally wait for map. An unparented replacement
 * cannot map until ready, so start only a definitively selected fallback. */
static gboolean start_fallback(GtkWidget *slot)
{
    gboolean panel = g_object_get_data(G_OBJECT(slot), "ioc-plot") != NULL;
    GtkWidget *image = panel ? gtk_widget_get_first_child(slot) : slot;
    return image && gtk_widget_get_visible(image) && ioc_image_start_alternative(image, panel);
}

void ioc_result_group_hold(IocResultGroup *group)
{
    group->held = TRUE;
}

void ioc_result_group_commit(IocResultGroup *group)
{
    group->held = FALSE;
    promote(group);
}

void ioc_result_group_stage(IocResultGroup *group, GtkWidget *box, GPtrArray *slots)
{
    StagedView *view = g_new(StagedView, 1);
    *view = (StagedView){ group, box, g_ptr_array_ref(slots) };
    group->views = g_list_prepend(group->views, view);
    g_object_set_data(G_OBJECT(box), "ioc-staged-view", view);
    g_object_weak_ref(G_OBJECT(box), view_gone, view);
    g_signal_connect(box, "notify::parent", G_CALLBACK(view_parent), view);
    for (guint i = 0; i < slots->len; i++) {
        GtkWidget *slot = slots->pdata[i];
        Frame *frame = frame_of(slot);
        if ((!frame || !frame->loading) && !gtk_widget_get_parent(slot) && start_fallback(slot)) {
            if (!frame) {
                ioc_result_loading(slot);
                frame = frame_of(slot);
            }
            frame->loading = TRUE;
        }
        if (frame && frame->loading) {
            frame->group = group;
            group->waiting++;
        }
    }
    promote(group);
}

/* Earlier outputs share the text and styling budgets. Even an untruncated
 * bundle can switch alternatives without changing its revision or ordinal. */
static gboolean same_preview(GtkWidget *slot, const IocBlock *block)
{
    if (g_object_get_data(G_OBJECT(slot), "ioc-presentation") || g_object_get_data(G_OBJECT(slot), "widget-panel"))
        return TRUE;
    Frame *frame = frame_of(slot);
    if (frame && frame->next)
        slot = frame->next;
    /* Long text already retains its exact preview for incremental append. */
    gboolean log = GTK_IS_SCROLLED_WINDOW(slot);
    if (log)
        slot = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(slot));
    const char *text = g_object_get_data(G_OBJECT(slot), log ? "log-text" : "ioc-preview");
    GArray *spans = g_object_get_data(G_OBJECT(slot), "output-spans");
    guint count = spans ? spans->len : 0;
    return g_str_equal(text ? text : "", block->text) && count == (block->spans ? block->spans->len : 0) &&
           (!count || !memcmp(spans->data, block->spans->data, count * sizeof(IocSpan)));
}

gboolean ioc_result_matches(GtkWidget *slot, const IocBlock *block)
{
    return slot && block->revision &&
           GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(slot), "revision")) == block->revision && same_preview(slot, block);
}

void ioc_result_group_render(IocResultGroup *group, GtkWidget *box, GPtrArray *blocks)
{
    StagedView *prior = g_object_get_data(G_OBJECT(box), "ioc-staged-view");
    g_autoptr(GPtrArray) slots = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_set_size(slots, blocks->len);
    GtkWidget *old = gtk_widget_get_first_child(box);
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = blocks->pdata[i];
        GtkWidget *staged = prior && i < prior->slots->len ? prior->slots->pdata[i] : NULL;
        if (ioc_result_matches(staged, block))
            slots->pdata[i] = g_object_ref(staged);
        else if (ioc_result_matches(old, block) && !ioc_result_pending(old))
            slots->pdata[i] = g_object_ref(old);
        old = old ? gtk_widget_get_next_sibling(old) : NULL;
    }
    /* Release superseded jobs before reserving decoder capacity, but carry
     * an unchanged in-flight picture across a burst of label-only updates. */
    if (prior)
        unstage(prior);
    for (guint i = 0; i < blocks->len; i++)
        if (!slots->pdata[i])
            slots->pdata[i] = g_object_ref_sink(ioc_result_render(blocks->pdata[i], NULL));
    ioc_result_group_stage(group, box, slots);
}

static GtkWidget *with_table(GtkWidget *text, GtkWidget *link)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    if (text)
        gtk_box_append(GTK_BOX(box), text);
    gtk_box_append(GTK_BOX(box), link);
    return box;
}

gboolean ioc_result_is_text(GtkWidget *child)
{
    if (GTK_IS_SCROLLED_WINDOW(child))
        child = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
    return GTK_IS_LABEL(child) || GTK_IS_TEXT_VIEW(child);
}

/* A producer may also offer non-math LaTeX. Keep the same table shortcut
 * when decoding falls back to text as when text was chosen up front. */
static void table_fallback(GtkWidget *slot, GtkWidget *link)
{
    AdwClamp *clamp = ADW_CLAMP(slot);
    GtkWidget *child = adw_clamp_get_child(clamp);
    if (ioc_result_is_text(child)) {
        g_object_ref(child);
        adw_clamp_set_child(clamp, NULL);
        adw_clamp_set_child(clamp, with_table(child, link));
        g_object_unref(child);
    }
}

void ioc_result_ready(GtkWidget *slot)
{
    Frame *frame = frame_of(slot);
    if (!frame)
        return;
    if (frame->group && start_fallback(slot))
        return;
    frame->loading = FALSE;
    if (frame->table_link) {
        table_fallback(slot, frame->table_link);
        g_clear_object(&frame->table_link);
    }
    if (frame->group) {
        IocResultGroup *group = g_steal_pointer(&frame->group);
        group->waiting--;
        promote(group);
        return;
    }
    GtkWidget *old = frame->previous;
    if (old) {
        GtkBox *box = GTK_BOX(gtk_widget_get_parent(old));
        /* Sample the still-interactive live slot at the swap, not at decode
         * submission. Restored notebook blocks have no live revision. */
        if (g_object_get_data(G_OBJECT(slot), "revision"))
            ioc_viewer_inherit(slot, old);
        gtk_box_insert_child_after(box, slot, old);
        gtk_box_remove(box, old);
    }
}

/* One attachment point for both live and restored MIME bundles. Only the
 * selected representation becomes a widget; the document retains all of them. */
static GtkWidget *render(const IocBlock *block, GtkWidget *old, GtkWidget *card)
{
    GtkWidget *current = old;
    yyjson_val *plot = yyjson_obj_get(block->data, IOC_MESH_MIME);
    if (yyjson_is_obj(plot))
        old = NULL;  /* The preview needs its own unparented fallback. */
    IocImageMode mode = yyjson_is_obj(plot) ? IOC_IMAGE_ALTERNATIVE : IOC_IMAGE_RESULT;
    g_autofree char *plain = NULL;
    if (yyjson_obj_get(block->data, "application/json") || yyjson_obj_get(block->data, "text/markdown") ||
        yyjson_obj_get(block->data, "text/latex"))
        plain = ioc_output_copy_plain(block->data);
    g_autofree char *notice = block->data && !*block->text ? ioc_output_notice(block->data, "Unsupported output") : NULL;
    GtkWidget *widget = block->data ? ioc_image_result(block, plain, notice, mode) : NULL;
    GtkWidget *link = block->record && !yyjson_is_obj(plot) ? ioc_presentation_table_button(block, card) : NULL;
    if (widget && link) {
        Frame *frame = frame_of(widget);
        if (frame && frame->loading)
            frame->table_link = g_object_ref_sink(link);
        else
            table_fallback(widget, link);
    } else if (link) {
        GtkWidget *text = *block->text ? ioc_result_text(block->text, block->spans, plain, NULL) : NULL;
        widget = with_table(text, link);
    } else if (!widget) {
        widget = ioc_result_text(notice ? notice : block->text, block->spans, plain, old);
    }
    if (yyjson_is_obj(plot)) {
        GtkWidget *panel = ioc_viewer_new(plot, widget);
        if (panel != widget)
            g_object_set_data(G_OBJECT(panel), "ioc-plot", GINT_TO_POINTER(1));
        widget = panel;
    }
    g_object_set_data(G_OBJECT(widget), "revision", GUINT_TO_POINTER(block->revision));
    if (!GTK_IS_SCROLLED_WINDOW(widget)) {
        gboolean bundle = block->data || block->revision;
        g_object_set_data_full(G_OBJECT(widget), "ioc-preview", bundle && *block->text ? g_strdup(block->text) : NULL, g_free);
        if (!GTK_IS_LABEL(widget) && block->spans)
            g_object_set_data_full(G_OBJECT(widget), "output-spans", g_array_ref(block->spans), (GDestroyNotify)g_array_unref);
    }
    Frame *shown = frame_of(current), *replacement = frame_of(widget);
    if (shown && !shown->loading && replacement && replacement->loading) {
        discard_next(shown);
        shown->next = g_object_ref_sink(widget);
        replacement->previous = current;
        /* The live accumulator can be rendered again before this job finishes. */
        g_object_set_data(G_OBJECT(current), "revision", GUINT_TO_POINTER(block->revision));
        return current;
    }
    return widget;
}

GtkWidget *ioc_result_render(const IocBlock *block, GtkWidget *old)
{
    return render(block, old, NULL);
}

static GtkWidget *ordinary_slot(GtkWidget *card, guint ordinal)
{
    GtkWidget *box = g_object_get_data(G_OBJECT(card), "output");
    for (GtkWidget *slot = box ? gtk_widget_get_first_child(box) : NULL; slot; slot = gtk_widget_get_next_sibling(slot)) {
        if (GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(slot), "ioc-slot")) != ordinal + 1)
            continue;
        Frame *frame = frame_of(slot);
        if (g_object_get_data(G_OBJECT(slot), "widget-panel") || g_object_get_data(G_OBJECT(slot), "ioc-plot") ||
            (frame && frame->next && g_object_get_data(G_OBJECT(frame->next), "ioc-plot")))
            return NULL;
        return slot;
    }
    return NULL;
}

gboolean ioc_results_choice(GtkWidget *card, guint ordinal, const char **mime)
{
    GtkWidget *slot = ordinary_slot(card, ordinal);
    *mime = slot ? g_object_get_data(G_OBJECT(slot), "ioc-presentation") : NULL;
    return slot != NULL;
}

gboolean ioc_results_present(GtkWidget *card, IocCell *cell, guint ordinal, const char *mime, const char *text)
{
    GtkWidget *old = ordinary_slot(card, ordinal);
    if (!old)
        return FALSE;
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(cell));
    for (guint i = 0; i < blocks->len; i++) {
        const IocBlock *block = g_ptr_array_index(blocks, i);
        if (!block->data || block->ordinal != ordinal)
            continue;
        GtkWidget *widget;
        if (!mime) {
            widget = render(block, NULL, card);
        } else if (text) {
            const char *end;
            g_autofree char *shortened = NULL;
            if (strlen(text) > IOC_OUTPUT_PREVIEW_LIMIT) {
                g_utf8_validate(text, IOC_OUTPUT_PREVIEW_LIMIT, &end);
                shortened = g_strdup_printf("%.*s\n[… output truncated …]", (int)(end - text), text);
            }
            g_autofree char *plain = ioc_output_copy_plain(block->data);
            widget = ioc_result_text(shortened ? shortened : text, NULL, plain, NULL);
        } else {
            widget = ioc_image_selected(block, mime);
        }
        if (!widget)
            return FALSE;
        /* Keep the choice on the slot, never on the notebook or a borrowed
         * block. Removing the old slot also retires any pending frame. */
        g_object_set_data(G_OBJECT(widget), "ioc-slot", GUINT_TO_POINTER(ordinal + 1));
        g_object_set_data_full(G_OBJECT(widget), "ioc-presentation", g_strdup(mime), g_free);
        GtkBox *box = GTK_BOX(gtk_widget_get_parent(old));
        gtk_box_insert_child_after(box, widget, old);
        gtk_box_remove(box, old);
        return TRUE;
    }
    return FALSE;
}

static void show_results(GtkWidget *card, IocCell *cell, IocOutput *live, const GArray *changes)
{
    if (cell)
        ioc_editor_update_prompt(card, cell);
    GtkWidget *box = g_object_get_data(G_OBJECT(card), "output");
    if (!live && !box && !ioc_cell_output_count(cell))
        return;
    g_autoptr(GPtrArray) blocks = live ? ioc_output_blocks(live, cell != NULL)
                                       : ioc_output_saved_blocks(ioc_cell_outputs(cell));
    if (!box) {
        if (!blocks->len)
            return;
        box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(box, "output");
        g_object_set_data(G_OBJECT(card), "output", box);
        gtk_box_append(GTK_BOX(card), box);
    }

    /* An empty live request clears the preceding execution's revisions. Keep
     * unchanged slots (including in-flight decodes) when streams grow. */
    GtkRoot *root = live || changes ? gtk_widget_get_root(card) : NULL;
    IocWidgets *widgets = IOC_IS_WINDOW(root) ? IOC_WINDOW(root)->widgets : NULL;
    GtkWidget *old = gtk_widget_get_first_child(box), *previous = NULL;
    GtkWidget *errors = NULL;
    guint change = 0;
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = g_ptr_array_index(blocks, i);
        guint slot = block->data ? block->ordinal + 1 : 0;
        GtkWidget *next = old ? gtk_widget_get_next_sibling(old) : NULL;
        gboolean keep = FALSE;
        if (changes && old) {
            /* Text runs coalesce and can appear/disappear at the preview
             * limit. Match bundles by output ordinal, not child position. */
            guint prior = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(old), "ioc-slot"));
            while (slot && old && !prior) {
                gtk_box_remove(GTK_BOX(box), old);
                old = next;
                next = old ? gtk_widget_get_next_sibling(old) : NULL;
                prior = old ? GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(old), "ioc-slot")) : 0;
            }
            if (!slot && prior) {
                next = old;
                old = NULL;
            }
            if (slot && slot == prior) {
                while (change < changes->len && g_array_index(changes, guint, change) < block->ordinal)
                    change++;
                keep = (change == changes->len || g_array_index(changes, guint, change) != block->ordinal) &&
                       same_preview(old, block);
                if (!keep) {
                    guint revision = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(old), "revision"));
                    block->revision = revision == G_MAXUINT ? 1 : revision + 1;
                }
            }
        } else {
            keep = ioc_result_matches(old, block);
        }
        GtkWidget *widget = old;
        if (!keep) {
            widget = ioc_widgets_view(widgets, block);
            if (widget)
                g_object_set_data(G_OBJECT(widget), "revision", GUINT_TO_POINTER(block->revision));
            else if (cell && block->error) {
                /* Keep one child per Find target. Put supplemental summaries
                 * outside scrollable tracebacks, with their reader shortcuts. */
                if (!errors)
                    errors = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
                g_autofree char *trace = NULL;
                if (block->trace_len) {
                    trace = g_strndup(block->text, block->trace_len);
                    const char *summary = block->text + block->trace_len;
                    GtkWidget *label = ioc_result_text(*summary == '\n' ? summary + 1 : summary, NULL, NULL, NULL);
                    gtk_box_append(GTK_BOX(errors), label);
                }
                gtk_box_append(GTK_BOX(errors), ioc_presentation_error_button(card, block->ordinal));
                widget = ioc_result_text(trace ? trace : block->text, block->spans, NULL, old);
            } else {
                widget = render(block, old, card);
            }
            /* A new execution or display replacement restores automatic,
             * even when the previous label or log widget was reused. */
            g_object_set_data(G_OBJECT(widget), "ioc-presentation", NULL);
            g_object_set_data(G_OBJECT(widget), "ioc-slot", GUINT_TO_POINTER(slot));
            Frame *frame = frame_of(widget);
            if (frame && frame->next)
                g_object_set_data(G_OBJECT(frame->next), "ioc-slot", GUINT_TO_POINTER(slot));
        }
        if (widget != old) {
            if (old)
                gtk_box_remove(GTK_BOX(box), old);
            gtk_box_insert_child_after(GTK_BOX(box), widget, previous);
        }
        previous = widget;
        old = next;
    }
    while (old) {
        GtkWidget *next = gtk_widget_get_next_sibling(old);
        gtk_box_remove(GTK_BOX(box), old);
        old = next;
    }
    if (errors)
        gtk_box_append(GTK_BOX(box), errors);
    gtk_widget_set_visible(box, blocks->len != 0);
}

void ioc_results_show(GtkWidget *card, IocCell *cell, IocOutput *live)
{
    show_results(card, cell, live, NULL);
}

void ioc_results_patch(GObject *card, IocCell *cell, const GArray *ordinals)
{
    show_results(GTK_WIDGET(card), cell, NULL, ordinals);
}
