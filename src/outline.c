#include "outline.h"
#include "navigation.h"

#include <md4c.h>

#define MAX_TITLE_BYTES 4096

typedef struct Heading Heading;
struct Heading {
    char *title;
    guint level, depth, first, end;
    Heading *parent;
};

typedef struct {
    IocCell *cell;
    GString *source;
    GPtrArray *headings;
    Heading *section; /* Borrowed from this or an earlier Markdown cell. */
} Page;

struct IocOutline {
    IocNotebook *book;
    guint64 revision;
    GArray *pages; /* One entry per model cell; only Markdown has a parse cache. */
    guint headings, folds, applied, hidden_until;
    gboolean ready, refresh;
    GtkMenuButton *button;
    GtkPopover *popup;
    GtkSearchEntry *search;
    GtkScrolledWindow *scroll;
    GtkListView *list;
    GtkStringFilter *filter;
    GtkButton *toggle;
    GtkWidget *empty;
};

static void heading_free(gpointer data)
{
    Heading *heading = data;
    g_free(heading->title);
    g_free(heading);
}

static void page_clear(gpointer data)
{
    Page *page = data;
    if (page->source) {
        g_string_free(page->source, TRUE);
        g_ptr_array_unref(page->headings);
    }
}

typedef struct {
    GPtrArray *headings;
    GString *text;
    guint level;
} Parse;

static int enter_block(MD_BLOCKTYPE type, void *detail, void *data)
{
    Parse *parse = data;
    if (type == MD_BLOCK_H)
        parse->level = ((MD_BLOCK_H_DETAIL *)detail)->level;
    return 0;
}

static int leave_block(MD_BLOCKTYPE type, void *detail, void *data)
{
    (void)detail;
    Parse *parse = data;
    if (type == MD_BLOCK_H) {
        Heading *heading = g_new0(Heading, 1);
        heading->level = parse->level;
        char *text = g_strstrip(parse->text->str);
        heading->title = g_strdup(*text ? text : "Untitled heading");
        g_ptr_array_add(parse->headings, heading);
        g_string_truncate(parse->text, 0);
        parse->level = 0;
    }
    return 0;
}

static int span(MD_SPANTYPE type, void *detail, void *data)
{
    (void)type;
    (void)detail;
    (void)data;
    return 0;
}

static int text_event(MD_TEXTTYPE type, const char *text, MD_SIZE len, void *data)
{
    Parse *parse = data;
    GString *title = parse->text;
    if (!parse->level || title->len >= MAX_TITLE_BYTES)
        return 0;
    if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR) {
        g_string_append_c(title, ' ');
    } else if (type == MD_TEXT_NULLCHAR) {
        g_string_append_unichar(title, 0xfffd);
    } else if (len > MAX_TITLE_BYTES - title->len) {
        /* Bound label layout, not the scan for subsequent headings. */
        const char *end = text + (MAX_TITLE_BYTES - title->len);
        while (end > text && (*end & 0xc0) == 0x80)
            end--;
        g_string_append_len(title, text, end - text);
        g_string_append(title, "…");
    } else {
        g_string_append_len(title, text, len);
    }
    return 0;
}

static void parse_page(Page *page, const GString *source)
{
    /* Use the preview's dialect; in particular, let the block parser handle
     * fences, indentation, containers and multiline Setext headings. */
    static const MD_PARSER parser = {
        .flags = MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH | MD_FLAG_LATEXMATHSPANS,
        .enter_block = enter_block, .leave_block = leave_block,
        .enter_span = span, .leave_span = span, .text = text_event,
    };
    page->source = g_string_new_len(source->str, source->len);
    page->headings = g_ptr_array_new_with_free_func(heading_free);
    g_autoptr(GString) text = g_string_new(NULL);
    Parse parse = { .headings = page->headings, .text = text };
    if (md_parse(source->str, source->len, &parser, &parse))
        g_ptr_array_set_size(page->headings, 0);
}

static void index_book(IocWindow *self)
{
    IocOutline *outline = self->outline;
    IocNotebook *book = self->book;
    guint64 revision = ioc_notebook_revision(book);
    if (outline->book == book && outline->revision == revision)
        return;

    guint count = ioc_notebook_count(book);
    gboolean changed = outline->book != book || outline->pages->len != count;
    outline->book = book;
    outline->revision = revision;
    g_array_set_size(outline->pages, count);
    for (guint i = 0; i < count; i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        const GString *source = g_str_equal(ioc_cell_kind(cell), "markdown") ? ioc_cell_source(cell) : NULL;
        Page *page = &g_array_index(outline->pages, Page, i);
        /* Even non-heading cards can move across fold boundaries. Check their
         * identity too, but never reparse Markdown for an output-only edit. */
        if (page->cell == cell && ((!source && !page->source) ||
            (source && page->source && g_string_equal(page->source, source))))
            continue;
        page_clear(page);
        *page = (Page){ .cell = cell };
        if (source && source->len <= G_MAXUINT)
            parse_page(page, source);
        changed = TRUE;
    }
    if (!changed)
        return;

    outline->headings = 0;
    Heading *current = NULL;
    for (guint i = 0; i < count; i++) {
        Page *page = &g_array_index(outline->pages, Page, i);
        for (guint j = 0; page->headings && j < page->headings->len; j++) {
            Heading *heading = g_ptr_array_index(page->headings, j);
            while (current && current->level >= heading->level) {
                current->end = i;
                current = current->parent;
            }
            heading->first = i;
            heading->end = count;
            heading->parent = current;
            heading->depth = current ? current->depth + 1 : 0;
            current = heading;
            outline->headings++;
        }
        page->section = current;
    }
    outline->applied = 0;
    outline->refresh = TRUE;
}

static Heading *section_at(IocOutline *outline, guint index)
{
    return index < outline->pages->len ? g_array_index(outline->pages, Page, index).section : NULL;
}

gboolean ioc_outline_section(IocWindow *self, guint index, guint *first, guint *end)
{
    if (!self->outline || !self->book)
        return FALSE;
    index_book(self);
    Heading *heading = section_at(self->outline, index);
    if (!heading)
        return FALSE;
    if (first)
        *first = heading->first;
    if (end)
        *end = heading->end;
    return TRUE;
}

static gboolean foldable(Heading *heading)
{
    return heading && heading->end > heading->first + 1;
}

/* A fold belongs to the live heading card, not its position, persisted ID or
 * title. The button doubles as the marker and moves with the card. */
static GtkWidget *marker(GtkWidget *card)
{
    return g_object_get_data(G_OBJECT(card), "outline-expand");
}

static void expand(GtkWidget *card)
{
    GtkWidget *button = g_object_steal_data(G_OBJECT(card), "outline-expand");
    gtk_box_remove(GTK_BOX(card), button);
}

static gboolean folded(IocWindow *self, Heading *heading)
{
    /* An earlier heading sharing the card can still be an ancestor after
     * the last heading's section (and therefore its fold) has ended. */
    return heading && heading->first < self->rows->len &&
           section_at(self->outline, heading->first) == heading &&
           marker(g_ptr_array_index(self->rows, heading->first)) != NULL;
}

static void apply_cards(IocWindow *self)
{
    IocOutline *outline = self->outline;
    if (!outline->applied || outline->applied > self->rows->len) {
        outline->applied = 0;
        outline->hidden_until = 0;
        outline->folds = 0;
    }
    /* Continue at the newly built prefix. Nested markers remain on hidden
     * cards, and take effect again when their outer fold is lifted. */
    for (guint i = outline->applied; i < self->rows->len; i++) {
        GtkWidget *card = g_ptr_array_index(self->rows, i);
        gtk_widget_set_visible(card, i >= outline->hidden_until);
        GtkWidget *button = marker(card);
        if (!button)
            continue;
        Heading *heading = section_at(outline, i);
        if (!foldable(heading) || heading->first != i ||
            g_object_get_data(G_OBJECT(button), "cell") != ioc_notebook_cell(self->book, i)) {
            expand(card);
            continue;
        }
        guint n = heading->end - i - 1;
        g_autofree char *label = g_strdup_printf("Show %u folded %s", n, n == 1 ? "cell" : "cells");
        if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(button)), label))
            gtk_button_set_label(GTK_BUTTON(button), label);
        outline->hidden_until = MAX(outline->hidden_until, heading->end);
        outline->folds++;
    }
    outline->applied = self->rows->len;
}

void ioc_outline_reveal(IocWindow *self, guint index)
{
    IocOutline *outline = self->outline;
    if (!outline || !self->book || !self->rows)
        return;
    index_book(self);
    for (Heading *h = section_at(outline, index); h; h = h->parent) {
        if (h->first < index && folded(self, h)) {
            expand(g_ptr_array_index(self->rows, h->first));
            outline->applied = 0;
            outline->refresh = TRUE;
        }
    }
    apply_cards(self);
    ioc_window_enable(self, "unfold-all", outline->ready && outline->folds);
}

/* Selection spans model cells. Expose all of them before a group edit can
 * affect a cell the user would otherwise not see. */
void ioc_outline_reveal_range(IocWindow *self, guint first, guint end)
{
    IocOutline *outline = self->outline;
    for (guint i = first; i + 1 < end; i++) {
        GtkWidget *card = g_ptr_array_index(self->rows, i);
        if (marker(card)) {
            expand(card);
            outline->applied = 0;
            outline->refresh = TRUE;
        }
    }
    ioc_outline_reveal(self, first);
}

guint ioc_outline_neighbor(IocWindow *self, guint index, gboolean up)
{
    IocOutline *outline = self->outline;
    guint next = up ? index - 1 : index + 1;
    if (next >= outline->pages->len)
        return G_MAXUINT;
    for (Heading *h = section_at(outline, next); h; h = h->parent) {
        if (h->first < next && next < h->end && folded(self, h))
            next = up ? h->first : h->end;
    }
    return next < outline->pages->len ? next : G_MAXUINT;
}

static void expand_clicked(GtkWidget *button, IocWindow *self);

static void toggle_section(IocWindow *self, guint index, GtkWidget *expand_button)
{
    IocOutline *outline = self->outline;
    if (!outline || !outline->ready)
        return;
    index_book(self);
    Heading *heading = section_at(outline, index);
    if (!foldable(heading) || (expand_button && heading->first != index))
        return;
    guint first = heading->first;
    IocCell *cell = ioc_notebook_cell(self->book, first);
    gtk_menu_button_popdown(outline->button);
    /* Clear any cell range and move focus out of the body BEFORE hiding it.
     * Focus may build rows and synchronously update the window. */
    ioc_editor_focus(self, first);
    if (self->outline != outline || !outline->ready || self->selected != first || first >= self->rows->len ||
        cell != ioc_notebook_cell(self->book, first))
        return;
    heading = section_at(outline, first);
    GtkWidget *card = g_ptr_array_index(self->rows, first);
    if (!foldable(heading) || heading->first != first || (expand_button && marker(card) != expand_button))
        return;
    if (marker(card)) {
        expand(card);
    } else {
        GtkWidget *button = gtk_button_new();
        gtk_widget_set_halign(button, GTK_ALIGN_START);
        gtk_widget_add_css_class(button, "flat");
        g_object_set_data(G_OBJECT(button), "cell", cell);
        g_object_set_data(G_OBJECT(card), "outline-expand", button);
        g_signal_connect_object(button, "clicked", G_CALLBACK(expand_clicked), self, 0);
        gtk_box_append(GTK_BOX(card), button);
    }
    outline->applied = 0;
    outline->refresh = TRUE;
    ioc_window_update(self);
}

static void expand_clicked(GtkWidget *button, IocWindow *self)
{
    GtkWidget *card = gtk_widget_get_parent(button);
    guint index;
    if (self->outline && card && marker(card) == button && g_ptr_array_find(self->rows, card, &index))
        toggle_section(self, index, button);
}

static void fold_section(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    toggle_section(self, self->selected, NULL);
}

static void unfold_all(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    IocOutline *outline = self->outline;
    if (!outline || !outline->ready)
        return;
    gtk_menu_button_popdown(outline->button);
    for (guint i = 0; i < self->rows->len; i++) {
        GtkWidget *card = g_ptr_array_index(self->rows, i);
        if (marker(card))
            expand(card);
    }
    outline->applied = 0;
    outline->refresh = TRUE;
    ioc_window_update(self);
}

static void setup_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer data)
{
    (void)factory;
    (void)data;
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_box_append(GTK_BOX(row), title);
    GtkWidget *position = gtk_label_new(NULL);
    gtk_widget_add_css_class(position, "dim-label");
    gtk_widget_add_css_class(position, "caption");
    gtk_box_append(GTK_BOX(row), position);
    gtk_widget_set_margin_top(row, 5);
    gtk_widget_set_margin_bottom(row, 5);
    gtk_list_item_set_child(item, row);
}

static void bind_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer data)
{
    (void)factory;
    (void)data;
    GObject *object = gtk_list_item_get_item(item);
    GtkWidget *row = gtk_list_item_get_child(item);
    guint depth = GPOINTER_TO_UINT(g_object_get_data(object, "depth"));
    guint index = GPOINTER_TO_UINT(g_object_get_data(object, "index"));
    const char *status = g_object_get_data(object, "folded") ? "Folded · " : "";
    g_autofree char *position = g_strdup_printf("%sCell %u", status, index + 1);
    gtk_widget_set_margin_start(row, depth * 16);
    gtk_label_set_text(GTK_LABEL(gtk_widget_get_first_child(row)), gtk_string_object_get_string(GTK_STRING_OBJECT(object)));
    gtk_label_set_text(GTK_LABEL(gtk_widget_get_last_child(row)), position);
}


static void navigate(GtkListView *list, guint position, IocWindow *self)
{
    IocOutline *outline = self->outline;
    if (!outline || !outline->ready || outline->list != list || !gtk_widget_get_mapped(GTK_WIDGET(outline->popup)))
        return;
    index_book(self);
    if (outline->refresh || position == GTK_INVALID_LIST_POSITION)
        return;
    GListModel *model = G_LIST_MODEL(gtk_list_view_get_model(list));
    g_autoptr(GObject) item = g_list_model_get_item(model, position);
    if (!item)
        return;
    guint index = GPOINTER_TO_UINT(g_object_get_data(item, "index"));
    gtk_menu_button_popdown(outline->button);
    /* Small reports have historically transferred focus when the popover
     * closes. Never hold the popover's input grab over a long build. */
    if (ioc_notebook_count(self->book) <= 100)
        ioc_editor_ensure(self, index);
    ioc_editor_jump(self, index);
}

static void search_changed(GtkEditable *entry, IocWindow *self)
{
    IocOutline *outline = self->outline;
    if (!outline || !outline->list)
        return;
    gtk_string_filter_set_search(outline->filter, gtk_editable_get_text(entry));
    GtkSelectionModel *model = gtk_list_view_get_model(outline->list);
    gboolean any = g_list_model_get_n_items(G_LIST_MODEL(model)) != 0;
    gtk_widget_set_visible(outline->empty, !any);
    gtk_widget_set_visible(GTK_WIDGET(outline->scroll), any);
    if (any)
        gtk_list_view_scroll_to(outline->list, 0, GTK_LIST_SCROLL_SELECT, NULL);
}

static void search_activate(GtkSearchEntry *entry, IocWindow *self)
{
    (void)entry;
    IocOutline *outline = self->outline;
    if (!outline || !outline->list)
        return;
    GtkSelectionModel *model = gtk_list_view_get_model(outline->list);
    navigate(outline->list, gtk_single_selection_get_selected(GTK_SINGLE_SELECTION(model)), self);
}

static void show_list(IocWindow *self)
{
    IocOutline *outline = self->outline;
    Heading *current = section_at(outline, self->selected);
    guint selected = 0, position = 0;
    GListStore *titles = g_list_store_new(GTK_TYPE_STRING_OBJECT);
    for (guint i = 0; i < outline->pages->len; i++) {
        Page *page = &g_array_index(outline->pages, Page, i);
        for (guint j = 0; page->headings && j < page->headings->len; j++) {
            Heading *h = g_ptr_array_index(page->headings, j);
            g_autoptr(GtkStringObject) item = gtk_string_object_new(h->title);
            g_object_set_data(G_OBJECT(item), "index", GUINT_TO_POINTER(i));
            g_object_set_data(G_OBJECT(item), "depth", GUINT_TO_POINTER(h->depth));
            if (folded(self, h))
                g_object_set_data(G_OBJECT(item), "folded", GINT_TO_POINTER(1));
            if (h == current)
                selected = position;
            g_list_store_append(titles, item);
            position++;
        }
    }
    /* A replaced list cannot activate a position in a newer document or
     * revision. Its filter and rows hold no borrowed Heading pointers. */
    GtkFilterListModel *filtered = gtk_filter_list_model_new(G_LIST_MODEL(titles), GTK_FILTER(g_object_ref(outline->filter)));
    GtkSingleSelection *selection = gtk_single_selection_new(G_LIST_MODEL(filtered));
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(setup_item), NULL);
    g_signal_connect(factory, "bind", G_CALLBACK(bind_item), NULL);
    GtkWidget *list = gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory);
    outline->list = GTK_LIST_VIEW(list);
    gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Notebook headings", -1);
    gtk_list_view_set_single_click_activate(outline->list, TRUE);
    g_signal_connect_object(list, "activate", G_CALLBACK(navigate), self, 0);
    gtk_scrolled_window_set_child(outline->scroll, list);
    outline->refresh = FALSE;
    search_changed(GTK_EDITABLE(outline->search), self);
    if (current && !*gtk_editable_get_text(GTK_EDITABLE(outline->search)))
        gtk_list_view_scroll_to(outline->list, selected, GTK_LIST_SCROLL_SELECT, NULL);
}

static void popup_mapped(GtkWidget *popup, IocWindow *self)
{
    (void)popup;
    IocOutline *outline = self->outline;
    if (!outline || !outline->ready)
        return;
    ioc_editor_cancel_jump(self);
    index_book(self);
    gtk_editable_set_text(GTK_EDITABLE(outline->search), "");
    show_list(self);
    gtk_widget_grab_focus(GTK_WIDGET(outline->search));
}

static void open_outline(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocOutline *outline = IOC_WINDOW(data)->outline;
    if (outline && outline->ready)
        gtk_menu_button_popup(outline->button);
}

void ioc_outline_update(IocWindow *self, gboolean ready)
{
    IocOutline *outline = self->outline;
    if (!outline)
        return;
    outline->ready = ready && self->book != NULL;
    /* An edit can bring the focused cell into a previously folded section. */
    ioc_outline_reveal(self, self->selected);
    Heading *heading = section_at(outline, self->selected);
    gboolean available = outline->ready && outline->headings;
    ioc_window_enable(self, "outline", available);
    ioc_window_enable(self, "fold-section", outline->ready && foldable(heading));
    gtk_widget_set_sensitive(GTK_WIDGET(outline->button), available);
    const char *label = folded(self, heading) ? "Unfold Section" : "Fold Section";
    if (g_strcmp0(gtk_button_get_label(outline->toggle), label))
        gtk_button_set_label(outline->toggle, label);
    if (gtk_widget_get_mapped(GTK_WIDGET(outline->popup))) {
        if (!available)
            gtk_menu_button_popdown(outline->button);
        else if (outline->refresh)
            show_list(self);
    }
}

GtkWidget *ioc_outline_setup(IocWindow *self)
{
    const GActionEntry actions[] = {
        { .name = "outline", .activate = open_outline },
        { .name = "fold-section", .activate = fold_section },
        { .name = "unfold-all", .activate = unfold_all },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    IocOutline *outline = self->outline = g_new0(IocOutline, 1);
    outline->pages = g_array_new(FALSE, TRUE, sizeof(Page));
    g_array_set_clear_func(outline->pages, page_clear);
    GtkWidget *button = gtk_menu_button_new();
    outline->button = GTK_MENU_BUTTON(button);
    gtk_menu_button_set_icon_name(outline->button, "view-list-symbolic");
    gtk_widget_set_tooltip_text(button, "Notebook Outline");
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, "Notebook Outline", -1);
    gtk_widget_add_css_class(button, "notebook-outline");
    outline->popup = GTK_POPOVER(gtk_popover_new());
    gtk_menu_button_set_popover(outline->button, GTK_WIDGET(outline->popup));
    GtkBox *box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 8));
    gtk_popover_set_child(outline->popup, GTK_WIDGET(box));
    outline->search = GTK_SEARCH_ENTRY(gtk_search_entry_new());
    gtk_search_entry_set_placeholder_text(outline->search, "Find a heading");
    gtk_accessible_update_property(GTK_ACCESSIBLE(outline->search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Find a heading",
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Press Enter to go to the selected heading", -1);
    gtk_box_append(box, GTK_WIDGET(outline->search));
    GtkExpression *text = gtk_property_expression_new(GTK_TYPE_STRING_OBJECT, NULL, "string");
    outline->filter = gtk_string_filter_new(text);
    gtk_string_filter_set_ignore_case(outline->filter, TRUE);
    outline->scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_policy(outline->scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_width(outline->scroll, 304);
    gtk_scrolled_window_set_max_content_height(outline->scroll, 340);
    gtk_scrolled_window_set_propagate_natural_height(outline->scroll, TRUE);
    gtk_box_append(box, GTK_WIDGET(outline->scroll));
    outline->empty = gtk_label_new("No matching headings");
    gtk_widget_add_css_class(outline->empty, "dim-label");
    gtk_box_append(box, outline->empty);
    GtkBox *bar = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    gtk_box_append(box, GTK_WIDGET(bar));
    outline->toggle = GTK_BUTTON(gtk_button_new_with_label("Fold Section"));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(outline->toggle), "win.fold-section");
    gtk_box_append(bar, GTK_WIDGET(outline->toggle));
    GtkWidget *all = gtk_button_new_with_label("Unfold All");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(all), "win.unfold-all");
    gtk_box_append(bar, all);
    g_signal_connect_object(outline->popup, "map", G_CALLBACK(popup_mapped), self, 0);

    g_signal_connect_object(outline->search, "changed", G_CALLBACK(search_changed), self, 0);
    g_signal_connect_object(outline->search, "activate", G_CALLBACK(search_activate), self, 0);
    g_signal_connect_object(outline->search, "stop-search", G_CALLBACK(gtk_menu_button_popdown), button, G_CONNECT_SWAPPED);
    return button;
}

void ioc_outline_reset(IocWindow *self)
{
    IocOutline *outline = self->outline;
    if (!outline)
        return;
    outline->ready = FALSE;
    gtk_menu_button_popdown(outline->button);
    outline->list = NULL;
    gtk_scrolled_window_set_child(outline->scroll, NULL);
    outline->book = NULL;
    g_array_set_size(outline->pages, 0);
    outline->headings = outline->folds = outline->applied = 0;
}

void ioc_outline_free(IocWindow *self)
{
    IocOutline *outline = g_steal_pointer(&self->outline);
    if (!outline)
        return;
    g_array_unref(outline->pages);
    g_object_unref(outline->filter);
    g_free(outline);
}
