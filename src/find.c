#include "find.h"
#include "navigation.h"
#include "presentation.h"

#include <string.h>

#define MATCH_LIMIT 100000u
#define INSERT_LIMIT (8 * 1024 * 1024)

enum { ALL_SOURCES, CODE_ONLY, MARKDOWN_ONLY, OUTPUTS_ONLY };

typedef struct {
    gsize byte, character;
} Position;

typedef struct {
    IocCell *cell;  /* Compared, never dereferenced across revisions. */
    guint index, block;  /* Zero for source; otherwise one-based preview block. */
    guint ordinal;  /* Zero-based original output, or G_MAXUINT if not unique. */
    Position start, end;
} Match;

typedef struct {
    guint prefix;
    Position origin;
} Step;

struct IocFind {
    GtkWidget *bar, *replace_row, *one, *all, *reader;
    GtkEntry *query, *replacement;
    GtkDropDown *kind;
    GtkToggleButton *match_case, *word, *outputs, *selection;
    GtkBitset *scope;
    GtkBitsetIter cursor;
    IocCell **cells;  /* Identities in scope order, never dereferenced. */
    GtkLabel *count, *context;
    GtkEventController *keys;
    gboolean ready, reading, writing, limited, truncated, in_reader;
    guint writable, tick, frames;
    guint64 revision;
    GArray *matches;
    Match target;  /* A visited hit can still be awaiting layout when the bar closes. */
    int current, requested, pending;
    guint resume_cell;
    gsize resume_byte;

    /* One cancellable main-context source: debounce, scan or Replace All. */
    guint work, next;
    char *batch;
    char *needle;
    Step *steps;
    guint length, matched, slot;
    Position pos;
};

static void restart(IocWindow *self);
static void navigate(IocWindow *self, int direction);
static void show_match(IocWindow *self, guint index);
static gboolean same_data(IocWindow *self, const Match *m);
static void describe(GtkWidget *widget, const char *label);

static const char *text(GtkEntry *entry)
{
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

static Match *match_at(IocFind *f, guint i)
{
    return &g_array_index(f->matches, Match, i);
}

static gboolean editable(IocWindow *self, const Match *m)
{
    if (self->reading || m->block || !ioc_cell_editable(m->cell))
        return FALSE;
    GtkWidget *input = ioc_editor_input(self, m->index);
    return !input || (GTK_IS_TEXT_VIEW(input) && gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
}

static const Match *reader_match(IocWindow *self)
{
    IocFind *f = self->find;
    if (f->current < 0 || f->work || !gtk_widget_get_visible(f->bar))
        return NULL;
    const Match *m = match_at(f, f->current);
    if (!m->block || m->ordinal == G_MAXUINT || !same_data(self, m) || m->index != self->selected ||
        m->index >= self->rows->len || gtk_bitset_get_size(self->selection) != 1 ||
        m->ordinal >= ioc_cell_output_count(m->cell) ||
        ioc_execution_pending(self, g_ptr_array_index(self->rows, m->index)))
        return NULL;
    return m;
}

static void open_reader(IocWindow *self)
{
    IocFind *f = self->find;
    const Match *m = reader_match(self);
    if (!f->ready || !m)
        return;
    f->in_reader = TRUE;
    ioc_presentation_search(self, m->ordinal, text(f->query));
    if (!adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self)))
        f->in_reader = FALSE;
}

static void status(IocWindow *self)
{
    IocFind *f = self->find;
    guint n = f->matches->len;
    gboolean open = gtk_widget_get_visible(f->bar);
    gboolean active = open && f->ready && !f->batch;
    gboolean found = active && !f->work && n && f->requested < 0;
    const Match *current = found && f->current >= 0 ? match_at(f, f->current) : NULL;
    ioc_window_enable(self, "find", f->ready);
    ioc_window_enable(self, "replace", f->ready && !self->reading);
    ioc_window_enable(self, "find-next", active && (n || f->work));
    ioc_window_enable(self, "find-previous", active && (n || f->work));
    /* Let the modal host restore focus to the still-visible Find control. */
    if (f->in_reader)
        return;
    gtk_widget_set_sensitive(f->bar, f->ready);
    gtk_widget_set_sensitive(f->one, current && editable(self, current));
    gtk_widget_set_sensitive(f->all, found && f->writable && !f->limited);
    gtk_widget_set_visible(f->reader, current && current->block);
    gtk_widget_set_sensitive(f->reader, reader_match(self) != NULL);
    if (current && current->block)
        gtk_widget_set_tooltip_text(f->reader, current->ordinal == G_MAXUINT ?
            "This preview has no single original output" : "Find this text in the original output");
    const char *more = f->limited ? "+" : "";
    g_autofree char *label = NULL;
    if (gtk_toggle_button_get_active(f->selection) && !f->scope)
        label = g_strdup("Selection changed");
    else if (f->requested >= 0)
        label = g_strdup("Locating…");
    else if (f->batch)
        label = g_strdup("Replacing…");
    else if (f->work)
        label = g_strdup("Searching…");
    else if (f->current >= 0)
        label = g_strdup_printf("%d / %u%s", f->current + 1, n, more);
    else if (open && *text(f->query))
        label = g_strdup_printf("%u%s %s", n, more, n == 1 ? "match" : "matches");
    if (label && !f->work && !g_str_equal(gtk_label_get_text(f->count), label))
        gtk_accessible_announce(GTK_ACCESSIBLE(f->count), label, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
    gtk_label_set_text(f->count, label ? label : "");
    gtk_widget_set_tooltip_text(GTK_WIDGET(f->count), f->limited ?
        "Match limit reached. Narrow the search to use Replace All." : label);
    if (f->current < 0) {
        gboolean partial = f->truncated && !f->work;
        if (partial) {
            gtk_label_set_attributes(f->context, NULL);
            gtk_label_set_text(f->context, "Some output previews are truncated. Search a result in Output Options.");
            gtk_widget_set_tooltip_text(GTK_WIDGET(f->context), NULL);
        }
        gtk_widget_set_visible(GTK_WIDGET(f->context), partial);
    }
}

static void stop_reveal(IocWindow *self)
{
    IocFind *f = self->find;
    if (f->tick) {
        gtk_widget_remove_tick_callback(self->scroll, f->tick);
        f->tick = 0;
    }
}

void ioc_find_interrupt_navigation(IocWindow *self)
{
    IocFind *f = self->find;
    if (!f)
        return;
    stop_reveal(self);
    f->in_reader = FALSE;
    f->pending = 0;
    if (f->requested >= 0) {
        f->requested = -1;
        status(self);
    }
}

static void cancel(IocFind *f)
{
    g_clear_handle_id(&f->work, g_source_remove);
    f->in_reader = FALSE;
    g_clear_pointer(&f->batch, g_free);
    g_clear_pointer(&f->needle, g_free);
    g_clear_pointer(&f->steps, g_free);
    g_array_set_size(f->matches, 0);
    f->current = f->requested = -1;
    f->pending = 0;
    f->resume_cell = f->resume_byte = 0;
    f->next = 0;
    f->pos = (Position){0};
    f->limited = f->truncated = FALSE;
    f->writable = 0;
}

static gboolean word_char(gunichar c)
{
    return c == '_' || g_unichar_isalnum(c) || g_unichar_ismark(c);
}

/* Streaming literal KMP. The ring maps folded bytes back to BOTH source bytes
 * and GtkTextIter offsets. Never match half a case expansion (e.g. ß → ss).
 * No regex, per-cell text copy or rescanning a long common prefix. */
static void scan_text(IocFind *f, IocCell *cell, guint block, guint ordinal, const char *s, gsize limit)
{
    gboolean fold = !gtk_toggle_button_get_active(f->match_case);
    gboolean word = gtk_toggle_button_get_active(f->word);
    if (!f->pos.byte)
        f->matched = f->slot = 0;
    while (f->pos.byte < limit) {
        const char *p = s + f->pos.byte;
        const char *next = g_utf8_next_char(p);
        Position end = {next - s, f->pos.character + 1};
        g_autofree char *expanded = NULL;
        char lower;
        const char *bytes = p;
        guint len = next - p;
        if (fold && len == 1) {
            lower = g_ascii_tolower(*p);
            bytes = &lower;
        } else if (fold) {
            expanded = g_utf8_casefold(p, len);
            bytes = expanded;
            len = strlen(bytes);
        }
        for (guint i = 0; i < len; i++) {
            f->steps[f->slot].origin = i ? (Position){.byte = G_MAXSIZE} : f->pos;
            f->slot = (f->slot + 1) % f->length;
            while (f->matched && f->needle[f->matched] != bytes[i])
                f->matched = f->steps[f->matched - 1].prefix;
            if (f->needle[f->matched] == bytes[i])
                f->matched++;
            if (f->matched != f->length)
                continue;
            Position start = f->steps[f->slot].origin;
            f->matched = f->steps[f->matched - 1].prefix;
            if (start.byte == G_MAXSIZE || i + 1 != len)
                continue;
            if (word && ((start.byte && word_char(g_utf8_get_char(g_utf8_prev_char(s + start.byte)))) ||
                         word_char(g_utf8_get_char(next))))
                continue;
            if (f->matches->len == MATCH_LIMIT) {
                f->limited = TRUE;
                return;
            }
            Match m = {cell, f->next, block, ordinal, start, end};
            g_array_append_val(f->matches, m);
            f->matched = 0;  /* Replacements are non-overlapping. */
        }
        f->pos = end;
    }
}

static gboolean in_bar(IocWindow *self)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    return focus && gtk_widget_is_ancestor(focus, self->find->bar);
}

static gboolean scan(gpointer data)
{
    IocWindow *self = data;
    IocFind *f = self->find;
    if (!f->ready || f->revision != ioc_notebook_revision(self->book)) {
        f->work = 0;
        restart(self);
        return G_SOURCE_REMOVE;
    }
    guint kind = gtk_drop_down_get_selected(f->kind);
    gboolean outputs = kind == OUTPUTS_ONLY || (kind == ALL_SOURCES && gtk_toggle_button_get_active(f->outputs));
    gint64 until = g_get_monotonic_time() + 3000;
    guint n = ioc_notebook_count(self->book);
    while (!f->limited && f->next < n) {
        if (g_get_monotonic_time() >= until)
            return G_SOURCE_CONTINUE;
        IocCell *cell = ioc_notebook_cell(self->book, f->next);
        gboolean included = kind == ALL_SOURCES || (kind == CODE_ONLY && g_str_equal(ioc_cell_kind(cell), "code")) ||
                            (kind == MARKDOWN_ONLY && g_str_equal(ioc_cell_kind(cell), "markdown"));
        const GString *source = included ? ioc_cell_source(cell) : NULL;
        if (source) {
            guint before = f->matches->len;
            scan_text(f, cell, 0, G_MAXUINT, source->str, MIN(source->len, f->pos.byte + 8192));
            if (before != f->matches->len && editable(self, match_at(f, before)))
                f->writable += f->matches->len - before;
            if (f->pos.byte < source->len)
                continue;
        }
        /* The preview decoder already bounds work and text per cell. Neither
         * its borrowed JSON nor a source string survives this iteration. */
        if (outputs && ioc_cell_output_count(cell)) {
            g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(cell));
            for (guint i = 0; !f->limited && i < blocks->len; i++) {
                IocBlock *block = g_ptr_array_index(blocks, i);
                f->truncated |= block->truncated;
                f->pos = (Position){0};
                scan_text(f, cell, i + 1, block->ordinal, block->text, strlen(block->text));
            }
        }
        f->pos = (Position){0};
        if (!f->scope)
            f->next++;
        else if (!gtk_bitset_iter_next(&f->cursor, &f->next))
            break;
    }
    f->work = 0;
    g_clear_pointer(&f->steps, g_free);
    g_clear_pointer(&f->needle, g_free);
    int pending = f->pending;
    f->pending = 0;
    status(self);
    if (pending && in_bar(self))
        navigate(self, pending);
    return G_SOURCE_REMOVE;
}

static gboolean start_scan(gpointer data)
{
    IocWindow *self = data;
    IocFind *f = self->find;
    const char *query = text(f->query);
    f->needle = gtk_toggle_button_get_active(f->match_case) ? g_strdup(query) : g_utf8_casefold(query, -1);
    f->length = strlen(f->needle);
    f->steps = g_new0(Step, f->length);
    for (guint i = 1, j = 0; i < f->length; i++) {
        while (j && f->needle[i] != f->needle[j])
            j = f->steps[j - 1].prefix;
        if (f->needle[i] == f->needle[j])
            j++;
        f->steps[i].prefix = j;
    }
    f->work = g_idle_add(scan, self);
    return G_SOURCE_REMOVE;
}

static void clear_scope(IocFind *f)
{
    g_clear_pointer(&f->scope, gtk_bitset_unref);
    g_clear_pointer(&f->cells, g_free);
}

/* Navigation collapses the live selection. Only toggling the filter on may
 * take a new snapshot. Never widen a stale scope to the entire document. */
static gboolean check_scope(IocWindow *self)
{
    IocFind *f = self->find;
    if (!gtk_toggle_button_get_active(f->selection))
        return TRUE;
    if (f->scope) {
        guint index, i = 0;
        for (gboolean more = gtk_bitset_iter_init_first(&f->cursor, f->scope, &index); more;
             more = gtk_bitset_iter_next(&f->cursor, &index)) {
            if (ioc_notebook_cell(self->book, index) != f->cells[i++]) {
                clear_scope(f);
                break;
            }
        }
    }
    if (!f->scope) {
        describe(GTK_WIDGET(f->selection), "Selection changed. Toggle off and on to capture a new selection.");
        return FALSE;
    }
    gtk_bitset_iter_init_first(&f->cursor, f->scope, &f->next);
    return TRUE;
}

static void end_search(IocWindow *self)
{
    IocFind *f = self->find;
    if (f->requested >= 0)
        ioc_editor_cancel_jump(self);
    if (f->batch)
        adw_toast_overlay_add_toast(self->overlay, adw_toast_new("Replace All stopped. Earlier edits are kept."));
    cancel(f);
}

static void restart(IocWindow *self)
{
    IocFind *f = self->find;
    stop_reveal(self);
    end_search(self);
    if (f->ready && gtk_widget_get_visible(f->bar)) {
        f->revision = ioc_notebook_revision(self->book);
        if (check_scope(self) && *text(f->query))
            f->work = g_timeout_add(100, start_scan, self);
    }
    status(self);
}

void ioc_find_update(IocWindow *self, gboolean ready)
{
    IocFind *f = self->find;
    if (!f)
        return;
    ready = ready && self->book;
    gboolean mode_changed = f->reading != self->reading;
    gboolean changed = f->ready != ready || mode_changed;
    f->ready = ready;
    f->reading = self->reading;
    gtk_widget_set_sensitive(GTK_WIDGET(f->selection), self->rows->len || gtk_toggle_button_get_active(f->selection));
    if (f->reading)
        gtk_widget_set_visible(f->replace_row, FALSE);
    /* Text changes, selection changes and progressive construction all call
     * window_update, including inside a single grouped buffer edit. */
    if (f->writing)
        return;
    /* Only our own Reader can pause a completed scan. Query, scope and
     * document resets cancel it; revalidate the original output on return. */
    if (f->in_reader && !mode_changed && reader_match(self)) {
        if (changed) {
            f->in_reader = !ready;
            status(self);
        }
        return;
    }
    if (changed || f->in_reader || (ready && gtk_widget_get_visible(f->bar) &&
                                    f->revision != ioc_notebook_revision(self->book))) {
        restart(self);
    } else if (f->current >= 0 && match_at(f, f->current)->index != self->selected) {
        f->current = -1;
        status(self);
    } else if (f->current >= 0 && match_at(f, f->current)->block) {
        /* A run or a wider live selection need not change the revision. */
        gtk_widget_set_sensitive(f->reader, reader_match(self) != NULL);
    }
}

static gboolean same_data(IocWindow *self, const Match *m)
{
    IocFind *f = self->find;
    return self->book && !self->busy && !self->closing && !self->picker &&
           f->revision == ioc_notebook_revision(self->book) &&
           (!gtk_toggle_button_get_active(f->selection) || (f->scope && gtk_bitset_contains(f->scope, m->index))) &&
           ioc_notebook_cell(self->book, m->index) == m->cell;
}

static gboolean valid(IocWindow *self, const Match *m)
{
    return self->find->ready && same_data(self, m);
}

static void context(IocFind *f, const Match *m, const char *s, gsize len, gboolean truncated)
{
    const char *start = s + m->start.byte;
    const char *p = start;
    for (int i = 0; i < 18 && p > s; i++)
        p = g_utf8_prev_char(p);
    g_autoptr(GString) label = g_string_new(NULL);
    g_string_append_printf(label, "Cell %u · ", m->index + 1);
    if (m->block) {
        g_string_append_printf(label, "Output block %u", m->block);
        if (m->ordinal == G_MAXUINT)
            g_string_append(label, " (combined)");
        else if (m->ordinal + 1 != m->block)
            g_string_append_printf(label, " (output %u)", m->ordinal + 1);
        g_string_append(label, truncated ? " · Truncated preview · " : " · Committed preview · ");
    }
    g_string_append_printf(label, "Character %zu (read-only) — %s", m->start.character + 1, p > s ? "…" : "");
    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    PangoAttribute *bold = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
    for (int i = 0; i < 100 && p < s + len; i++, p = g_utf8_next_char(p)) {
        if (p == start)
            bold->start_index = label->len;
        if (p == s + m->end.byte)
            bold->end_index = label->len;
        gunichar c = g_utf8_get_char(p);
        g_string_append_unichar(label, g_unichar_iscntrl(c) || g_unichar_isspace(c) ? ' ' : c);
    }
    if (p < s + len)
        g_string_append(label, "…");
    pango_attr_list_insert(attrs, bold);
    gtk_label_set_text(f->context, label->str);
    gtk_label_set_attributes(f->context, attrs);
    gtk_widget_set_tooltip_text(GTK_WIDGET(f->context), label->str);
    gtk_widget_set_visible(GTK_WIDGET(f->context), TRUE);
}

/* One child per decoded preview block, not per original output. A live
 * request may already be showing something other than the committed text. */
static GtkWidget *preview_target(IocWindow *self, const Match *m)
{
    GtkWidget *card = g_ptr_array_index(self->rows, m->index);
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    if (!output || !gtk_widget_is_visible(output))
        return NULL;
    if (ioc_execution_pending(self, card))
        return output;
    GtkWidget *block = gtk_widget_get_first_child(output);
    for (guint i = 1; block && i < m->block; i++)
        block = gtk_widget_get_next_sibling(block);
    return block && gtk_widget_is_visible(block) ? block : output;
}

/* Text views grow with their contents. Scrolling just the text view (or
 * focusing a card taller than the viewport) doesn't reveal a distant line.
 * Newly built text views need allocation and then height-for-width. */
static gboolean reveal(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget;
    (void)clock;
    IocWindow *self = data;
    IocFind *f = self->find;
    if (++f->frames < 3)
        return G_SOURCE_CONTINUE;
    f->tick = 0;
    const Match *m = &f->target;
    if (m->index != self->selected || !same_data(self, m))
        return G_SOURCE_REMOVE;
    GtkWidget *target = ioc_editor_input(self, m->index);
    GdkRectangle r = {0, 0, 0, 24};
    if (m->block) {
        GtkWidget *block = preview_target(self, m);
        if (block)
            target = block;
        if (GTK_IS_SCROLLED_WINDOW(block))
            r.height = gtk_widget_get_height(block);
    } else if (GTK_IS_TEXT_VIEW(target)) {
        GtkTextView *view = GTK_TEXT_VIEW(target);
        GtkTextIter iter;
        gtk_text_buffer_get_iter_at_offset(gtk_text_view_get_buffer(view), &iter, m->start.character);
        gtk_text_view_get_iter_location(view, &iter, &r);
        gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    }
    graphene_point_t point;
    if (gtk_widget_compute_point(target, self->scroll, &GRAPHENE_POINT_INIT(r.x, r.y), &point)) {
        GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
        double y = gtk_adjustment_get_value(adj) + point.y;
        /* compute_point already transformed the origin, not the local height. */
        gtk_adjustment_clamp_page(adj, y - 12, y + r.height * (self->zoom / 100.) + 12);
    }
    return G_SOURCE_REMOVE;
}

static void navigate(IocWindow *self, int direction)
{
    IocFind *f = self->find;
    if (!f->ready || f->batch || f->writing)
        return;
    if (f->work) {
        ioc_editor_cancel_jump(self);
        f->pending = direction;  /* Enter before the debounce elapsed. */
        return;
    }
    int n = f->matches->len;
    if (!n)
        return;
    int current = f->requested >= 0 ? f->requested : f->current;
    int i = current < 0 ? (direction > 0 ? 0 : n - 1) : (current + n + direction) % n;
    if (current < 0 && direction > 0) {
        while (i < n) {
            const Match *m = match_at(f, i);
            if (m->index > f->resume_cell || (m->index == f->resume_cell &&
                (m->block || m->start.byte >= f->resume_byte)))
                break;
            i++;
        }
        i %= n;
    }
    Match m = *match_at(f, i);
    if (!valid(self, &m)) {
        restart(self);
        return;
    }
    gboolean deferred = ioc_editor_defer_jump(self, m.index, show_match);
    f->current = -1;
    f->requested = i;
    if (deferred)
        status(self);
    else
        show_match(self, m.index);
}

static void select_match(GtkTextView *view, const Match *m)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset(buffer, &a, m->start.character);
    gtk_text_buffer_get_iter_at_offset(buffer, &b, m->end.character);
    gtk_text_buffer_select_range(buffer, &b, &a);
    gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(buffer), m->block ? 0.1 : 0, FALSE, 0, 0);
}

static void show_match(IocWindow *self, guint index)
{
    IocFind *f = self->find;
    int i = f->requested;
    f->requested = -1;
    if (i < 0 || (guint)i >= f->matches->len)
        return;
    Match m = *match_at(f, i);
    if (m.index != index || !valid(self, &m)) {
        restart(self);
        return;
    }
    ioc_editor_reveal_match(self, index, m.block != 0, !in_bar(self));
    if (!valid(self, &m) || (guint)i >= f->matches->len || self->selected != index)
        return;
    f->current = i;
    gtk_widget_set_visible(GTK_WIDGET(f->context), FALSE);
    if (m.block) {
        g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(m.cell));
        IocBlock *block = g_ptr_array_index(blocks, m.block - 1);
        context(f, &m, block->text, strlen(block->text), block->truncated);
        GtkWidget *slot = preview_target(self, &m);
        if (GTK_IS_SCROLLED_WINDOW(slot)) {
            GtkWidget *log = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(slot));
            /* A different inline representation need not share these offsets. */
            if (GTK_IS_TEXT_VIEW(log) && !g_strcmp0(g_object_get_data(G_OBJECT(log), "log-text"), block->text))
                select_match(GTK_TEXT_VIEW(log), &m);
        }
    } else {
        GtkWidget *input = ioc_editor_input(self, m.index);
        if (GTK_IS_TEXT_VIEW(input))
            select_match(GTK_TEXT_VIEW(input), &m);
        if (!editable(self, &m)) {
            const GString *source = ioc_cell_source(m.cell);
            context(f, &m, source->str, source->len, FALSE);
        }
    }
    f->target = m;
    f->frames = 0;
    if (!f->tick)
        f->tick = gtk_widget_add_tick_callback(self->scroll, reveal, self, NULL);
    status(self);
}

/* One delete/insert pair, even for thousands of hits. The editor mirrors the
 * whole buffer on every change, so replacing backwards one hit at a time would
 * be quadratic. Keep its changed/undo handlers in charge of the model. */
static gboolean apply(IocWindow *self, guint first, guint last, const char *replacement)
{
    IocFind *f = self->find;
    const Match *a = match_at(f, first), *b = match_at(f, last);
    if (!valid(self, a))
        return FALSE;
    if (!editable(self, a))
        return TRUE;
    if (a->index >= self->rows->len) {
        ioc_editor_ensure(self, a->index);
        if (last >= f->matches->len || !valid(self, a))
            return FALSE;
    }
    GtkWidget *input = ioc_editor_input(self, a->index);
    if (!GTK_IS_TEXT_VIEW(input) || !gtk_text_view_get_editable(GTK_TEXT_VIEW(input)))
        return TRUE;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *old = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    const GString *source = ioc_cell_source(a->cell);
    if (strlen(old) != source->len || memcmp(old, source->str, source->len))
        return FALSE;
    g_autoptr(GString) result = g_string_new(NULL);
    gsize from = a->start.byte;
    for (guint i = first; i <= last; i++) {
        const Match *m = match_at(f, i);
        g_string_append_len(result, old + from, m->start.byte - from);
        g_string_append(result, replacement);
        from = m->end.byte;
    }
    gsize bytes = from - a->start.byte;
    if (result->len == bytes && !memcmp(old + a->start.byte, result->str, bytes))
        return TRUE;
    if (source->len - bytes + result->len > G_MAXINT)
        return FALSE;
    gtk_text_buffer_get_iter_at_offset(buffer, &start, a->start.character);
    gtk_text_buffer_get_iter_at_offset(buffer, &end, b->end.character);
    f->writing = TRUE;
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    if (result->len)
        gtk_text_buffer_insert(buffer, &start, result->str, result->len);
    gtk_text_buffer_end_user_action(buffer);
    f->writing = FALSE;
    /* source_changed advances the revision once per delete/insert. Do not
     * absorb a nested edit to another cell into our own revision: its match
     * offsets are no longer safe, even if its buffer and model agree. */
    f->revision += 1 + (result->len != 0);
    return last < f->matches->len && valid(self, a);
}

static gboolean replace_slice(gpointer data)
{
    IocWindow *self = data;
    IocFind *f = self->find;
    gint64 until = g_get_monotonic_time() + 4000;
    while (f->next < f->matches->len) {
        guint first = f->next;
        const Match *m = match_at(f, first);
        if (!valid(self, m))
            break;
        if (m->index > self->rows->len + 4 && editable(self, m)) {
            ioc_editor_ensure(self, self->rows->len + 4);
            return G_SOURCE_CONTINUE;
        }
        guint last = first;
        while (last + 1 < f->matches->len && match_at(f, last + 1)->cell == m->cell &&
               match_at(f, last + 1)->block == m->block)
            last++;
        if (!m->block && !apply(self, first, last, f->batch))
            break;
        f->next = last + 1;
        if (g_get_monotonic_time() >= until)
            return G_SOURCE_CONTINUE;
    }
    if (f->next == f->matches->len)
        g_clear_pointer(&f->batch, g_free);
    f->work = 0;
    restart(self);
    return G_SOURCE_REMOVE;
}

static void replace(GtkButton *button, IocWindow *self)
{
    IocFind *f = self->find;
    if (self->reading || !f->ready || f->writing || f->work || !f->matches->len ||
        !gtk_widget_is_visible(f->replace_row) || !gtk_widget_is_sensitive(GTK_WIDGET(button)))
        return;
    const char *replacement = text(f->replacement);
    if (GTK_WIDGET(button) == f->all) {
        if (f->limited || !f->writable)
            return;
        if ((guint64)f->writable * strlen(replacement) > INSERT_LIMIT) {
            adw_toast_overlay_add_toast(self->overlay, adw_toast_new("Replacement too large. Narrow the search."));
            return;
        }
        ioc_editor_cancel_jump(self);
        f->batch = g_strdup(replacement);
        f->current = -1;
        f->next = 0;
        f->work = g_idle_add(replace_slice, self);
        status(self);
    } else if (f->current >= 0) {
        Match m = *match_at(f, f->current);
        gboolean ok = valid(self, &m) && editable(self, &m) && apply(self, f->current, f->current, replacement);
        restart(self);
        if (ok) {
            f->resume_cell = m.index;
            f->resume_byte = m.start.byte + strlen(replacement);
            f->pending = 1;
        }
    }
}

static void close_bar(IocWindow *self)
{
    gboolean restore = in_bar(self);
    gtk_widget_set_visible(self->find->bar, FALSE);
    gtk_toggle_button_set_active(self->find->selection, FALSE);
    end_search(self);
    status(self);
    if (restore && gtk_bitset_contains(self->selection, self->selected))
        ioc_editor_refocus_in_place(self);
    else if (restore)
        gtk_widget_child_focus(self->toolbar, GTK_DIR_TAB_FORWARD);
}

static void action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    IocFind *f = self->find;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "find-next") || g_str_equal(name, "find-previous")) {
        navigate(self, g_str_equal(name, "find-next") ? 1 : -1);
        return;
    }
    ioc_editor_cancel_jump(self);
    gboolean open = gtk_widget_get_visible(f->bar);
    gboolean replacing = g_str_equal(name, "replace");
    ioc_assist_dismiss(self);
    gtk_widget_set_visible(f->replace_row, replacing);
    gtk_widget_set_visible(f->bar, TRUE);
    if (!open)
        restart(self);
    GtkEntry *entry = replacing && open && *text(f->query) && gtk_widget_is_sensitive(f->replace_row) ?
                      f->replacement : f->query;
    gtk_widget_grab_focus(GTK_WIDGET(entry));
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
}

static gboolean key_pressed(GtkEventControllerKey *keys, guint key, guint code,
                            GdkModifierType state, IocWindow *self)
{
    (void)keys;
    (void)code;
    IocFind *f = self->find;
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if (!f || !f->ready || !gtk_widget_get_visible(f->bar) || !focus ||
        gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER))
        return FALSE;
    state &= gtk_accelerator_get_default_mod_mask();
    if (key == GDK_KEY_Escape && !state && !self->assist) {
        close_bar(self);
        return TRUE;
    }
    if (!in_bar(self) || (key != GDK_KEY_Return && key != GDK_KEY_KP_Enter))
        return FALSE;
    /* Never let the notebook's Run / Run and Advance accelerators win here. */
    if (state == GDK_SHIFT_MASK)
        navigate(self, -1);
    else if (!state && gtk_widget_is_ancestor(focus, GTK_WIDGET(f->query)))
        navigate(self, 1);
    else if (!state && gtk_widget_is_ancestor(focus, GTK_WIDGET(f->replacement)))
        replace(GTK_BUTTON(f->one), self);
    else
        return state != 0;
    return TRUE;
}

static void describe(GtkWidget *widget, const char *label)
{
    gtk_widget_set_tooltip_text(widget, label);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
}

static GtkEntry *entry(GtkBox *row, const char *label)
{
    GtkWidget *widget = gtk_entry_new();
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(widget), 6);
    gtk_entry_set_placeholder_text(GTK_ENTRY(widget), label);
    describe(widget, label);
    gtk_box_append(row, widget);
    return GTK_ENTRY(widget);
}

static void query_changed(IocWindow *self)
{
    if (!gtk_widget_get_visible(self->find->bar))
        return;
    ioc_editor_cancel_jump(self);
    restart(self);
}

static void kind_changed(GtkDropDown *drop, GParamSpec *pspec, IocWindow *self)
{
    (void)pspec;
    IocFind *f = self->find;
    guint kind = gtk_drop_down_get_selected(drop);
    gtk_widget_set_visible(GTK_WIDGET(f->outputs), kind == ALL_SOURCES);
    gtk_widget_set_sensitive(f->replace_row, kind != OUTPUTS_ONLY);
    query_changed(self);
}

static void option_changed(GtkToggleButton *button, IocWindow *self)
{
    IocFind *f = self->find;
    if (button == f->selection) {
        clear_scope(f);
        if (!gtk_toggle_button_get_active(button)) {
            describe(GTK_WIDGET(button), "Search only the selected cells");
        } else if (!gtk_bitset_is_empty(self->selection)) {
            f->scope = gtk_bitset_copy(self->selection);
            guint n = gtk_bitset_get_size(f->scope);
            f->cells = g_new(IocCell *, n);
            guint index, i = 0;
            for (gboolean more = gtk_bitset_iter_init_first(&f->cursor, f->scope, &index); more;
                 more = gtk_bitset_iter_next(&f->cursor, &index))
                f->cells[i++] = ioc_notebook_cell(self->book, index);
            guint first = gtk_bitset_get_minimum(f->scope), last = gtk_bitset_get_maximum(f->scope);
            g_autofree char *label = n == last - first + 1 ?
                g_strdup_printf("Search only cells %u–%u (frozen selection)", first + 1, last + 1) :
                g_strdup_printf("Search only %u cells in separate ranges (frozen selection)", n);
            describe(GTK_WIDGET(button), label);
        }
    }
    query_changed(self);
}

static GtkToggleButton *option(IocWindow *self, GtkBox *row, const char *name, const char *label)
{
    GtkWidget *button = gtk_toggle_button_new_with_label(name);
    gtk_widget_add_css_class(button, "flat");
    gtk_widget_set_focus_on_click(button, FALSE);
    describe(button, label);
    g_signal_connect_object(button, "toggled", G_CALLBACK(option_changed), self, 0);
    gtk_box_append(row, button);
    return GTK_TOGGLE_BUTTON(button);
}

static GtkWidget *button(GtkBox *row, const char *icon, const char *label, const char *action)
{
    GtkWidget *widget = icon ? gtk_button_new_from_icon_name(icon) : gtk_button_new_with_label(label);
    gtk_widget_set_focus_on_click(widget, FALSE);
    describe(widget, label);
    if (action)
        gtk_actionable_set_action_name(GTK_ACTIONABLE(widget), action);
    gtk_box_append(row, widget);
    return widget;
}

GtkWidget *ioc_find_setup(IocWindow *self)
{
    static const GActionEntry actions[] = {
        { .name = "find", .activate = action }, { .name = "replace", .activate = action },
        { .name = "find-next", .activate = action }, { .name = "find-previous", .activate = action },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    IocFind *f = self->find = g_new0(IocFind, 1);
    f->matches = g_array_new(FALSE, FALSE, sizeof(Match));
    f->current = f->requested = -1;
    f->bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(f->bar, "iocaste-find");
    gtk_widget_set_visible(f->bar, FALSE);
    gtk_widget_add_css_class(f->bar, "cell-toolbar");
    GtkBox *row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4));
    gtk_box_append(GTK_BOX(f->bar), GTK_WIDGET(row));
    f->query = entry(row, "Find in notebook");
    gtk_entry_set_icon_from_icon_name(f->query, GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    g_signal_connect_object(f->query, "changed", G_CALLBACK(query_changed), self, G_CONNECT_SWAPPED);
    f->count = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_ellipsize(f->count, PANGO_ELLIPSIZE_END);
    gtk_box_append(row, GTK_WIDGET(f->count));
    f->reader = button(row, NULL, "Open in Reader", NULL);
    g_signal_connect_object(f->reader, "clicked", G_CALLBACK(open_reader), self, G_CONNECT_SWAPPED);
    button(row, "go-up-symbolic", "Previous match (Shift+Enter)", "win.find-previous");
    button(row, "go-down-symbolic", "Next match (Enter)", "win.find-next");
    GtkWidget *close = button(row, "window-close-symbolic", "Close search (Escape)", NULL);
    gtk_widget_add_css_class(close, "flat");
    g_signal_connect_object(close, "clicked", G_CALLBACK(close_bar), self, G_CONNECT_SWAPPED);

    f->replace_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(f->bar), f->replace_row);
    gtk_widget_set_visible(f->replace_row, FALSE);
    f->replacement = entry(GTK_BOX(f->replace_row), "Replace with");
    f->one = button(GTK_BOX(f->replace_row), NULL, "Replace", NULL);
    f->all = button(GTK_BOX(f->replace_row), NULL, "Replace All", NULL);
    describe(f->one, "Replace the current source match (choose one with Enter)");
    describe(f->all, "Replace all editable source matches; undo separately in each cell");
    g_signal_connect_object(f->one, "clicked", G_CALLBACK(replace), self, 0);
    g_signal_connect_object(f->all, "clicked", G_CALLBACK(replace), self, 0);
    row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4));
    gtk_box_append(GTK_BOX(f->bar), GTK_WIDGET(row));
    const char *kinds[] = {"All sources", "Code only", "Markdown only", "Outputs only", NULL};
    f->kind = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(kinds));
    describe(GTK_WIDGET(f->kind), "Search scope (outputs are read-only committed previews)");
    gtk_box_append(row, GTK_WIDGET(f->kind));
    g_signal_connect_object(f->kind, "notify::selected", G_CALLBACK(kind_changed), self, 0);
    f->outputs = option(self, row, "Outputs", "Include committed output previews (read-only)");
    f->selection = option(self, row, "Selection", "Search only the selected cells");
    f->match_case = option(self, row, "Aa", "Match case");
    f->word = option(self, row, "Word", "Whole words only");
    f->context = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(f->context, 0);
    gtk_label_set_ellipsize(f->context, PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(f->bar), GTK_WIDGET(f->context));
    f->keys = gtk_event_controller_key_new();
    gtk_event_controller_set_name(f->keys, "iocaste-find");
    gtk_event_controller_set_propagation_phase(f->keys, GTK_PHASE_CAPTURE);
    g_signal_connect(f->keys, "key-pressed", G_CALLBACK(key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), f->keys);
    status(self);
    return f->bar;
}

void ioc_find_reset(IocWindow *self)
{
    IocFind *f = self->find;
    if (!f)
        return;
    gtk_widget_set_visible(f->bar, FALSE);
    gtk_toggle_button_set_active(f->selection, FALSE);
    gtk_editable_set_text(GTK_EDITABLE(f->query), "");
    gtk_editable_set_text(GTK_EDITABLE(f->replacement), "");
    gtk_label_set_text(f->context, "");
    gtk_widget_set_tooltip_text(GTK_WIDGET(f->context), NULL);
    restart(self);
}

void ioc_find_free(IocWindow *self)
{
    if (!self->find)
        return;
    stop_reveal(self);
    IocFind *f = g_steal_pointer(&self->find);
    cancel(f);
    gtk_widget_remove_controller(GTK_WIDGET(self), f->keys);
    clear_scope(f);
    g_array_unref(f->matches);
    g_free(f);
}
