#include "interaction.h"

#include <string.h>

/* A window owns at most one presentation. Neither the async callback nor a
 * closing dialog owns the window. Old controls must match by identity, even
 * when two successive prompts are for the same card. */
typedef struct {
    AdwDialog *dialog;
    GtkBox *body;
    GtkWidget *submit;
    CylleneSession *session;
    GtkWidget *card;

    CylleneInput *input;
    GtkWidget *entry, *warning;

    GCancellable *cancel;
    CylleneHistory *history;
    GtkWidget *load;
    GtkDropDown *choices;
    GtkTextBuffer *preview, *target;
    guint64 revision;
    int cursor, anchor;
} Panel;

typedef struct {
    IocNotebook *book;
    guint64 serial;
    Panel *panel;
} Interaction;

static Interaction *interaction(IocWindow *self)
{
    return g_object_get_data(G_OBJECT(self), "ioc-interaction");
}

static Panel *active(IocWindow *self)
{
    Interaction *state = interaction(self);
    return state ? state->panel : NULL;
}

static gboolean allowed(IocWindow *self)
{
    g_autoptr(GVariant) state = g_action_group_get_action_state(G_ACTION_GROUP(self), "allow-input");
    return state && g_variant_get_boolean(state) && !self->reading;
}

CylleneRunPolicy ioc_interaction_policy(IocWindow *self, CylleneExecution *options,
                                        CylleneInputFunc responder)
{
    CylleneRunPolicy policy = CYLLENE_RUN_POLICY_INIT;
    options->timeout_ms = 0;
    if (allowed(self) && responder) {
        policy.on_input = responder;
        policy.input_timeout_ms = 120000;
        options->timeout_ms = 300000;
    }
    return policy;
}

typedef enum { RELEASE, CANCEL, ALREADY_CLOSED } Dismissal;

static void dismiss(Interaction *state, Dismissal reason)
{
    Panel *p = g_steal_pointer(&state->panel);
    if (!p)
        return;
    if (p->input) {
        if (reason != RELEASE)
            cyllene_session_cancel_input(p->session, p->input, NULL);
        gtk_editable_set_editable(GTK_EDITABLE(p->entry), FALSE);
        gtk_editable_set_text(GTK_EDITABLE(p->entry), "");
        gtk_widget_set_sensitive(p->entry, FALSE);
        cyllene_input_unref(p->input);
    } else {
        if (p->cancel)
            g_cancellable_cancel(p->cancel);
        g_clear_object(&p->cancel);
        gtk_drop_down_set_model(p->choices, NULL);
        gtk_text_buffer_set_text(p->preview, "", 0);
        cyllene_history_free(p->history);
    }
    gtk_widget_set_sensitive(p->submit, FALSE);
    if (reason != ALREADY_CLOSED)
        adw_dialog_force_close(p->dialog);
    g_object_unref(p->dialog);
    g_object_unref(p->card);
    g_object_unref(p->session);
    g_free(p);
}

static void close_attempt(AdwDialog *dialog, IocWindow *self)
{
    Panel *p = active(self);
    if (!p || p->dialog != dialog)
        return;
    /* Only a user close (including Escape) stops the queue. A revoked
     * handle may lose the race with the reply; never send a second signal. */
    g_autoptr(CylleneInput) prompt = p->input ? cyllene_input_ref(p->input) : NULL;
    dismiss(interaction(self), CANCEL);
    if (prompt)
        ioc_execution_interrupt(self, prompt);
}

static void closed(AdwDialog *dialog, IocWindow *self)
{
    Panel *p = active(self);
    if (p && p->dialog == dialog)
        dismiss(interaction(self), ALREADY_CLOSED);
}

static void cancel_clicked(GtkButton *button, AdwDialog *dialog)
{
    (void)button;
    adw_dialog_close(dialog);
}

static GtkWidget *label(const char *text)
{
    GtkWidget *widget = gtk_label_new(text);
    gtk_label_set_wrap(GTK_LABEL(widget), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(widget), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(GTK_LABEL(widget), 0);
    return widget;
}

static Panel *panel_new(IocWindow *self, CylleneSession *session, guint index,
                        const char *title, const char *cancel_label, const char *button)
{
    Panel *p = g_new0(Panel, 1);
    p->session = g_object_ref(session);
    p->card = g_object_ref(g_ptr_array_index(self->rows, index));
    p->dialog = g_object_ref_sink(adw_dialog_new());
    adw_dialog_set_title(p->dialog, title);
    adw_dialog_set_content_width(p->dialog, 460);
    /* Don't wait for the close animation to revoke a prompt or query. */
    adw_dialog_set_can_close(p->dialog, FALSE);
    g_signal_connect_object(p->dialog, "close-attempt", G_CALLBACK(close_attempt), self, 0);
    g_signal_connect_object(p->dialog, "closed", G_CALLBACK(closed), self, 0);

    AdwToolbarView *layout = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    AdwHeaderBar *bar = ADW_HEADER_BAR(adw_header_bar_new());
    adw_header_bar_set_show_start_title_buttons(bar, FALSE);
    adw_header_bar_set_show_end_title_buttons(bar, FALSE);
    GtkWidget *cancel = gtk_button_new_with_mnemonic(cancel_label);
    g_signal_connect_object(cancel, "clicked", G_CALLBACK(cancel_clicked), p->dialog, 0);
    adw_header_bar_pack_start(bar, cancel);
    p->submit = gtk_button_new_with_mnemonic(button);
    gtk_widget_add_css_class(p->submit, "suggested-action");
    adw_header_bar_pack_end(bar, p->submit);
    adw_toolbar_view_add_top_bar(layout, GTK_WIDGET(bar));
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    p->body = GTK_BOX(body);
    gtk_widget_set_margin_start(body, 18);
    gtk_widget_set_margin_end(body, 18);
    gtk_widget_set_margin_top(body, 12);
    gtk_widget_set_margin_bottom(body, 18);
    adw_toolbar_view_set_content(layout, body);
    adw_dialog_set_child(p->dialog, GTK_WIDGET(layout));
    g_autofree char *origin = g_strdup_printf("Kernel: %s · Cell %u", ioc_notebook_kernel(self->book), index + 1);
    GtkWidget *source = label(origin);
    gtk_widget_add_css_class(source, "heading");
    gtk_box_append(p->body, source);
    return p;
}

static gboolean editing(IocWindow *self)
{
    return !self->reading && !self->busy && !self->picker && !self->closing;
}

static gboolean input_target(IocWindow *self, GtkWidget *card, guint *index)
{
    return editing(self) && allowed(self) && self->phase == IOC_BUSY && self->execution &&
           gtk_widget_get_mapped(GTK_WIDGET(self)) && g_ptr_array_find(self->rows, card, index) &&
           ioc_execution_pending(self, card);
}

static gboolean password_hint(void)
{
    guint timeout;
    g_object_get(gtk_settings_get_default(), "gtk-entry-password-hint-timeout", &timeout, NULL);
    return timeout != 0;
}

GtkWidget *ioc_interaction_entry_new(gboolean password)
{
    if (password && password_hint())
        return NULL;
    GtkWidget *entry = password ? gtk_password_entry_new() : gtk_entry_new();
    GtkEditable *editable = GTK_EDITABLE(entry);
    GtkText *text = GTK_TEXT(gtk_editable_get_delegate(editable));
    gtk_editable_set_enable_undo(editable, FALSE);
    gtk_text_set_input_hints(text, GTK_INPUT_HINT_PRIVATE | GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI);
    gtk_text_set_truncate_multiline(text, FALSE);
    if (password) {
        /* The delegate's Show Text menu action is independent of the peek icon. */
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), FALSE);
        gtk_text_set_extra_menu(text, NULL);
        gtk_widget_action_set_enabled(GTK_WIDGET(text), "misc.toggle-visibility", FALSE);
        gtk_widget_action_set_enabled(GTK_WIDGET(text), "clipboard.copy", FALSE);
        gtk_widget_action_set_enabled(GTK_WIDGET(text), "clipboard.cut", FALSE);
    }
    gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   password ? "Kernel password" : "Kernel input", -1);
    return entry;
}

static void hint_changed(GtkSettings *settings, GParamSpec *spec, IocWindow *self)
{
    (void)settings;
    (void)spec;
    Panel *p = active(self);
    if (p && p->input && cyllene_input_password(p->input) && password_hint())
        dismiss(interaction(self), CANCEL);
}

static void send_input(GtkWidget *sender, IocWindow *self)
{
    Panel *p = active(self);
    if (!p || !p->input || (sender != p->entry && sender != p->submit))
        return;
    if (!input_target(self, p->card, NULL)) {
        dismiss(interaction(self), CANCEL);
        return;
    }
    GtkEditable *entry = GTK_EDITABLE(p->entry);
    const char *text = gtk_editable_get_text(entry);
    g_autoptr(GError) error = NULL;
    /* The only copy is consumed and wiped by Cyllene, including on rejection. */
    cyllene_session_reply_input_take(p->session, p->input, g_strdup(text), strlen(text), &error);
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT)) {
        gtk_editable_set_text(entry, "");
        gtk_widget_set_visible(p->warning, TRUE);
        gtk_widget_grab_focus(p->entry);
        return;
    }
    dismiss(interaction(self), RELEASE);
}

void ioc_interaction_input(IocWindow *self, GtkWidget *card, CylleneSession *session,
                           CylleneInput *input, CylleneInputEvent event)
{
    Interaction *state = interaction(self);
    Panel *p = active(self);
    if (event == CYLLENE_INPUT_CLOSED) {
        if (p && p->session == session && p->input == input)
            dismiss(state, RELEASE);
        return;
    }
    guint index;
    if (!state || p || state->book != self->book || !input_target(self, card, &index) ||
        adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self))) {
        cyllene_session_cancel_input(session, input, NULL);
        return;
    }
    gboolean password = cyllene_input_password(input);
    GtkWidget *entry = ioc_interaction_entry_new(password);
    if (!entry) {
        cyllene_session_cancel_input(session, input, NULL);
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new("Cannot safely hide password input"));
        return;
    }
    p = panel_new(self, session, index, password ? "Kernel Password" : "Kernel Input",
                  "_Interrupt and Stop Queue", "_Send");
    p->input = cyllene_input_ref(input);
    p->entry = entry;
    GtkWidget *prompt = label(cyllene_input_prompt(input));
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_policy(scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(scroll, TRUE);
    gtk_scrolled_window_set_max_content_height(scroll, 140);
    gtk_scrolled_window_set_child(scroll, prompt);
    gtk_box_append(p->body, GTK_WIDGET(scroll));
    gtk_box_append(p->body, entry);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_RELATION_DESCRIBED_BY, prompt, NULL, -1);
    p->warning = label("Enter a single line of at most 16 KiB.");
    gtk_widget_add_css_class(p->warning, "error");
    gtk_widget_set_visible(p->warning, FALSE);
    gtk_box_append(p->body, p->warning);
    gtk_box_append(p->body, label("Only reply to a trusted kernel. It can save or display your answer. "
                                  "Closing this prompt requests an interrupt and stops all queued cells."));
    g_signal_connect_object(entry, "activate", G_CALLBACK(send_input), self, 0);
    g_signal_connect_object(p->submit, "clicked", G_CALLBACK(send_input), self, 0);
    adw_dialog_set_focus(p->dialog, entry);
    state->panel = p;
    adw_dialog_present(p->dialog, GTK_WIDGET(self));
}

static GtkTextBuffer *history_target(IocWindow *self)
{
    CylleneSession *session = ioc_execution_idle_session(self);
    if (!editing(self) || !session || cyllene_session_comm_state(session) != CYLLENE_COMM_READY ||
        self->selected >= self->rows->len || gtk_bitset_get_size(self->selection) != 1)
        return NULL;
    GtkWidget *card = g_ptr_array_index(self->rows, self->selected);
    GtkWidget *view = ioc_editor_input(self, self->selected);
    IocCell *cell = ioc_notebook_cell(self->book, self->selected);
    if (!GTK_IS_TEXT_VIEW(view) || !gtk_text_view_get_editable(GTK_TEXT_VIEW(view)) ||
        !g_str_equal(ioc_cell_kind(cell), "code") || g_object_get_data(G_OBJECT(card), "show-source"))
        return NULL;
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
}

static int offset(GtkTextBuffer *buffer, GtkTextMark *mark)
{
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark(buffer, &iter, mark);
    return gtk_text_iter_get_offset(&iter);
}

static gboolean history_current(IocWindow *self, Panel *p)
{
    return interaction(self)->book == self->book && p->session == ioc_execution_idle_session(self) &&
           history_target(self) == p->target && g_ptr_array_index(self->rows, self->selected) == p->card &&
           ioc_notebook_revision(self->book) == p->revision &&
           offset(p->target, gtk_text_buffer_get_insert(p->target)) == p->cursor &&
           offset(p->target, gtk_text_buffer_get_selection_bound(p->target)) == p->anchor &&
           (!p->history || cyllene_session_history_is_current(p->session, p->history, interaction(self)->serial));
}

static const CylleneHistoryRow *selected_row(Panel *p)
{
    guint selected = gtk_drop_down_get_selected(p->choices);
    return p->history && selected ? cyllene_history_row(p->history, selected - 1) : NULL;
}

static void preview_row(GtkDropDown *choices, GParamSpec *spec, IocWindow *self)
{
    (void)spec;
    Panel *p = active(self);
    if (!p || p->choices != choices)
        return;
    if (!history_current(self, p)) {
        dismiss(interaction(self), RELEASE);
        return;
    }
    const CylleneHistoryRow *row = selected_row(p);
    gtk_text_buffer_set_text(p->preview, row ? row->input : "", -1);
    gtk_widget_set_sensitive(p->submit, row && *row->input);
}

static void insert_row(GtkButton *button, IocWindow *self)
{
    Panel *p = active(self);
    if (!p || GTK_WIDGET(button) != p->submit)
        return;
    const CylleneHistoryRow *row = selected_row(p);
    if (!row || !*row->input || !history_current(self, p)) {
        dismiss(interaction(self), RELEASE);
        return;
    }
    /* Editing emits synchronous document updates. Retain only the chosen
     * result through the edit and detach the presentation first. */
    g_autoptr(CylleneHistory) history = g_steal_pointer(&p->history);
    g_autoptr(GtkTextBuffer) buffer = g_object_ref(p->target);
    dismiss(interaction(self), RELEASE);
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete_selection(buffer, FALSE, TRUE);
    gtk_text_buffer_insert_at_cursor(buffer, row->input, -1);
    gtk_text_buffer_end_user_action(buffer);
    GtkTextView *view = GTK_TEXT_VIEW(ioc_editor_input(self, self->selected));
    gtk_text_view_scroll_mark_onscreen(view, gtk_text_buffer_get_insert(buffer));
}

typedef struct {
    GWeakRef window;
    guint64 serial;
} Query;

static void history_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autofree Query *query = data;
    g_autoptr(IocWindow) self = g_weak_ref_get(&query->window);
    g_weak_ref_clear(&query->window);
    CylleneSession *session = CYLLENE_SESSION(source);
    g_autoptr(GError) error = NULL;
    g_autoptr(CylleneHistory) history = cyllene_session_history_finish(session, result, &error);
    Panel *p = self ? active(self) : NULL;
    if (!p || !p->cancel || p->session != session || interaction(self)->serial != query->serial)
        return;
    p->history = g_steal_pointer(&history);
    if (!history_current(self, p) || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        dismiss(interaction(self), RELEASE);
        return;
    }
    gtk_widget_set_visible(p->load, FALSE);
    if (!p->history || !cyllene_history_count(p->history)) {
        const char *message = !error ? "No history returned." :
            g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) ? "History request timed out." :
            "Could not retrieve kernel history.";
        gtk_text_buffer_set_text(p->preview, message, -1);
        return;
    }
    /* GtkDropDown auto-selects the first item. Never preselect actual code. */
    g_autoptr(GtkStringList) items = gtk_string_list_new(NULL);
    gtk_string_list_append(items, "Choose an entry…");
    for (guint i = 0; i < cyllene_history_count(p->history); i++) {
        const CylleneHistoryRow *row = cyllene_history_row(p->history, i);
        g_autofree char *name = g_strdup_printf("Session %" G_GINT64_FORMAT " · Line %" G_GINT64_FORMAT,
                                                row->session, row->line);
        gtk_string_list_append(items, name);
    }
    gtk_drop_down_set_model(p->choices, G_LIST_MODEL(items));
    gtk_text_buffer_set_text(p->preview, "Select an entry to preview its code.", -1);
    gtk_widget_set_visible(GTK_WIDGET(p->choices), TRUE);
    g_signal_connect_object(p->choices, "notify::selected", G_CALLBACK(preview_row), self, 0);
    gtk_widget_grab_focus(GTK_WIDGET(p->choices));
}

static void load_history(GtkButton *button, IocWindow *self)
{
    Panel *p = active(self);
    if (!p || GTK_WIDGET(button) != p->load || p->cancel)
        return;
    if (!history_current(self, p)) {
        dismiss(interaction(self), RELEASE);
        return;
    }
    gtk_widget_set_sensitive(p->load, FALSE);
    gtk_text_buffer_set_text(p->preview, "Loading history…", -1);
    p->cancel = g_cancellable_new();
    Query *query = g_new0(Query, 1);
    g_weak_ref_init(&query->window, self);
    query->serial = ++interaction(self)->serial;
    CylleneHistoryRequest request = CYLLENE_HISTORY_REQUEST_INIT;
    request.token = query->serial;
    cyllene_session_history_async(p->session, &request, p->cancel, history_ready, query);
}

static void open_history(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    GtkTextBuffer *target = history_target(self);
    if (!target || active(self) || !interaction(self))
        return;
    ioc_assist_dismiss(self);
    Panel *p = panel_new(self, ioc_execution_idle_session(self), self->selected, "Kernel History", "_Cancel", "_Insert");
    p->target = target;
    p->revision = ioc_notebook_revision(self->book);
    p->cursor = offset(target, gtk_text_buffer_get_insert(target));
    p->anchor = offset(target, gtk_text_buffer_get_selection_bound(target));
    gtk_box_append(p->body, label("The last 10 inputs may include code from other notebooks and sessions using this profile. Outputs are not requested."));
    p->load = gtk_button_new_with_mnemonic("_Load Recent");
    gtk_box_append(p->body, p->load);
    p->choices = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
    gtk_accessible_update_property(GTK_ACCESSIBLE(p->choices), GTK_ACCESSIBLE_PROPERTY_LABEL, "History entry", -1);
    gtk_widget_set_visible(GTK_WIDGET(p->choices), FALSE);
    gtk_box_append(p->body, GTK_WIDGET(p->choices));
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(view), FALSE);
    p->preview = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_text_buffer_set_enable_undo(p->preview, FALSE);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_min_content_height(scroll, 160);
    gtk_scrolled_window_set_child(scroll, view);
    gtk_box_append(p->body, GTK_WIDGET(scroll));
    gtk_box_append(p->body, label(p->cursor == p->anchor ? "Insert at the cursor without running." :
                                                            "Replace the selected text without running."));
    gtk_widget_set_sensitive(p->submit, FALSE);
    g_signal_connect_object(p->load, "clicked", G_CALLBACK(load_history), self, 0);
    g_signal_connect_object(p->submit, "clicked", G_CALLBACK(insert_row), self, 0);
    adw_dialog_set_focus(p->dialog, p->load);
    interaction(self)->panel = p;
    adw_dialog_present(p->dialog, GTK_WIDGET(self));
}

static void allow_changed(GSimpleAction *action, GVariant *state, gpointer data)
{
    IocWindow *self = data;
    if (!g_action_get_enabled(G_ACTION(action)))
        return;
    g_simple_action_set_state(action, state);
    if (g_variant_get_boolean(state))
        adw_toast_overlay_add_toast(self->overlay,
            adw_toast_new("Input enabled: 5 minutes per cell, up to 2 minutes per prompt"));
}

static void unmapped(IocWindow *self)
{
    if (active(self))
        dismiss(interaction(self), CANCEL);
}

void ioc_interaction_setup(IocWindow *self)
{
    const GActionEntry actions[] = {
        { .name = "allow-input", .state = "false", .change_state = allow_changed },
        { .name = "history", .activate = open_history },
    };
    g_object_set_data_full(G_OBJECT(self), "ioc-interaction", g_new0(Interaction, 1), g_free);
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    g_signal_connect(self, "unmap", G_CALLBACK(unmapped), NULL);
    g_signal_connect_object(gtk_settings_get_default(), "notify::gtk-entry-password-hint-timeout",
                            G_CALLBACK(hint_changed), self, 0);
}

void ioc_interaction_update(IocWindow *self, gboolean ready)
{
    Interaction *state = interaction(self);
    if (!state)
        return;
    if (state->book != self->book) {
        state->book = self->book;
        GAction *toggle = g_action_map_lookup_action(G_ACTION_MAP(self), "allow-input");
        g_simple_action_set_state(G_SIMPLE_ACTION(toggle), g_variant_new_boolean(FALSE));
        dismiss(state, CANCEL);
    }
    ioc_window_enable(self, "allow-input", ready && !self->reading &&
                      (self->phase == IOC_OFF || self->phase == IOC_IDLE));
    ioc_window_enable(self, "history", ready && history_target(self));
    Panel *p = state->panel;
    if (!p)
        return;
    if (adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)) != p->dialog ||
        !(p->input ? input_target(self, p->card, NULL) : history_current(self, p))) {
        dismiss(state, CANCEL);
    } else {
        /* A modal dialog normally disables window actions. Keep the reading
         * shortcut available so it can immediately revoke this interaction. */
        ioc_window_enable(self, "reading", TRUE);
    }
}

void ioc_interaction_close(IocWindow *self)
{
    g_autofree Interaction *state = g_object_steal_data(G_OBJECT(self), "ioc-interaction");
    if (state)
        dismiss(state, CANCEL);
}
