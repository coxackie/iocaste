#include "window.h"
#include "nbjson.h"

#include <string.h>

typedef enum { COMPLETE, QUICK, FULL, NEWLINE } Operation;

static const struct { const char *name, *label, *accel; } actions[] = {
    [COMPLETE] = { "complete", "_Complete", "<Control>space" },
    [QUICK] = { "inspect", "_Quick Inspection", "<Control>i" },
    [FULL] = { "inspect-full", "_Full Inspection", "<Control><Shift>i" },
    [NEWLINE] = { "indent-newline", "Insert Indented _Newline", "<Control><Alt>Return" },
};

AdwShortcutsSection *ioc_assist_shortcuts(void)
{
    AdwShortcutsSection *section = adw_shortcuts_section_new("Code Assistance · Idle Kernel");
    for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
        g_autoptr(GString) title = g_string_new(actions[i].label);
        g_string_replace(title, "_", "", 1);
        adw_shortcuts_section_add(section, adw_shortcuts_item_new(title->str, actions[i].accel));
    }
    return section;
}

/* Older notebooks need not have cell IDs. A buffer follows its card across
 * moves, and has a fresh identity even if a deleted cell's ID is reused. */
typedef struct {
    char *id;
    guint64 revision;
} Site;

struct IocAssist {
    GWeakRef window;
    GtkTextView *view;
    Operation operation;
    GCancellable *cancel;
    gint64 deadline;
    GtkPopover *popup;
    GtkListView *list;
    CylleneCompletion *choices;
};

static void release(gpointer data)
{
    IocAssist *a = data;
    g_weak_ref_clear(&a->window);
    g_object_unref(a->cancel);
    g_object_unref(a->view);
    cyllene_completion_free(a->choices);
}

static gboolean popup_focused(IocWindow *self, IocAssist *a)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    return a->popup && focus && gtk_widget_is_ancestor(focus, GTK_WIDGET(a->popup));
}

void ioc_assist_dismiss(IocWindow *self)
{
    IocAssist *a = g_steal_pointer(&self->assist);
    if (!a)
        return;
    g_cancellable_cancel(a->cancel);
    if (a->popup) {
        if (popup_focused(self, a))
            gtk_widget_grab_focus(GTK_WIDGET(a->view));
        gtk_popover_popdown(a->popup);
        gtk_widget_unparent(GTK_WIDGET(a->popup));
    }
    g_rc_box_release_full(a, release);
}

void ioc_assist_update(IocWindow *self, gboolean enabled)
{
    if (self->assist && (!enabled || GTK_WIDGET(self->assist->view) != ioc_editor_input(self, self->selected)))
        ioc_assist_dismiss(self);
    GtkTextView *view = enabled ? GTK_TEXT_VIEW(ioc_editor_input(self, self->selected)) : NULL;
    gboolean selection = view && gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view));
    for (guint i = 0; i < G_N_ELEMENTS(actions); i++)
        ioc_window_enable(self, actions[i].name, enabled && !(i == NEWLINE && selection));
}

static gboolean focused(IocWindow *self, IocAssist *a)
{
    GtkWidget *view = GTK_WIDGET(a->view);
    return gtk_window_is_active(GTK_WINDOW(self)) && gtk_widget_get_mapped(view) &&
           (gtk_window_get_focus(GTK_WINDOW(self)) == view || popup_focused(self, a));
}

static void focus_changed(IocWindow *self, GParamSpec *property, gpointer data)
{
    (void)property;
    (void)data;
    if (self->assist && !focused(self, self->assist))
        ioc_assist_dismiss(self);
}

static void site_free(gpointer data)
{
    Site *site = data;
    g_free(site->id);
    g_free(site);
}

static void invalidate(GtkTextBuffer *buffer, IocWindow *self)
{
    if (self->assist && gtk_text_view_get_buffer(self->assist->view) == buffer)
        ioc_assist_dismiss(self);
}

static void changed(GtkTextBuffer *buffer, IocWindow *self)
{
    Site *site = g_object_get_data(G_OBJECT(buffer), "assist-site");
    site->revision++;
    invalidate(buffer, self);
}

static void mark_set(GtkTextBuffer *buffer, GtkTextIter *iter, GtkTextMark *mark, IocWindow *self)
{
    (void)iter;
    if (mark == gtk_text_buffer_get_insert(buffer) || mark == gtk_text_buffer_get_selection_bound(buffer))
        invalidate(buffer, self);
}

static CylleneEditorRequest snapshot(IocWindow *self, GtkTextBuffer *buffer, char **text)
{
    Site *site = g_object_get_data(G_OBJECT(buffer), "assist-site");
    if (!site) {
        site = g_new0(Site, 1);
        site->id = g_uuid_string_random();
        g_object_set_data_full(G_OBJECT(buffer), "assist-site", site, site_free);
        g_signal_connect_object(buffer, "changed", G_CALLBACK(changed), self, 0);
        g_signal_connect_object(buffer, "mark-set", G_CALLBACK(mark_set), self, 0);
    }
    GtkTextIter start, end, cursor, anchor;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    gtk_text_buffer_get_iter_at_mark(buffer, &anchor, gtk_text_buffer_get_selection_bound(buffer));
    return (CylleneEditorRequest){
        .code = *text, .cell_id = site->id, .revision = site->revision, .token = self->assist_token,
        .cursor_pos = gtk_text_iter_get_offset(&cursor), .anchor = gtk_text_iter_get_offset(&anchor),
    };
}

static gboolean current(IocWindow *self, const CylleneEditorReply *reply)
{
    IocAssist *a = self->assist;
    CylleneSession *session = ioc_execution_idle_session(self);
    if (!a || !session || self->busy || self->closing || !focused(self, a) ||
        GTK_WIDGET(a->view) != ioc_editor_input(self, self->selected) || !gtk_text_view_get_editable(a->view))
        return FALSE;
    g_autofree char *text = NULL;
    CylleneEditorRequest live = snapshot(self, gtk_text_view_get_buffer(a->view), &text);
    return cyllene_session_editor_is_current(session, reply, &live);
}

static void replace(IocWindow *self, int from, int to, const char *text)
{
    GtkTextView *view = self->assist->view;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    ioc_assist_dismiss(self);
    GtkTextIter first, last;
    gtk_text_buffer_get_iter_at_offset(buffer, &first, from);
    gtk_text_buffer_get_iter_at_offset(buffer, &last, to);
    g_autofree char *old = gtk_text_buffer_get_text(buffer, &first, &last, TRUE);
    if (g_str_equal(old, text)) {
        gtk_text_buffer_place_cursor(buffer, &last);
    } else {
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &first, &last);
        gtk_text_buffer_insert(buffer, &first, text, -1);
        gtk_text_buffer_place_cursor(buffer, &first);
        gtk_text_buffer_end_user_action(buffer);
    }
    gtk_text_view_scroll_mark_onscreen(view, gtk_text_buffer_get_insert(buffer));
}

static void accept_match(GtkListView *list, guint position, IocWindow *self)
{
    IocAssist *a = self->assist;
    if (!a || a->list != list || position >= g_list_model_get_n_items(G_LIST_MODEL(gtk_list_view_get_model(list))))
        return;
    /* Keep the chosen string alive through popdown and the buffer signals. */
    g_autoptr(CylleneCompletion) choices = g_steal_pointer(&a->choices);
    if (current(self, &choices->reply))
        replace(self, choices->cursor_start, choices->cursor_end, choices->matches[position]);
    else
        ioc_assist_dismiss(self);
}

static void closed(GtkPopover *popup, IocWindow *self)
{
    if (self->assist && self->assist->popup == popup)
        ioc_assist_dismiss(self);
}

static void present(IocWindow *self, GtkWidget *child, const char *name, const char *announcement)
{
    IocAssist *a = self->assist;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(a->view);
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
    GdkRectangle rect;
    gtk_text_view_get_iter_location(a->view, &iter, &rect);
    gtk_text_view_buffer_to_window_coords(a->view, GTK_TEXT_WINDOW_WIDGET, rect.x, rect.y, &rect.x, &rect.y);
    rect.width = 1;
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_max_content_height(scroll, 280);
    gtk_scrolled_window_set_max_content_width(scroll, 580);
    gtk_scrolled_window_set_propagate_natural_height(scroll, TRUE);
    gtk_scrolled_window_set_propagate_natural_width(scroll, TRUE);
    gtk_scrolled_window_set_child(scroll, child);
    GtkPopover *popup = a->popup = GTK_POPOVER(gtk_popover_new());
    gtk_widget_set_parent(GTK_WIDGET(popup), GTK_WIDGET(a->view));
    gtk_popover_set_pointing_to(popup, &rect);
    gtk_popover_set_autohide(popup, FALSE);  /* Keep typing in the source view. */
    gtk_popover_set_child(popup, GTK_WIDGET(scroll));
    gtk_accessible_update_property(GTK_ACCESSIBLE(popup), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    g_signal_connect_object(popup, "closed", G_CALLBACK(closed), self, 0);
    gtk_popover_popup(popup);
    gtk_accessible_announce(GTK_ACCESSIBLE(child), announcement, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

static void setup_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer data)
{
    (void)factory;
    (void)data;
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(label, "monospace");
    gtk_list_item_set_child(item, label);
}

static void bind_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer data)
{
    (void)factory;
    (void)data;
    GtkStringObject *match = gtk_list_item_get_item(item);
    gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(item)), gtk_string_object_get_string(match));
}

static void show_matches(IocWindow *self, CylleneCompletion *choices)
{
    IocAssist *a = self->assist;
    a->choices = choices;
    guint count = 0;
    while (choices->matches[count] && *choices->matches[count])
        count++;
    if (!count || choices->matches[count]) {
        ioc_assist_dismiss(self);
        return;
    }
    GtkStringList *strings = gtk_string_list_new(choices->matches);
    GtkSingleSelection *selection = gtk_single_selection_new(G_LIST_MODEL(strings));
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(setup_item), NULL);
    g_signal_connect(factory, "bind", G_CALLBACK(bind_item), NULL);
    GtkWidget *list = gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory);
    a->list = GTK_LIST_VIEW(list);
    gtk_list_view_set_single_click_activate(a->list, TRUE);
    gtk_widget_set_size_request(list, 270, -1);
    g_signal_connect_object(list, "activate", G_CALLBACK(accept_match), self, 0);
    g_autofree char *message = g_strdup_printf("%u completions. %s", count, choices->matches[0]);
    present(self, list, "Completions", message);
}

static void show_help(IocWindow *self, CylleneInspection *help)
{
    /* Read the original MIME value so split text and embedded NULs survive. */
    const char *json = help->reply.content_json;
    g_autoptr(yyjson_doc) doc = help->found ? yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW) : NULL;
    yyjson_val *data = yyjson_obj_get(yyjson_doc_get_root(doc), "data");
    g_autofree char *text = ioc_output_plain_text(yyjson_obj_get(data, "text/plain"));
    if (!*text) {
        ioc_assist_dismiss(self);
        return;
    }
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 72);
    gtk_widget_add_css_class(label, "monospace");
    present(self, label, "Kernel help", "Kernel help. Press F6 to select text.");
}

static gboolean contains_nul(yyjson_val *value)
{
    return yyjson_is_str(value) && memchr(yyjson_get_str(value), 0, yyjson_get_len(value));
}

/* JSON-GLib exposes NUL-terminated strings. Never substitute the visible
 * prefix of a candidate or indent whose original value contains U+0000. */
static gboolean safe_edit(const char *json)
{
    if (!strstr(json, "\\u0000"))
        return TRUE;
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!root || contains_nul(yyjson_obj_get(root, "status")) || contains_nul(yyjson_obj_get(root, "indent")))
        return FALSE;
    size_t i, n;
    yyjson_val *match;
    yyjson_arr_foreach(yyjson_obj_get(root, "matches"), i, n, match) {
        if (contains_nul(match))
            return FALSE;
    }
    return TRUE;
}

static void received(GObject *source, GAsyncResult *result, gpointer data)
{
    IocAssist *a = data;
    CylleneSession *session = CYLLENE_SESSION(source);
    g_autoptr(IocWindow) self = g_weak_ref_get(&a->window);
    g_autoptr(GError) error = NULL;
    g_autoptr(CylleneCompletion) choices = NULL;
    g_autoptr(CylleneInspection) help = NULL;
    g_autoptr(CylleneCompleteness) status = NULL;
    if (a->operation == COMPLETE)
        choices = cyllene_session_complete_finish(session, result, &error);
    else if (a->operation == NEWLINE)
        status = cyllene_session_is_complete_finish(session, result, &error);
    else
        help = cyllene_session_inspect_finish(session, result, &error);

    if (self && self->assist == a) {
        const CylleneEditorReply *reply = choices ? &choices->reply : help ? &help->reply : status ? &status->reply : NULL;
        if (!reply || session != ioc_execution_idle_session(self) ||
            g_get_monotonic_time() >= a->deadline || !current(self, reply) ||
            (!help && !safe_edit(reply->content_json))) {
            ioc_assist_dismiss(self);
            if (error && (error->domain != G_IO_ERROR || error->code == G_IO_ERROR_CLOSED ||
                          error->code == G_IO_ERROR_FAILED) && session == ioc_execution_idle_session(self)) {
                ioc_execution_stop(self, FALSE);
                ioc_window_error(self, "Kernel Connection Lost", error->message);
            }
        } else if (choices) {
            show_matches(self, g_steal_pointer(&choices));
        } else if (help) {
            show_help(self, help);
        } else if (status->status == CYLLENE_INCOMPLETE && status->indent && *status->indent) {
            g_autofree char *newline = g_strconcat("\n", status->indent, NULL);
            replace(self, reply->snapshot.cursor_pos, reply->snapshot.cursor_pos, newline);
        } else {
            ioc_assist_dismiss(self);
        }
    }
    g_rc_box_release_full(a, release);
}

static void query(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    ioc_assist_dismiss(self);
    CylleneSession *session = ioc_execution_idle_session(self);
    GtkWidget *input = ioc_editor_input(self, self->selected);
    if (!session || !GTK_IS_TEXT_VIEW(input) || !gtk_widget_grab_focus(input))
        return;
    GtkTextView *view = GTK_TEXT_VIEW(input);
    Operation op = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(action), "operation"));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    if (!gtk_text_view_get_editable(view) || (op == NEWLINE && gtk_text_buffer_get_has_selection(buffer)))
        return;
    self->assist_token++;
    g_autofree char *text = NULL;
    CylleneEditorRequest request = snapshot(self, buffer, &text);
    request.timeout_ms = op == NEWLINE ? 2000 : 20000;
    /* Window and callback hold independent references. A dismissed request can
     * finish after its successor, its cell's deletion or window disposal. */
    IocAssist *a = self->assist = g_rc_box_new0(IocAssist);
    g_weak_ref_init(&a->window, self);
    a->view = g_object_ref(view);
    a->cancel = g_cancellable_new();
    a->operation = op;
    a->deadline = g_get_monotonic_time() + request.timeout_ms * 1000;
    g_rc_box_acquire(a);
    if (op == COMPLETE)
        cyllene_session_complete_async(session, &request, a->cancel, received, a);
    else if (op == NEWLINE)
        cyllene_session_is_complete_async(session, &request, a->cancel, received, a);
    else
        cyllene_session_inspect_async(session, &request, op == FULL, a->cancel, received, a);
}

void ioc_assist_setup(IocWindow *self, GMenu *menu)
{
    g_autoptr(GMenu) submenu = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
        g_autoptr(GSimpleAction) action = g_simple_action_new(actions[i].name, NULL);
        g_object_set_data(G_OBJECT(action), "operation", GUINT_TO_POINTER(i));
        g_signal_connect_object(action, "activate", G_CALLBACK(query), self, 0);
        g_action_map_add_action(G_ACTION_MAP(self), G_ACTION(action));
        g_autofree char *name = g_strconcat("win.", actions[i].name, NULL);
        g_autoptr(GMenuItem) item = g_menu_item_new(actions[i].label, name);
        g_menu_item_set_attribute(item, "accel", "s", actions[i].accel);
        g_menu_append_item(submenu, item);
    }
    g_menu_append_submenu(menu, "Code _Assistance", G_MENU_MODEL(submenu));
    g_signal_connect(self, "notify::focus-widget", G_CALLBACK(focus_changed), NULL);
    g_signal_connect(self, "notify::is-active", G_CALLBACK(focus_changed), NULL);
}

gboolean ioc_assist_key(GtkWidget *input, guint keyval, GdkModifierType state)
{
    IocWindow *self = IOC_WINDOW(gtk_widget_get_ancestor(input, IOC_TYPE_WINDOW));
    if (!self || self->reading || !self->rows || ioc_editor_input(self, self->selected) != input)
        return FALSE;
    gboolean enter = keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter;
    gboolean inspect = keyval == GDK_KEY_i || keyval == GDK_KEY_I;
    int op = -1;
    if (state == GDK_CONTROL_MASK && (keyval == GDK_KEY_space || keyval == GDK_KEY_KP_Space))
        op = COMPLETE;
    else if (inspect && state == GDK_CONTROL_MASK)
        op = QUICK;
    else if (inspect && state == (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        op = FULL;
    else if (enter && state == (GDK_CONTROL_MASK | GDK_ALT_MASK))
        op = NEWLINE;
    if (op >= 0) {
        GAction *action = g_action_map_lookup_action(G_ACTION_MAP(self), actions[op].name);
        if (g_action_get_enabled(action))
            g_action_activate(action, NULL);
        else if (!self->busy && !self->closing && !ioc_execution_idle_session(self))
            adw_toast_overlay_add_toast(self->overlay, adw_toast_new("Code assistance needs a running, idle kernel"));
        return TRUE;
    }
    IocAssist *a = self->assist;
    if (!a || state)
        return FALSE;
    if (keyval == GDK_KEY_Escape) {
        ioc_assist_dismiss(self);
        return TRUE;
    }
    if (!a->list)
        return a->popup && keyval == GDK_KEY_F6 && gtk_widget_child_focus(GTK_WIDGET(a->popup), GTK_DIR_TAB_FORWARD);
    GtkSingleSelection *model = GTK_SINGLE_SELECTION(gtk_list_view_get_model(a->list));
    guint pos = gtk_single_selection_get_selected(model);
    if (enter) {
        accept_match(a->list, pos, self);
        return TRUE;
    }
    if (keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up)
        pos = pos ? pos - 1 : 0;
    else if (keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down)
        pos = MIN(pos + 1, g_list_model_get_n_items(G_LIST_MODEL(model)) - 1);
    else
        return FALSE;
    gtk_single_selection_set_selected(model, pos);
    gtk_list_view_scroll_to(a->list, pos, GTK_LIST_SCROLL_NONE, NULL);
    gtk_accessible_announce(GTK_ACCESSIBLE(a->list), a->choices->matches[pos], GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
    return TRUE;
}
