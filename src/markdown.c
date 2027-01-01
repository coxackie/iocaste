#include "markdown.h"
#include "image.h"
#include "tex.h"

#include <md4c.h>
#include <string.h>

#define MAX_SOURCE (1024 * 1024)
#define MAX_DEPTH 32
#define MAX_WIDGETS 1024
#define MAX_EVENTS 65536
#define MAX_MARKUP (128 * 1024)
#define MAX_DESTINATION 4096
#define MAX_IMAGES 32
#define MAX_LINKS 1024
#define MAX_FORMULAS 128

/* Tight lists can deliver text directly under LI, with no paragraph. Flush
 * that text before descending into a nested list, keeping its marker above. */
typedef struct {
    GtkBox *box;
    MD_BLOCKTYPE kind;
    const char *style;
    gboolean ordered, after_display;
    guint number, heading_level;
    MD_ALIGN align;
} Block;

typedef struct {
    guint start, len;
    gboolean display;
} Formula;

typedef struct {
    Block blocks[MAX_DEPTH + 1];
    guint depth, spans, events, widgets, images, links;
    const char *closing[MAX_DEPTH];
    GString *markup, *alt;
    /* Pango positions count visible UTF-8 bytes, not escaped markup bytes. */
    guint visible, math_start, n_formulas, total_formulas;
    guint link_start;
    GtkBitset *linked;
    Formula formulas[MAX_FORMULAS];
    guint image_depth;
    yyjson_val *attachments, *candidate;
    gsize image_end;
    GtkGrid *table;
    int row, column;
} Markdown;

static GtkWidget *label_new(const char *text)
{
    GtkWidget *widget = gtk_label_new(text);
    GtkLabel *label = GTK_LABEL(widget);
    gtk_label_set_selectable(label, TRUE);
    gtk_label_set_wrap(label, TRUE);
    gtk_label_set_wrap_mode(label, PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(label, 0);
    return widget;
}

static gboolean table_cell(const Block *block)
{
    return block->kind == MD_BLOCK_TH || block->kind == MD_BLOCK_TD;
}

static int flush(Markdown *md)
{
    Block *block = &md->blocks[md->depth];
    gboolean cell = table_cell(block);
    GString *markup = md->markup;
    if (!markup->len && !cell)
        return 0;
    if (++md->widgets > MAX_WIDGETS || markup->len > MAX_MARKUP || md->spans)
        return 1;

    /* Wait for the whole paragraph. An inline image must not split a label
     * (possibly in the middle of a link or other formatting). */
    GtkWidget *widget = NULL;
    if (md->candidate && markup->len == md->image_end)
        widget = ioc_image_new(md->candidate, NULL, md->alt->str, IOC_IMAGE_ATTACHMENT);
    md->candidate = NULL;
    if (!widget) {
        if (g_str_has_suffix(markup->str, "\n"))
            g_string_truncate(markup, markup->len - 1);
        widget = label_new(NULL);
        if (block->heading_level) {
            g_object_set(widget, "accessible-role", GTK_ACCESSIBLE_ROLE_HEADING, NULL);
            gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LEVEL,
                                           (int)block->heading_level, -1);
        }
        gtk_label_set_markup(GTK_LABEL(widget), markup->str);
        if (md->linked)
            g_object_set_data_full(G_OBJECT(widget), "markdown-links", g_steal_pointer(&md->linked),
                                   (GDestroyNotify)gtk_bitset_unref);
        if (block->style)
            gtk_widget_add_css_class(widget, block->style);
    }
    if (cell) {
        /* The table scrolls horizontally. Measuring wrapped cells at their
         * minimum width would reserve multiple lines even for short rows. */
        gtk_label_set_wrap(GTK_LABEL(widget), FALSE);
        gtk_widget_set_hexpand(widget, TRUE);
        gtk_widget_add_css_class(widget, "markdown-table-cell");
        gtk_label_set_xalign(GTK_LABEL(widget), block->align == MD_ALIGN_RIGHT ? 1 :
                                                block->align == MD_ALIGN_CENTER ? 0.5 : 0);
    }
    if (md->n_formulas && GTK_IS_LABEL(widget)) {
        Formula first = md->formulas[0];
        const char *text = gtk_label_get_text(GTK_LABEL(widget));
        if (!cell && md->n_formulas == 1 && first.display && !first.start && first.len == strlen(text)) {
            /* Use the label's decoded text, not the XML-escaped matrix separators. */
            GtkWidget *display = ioc_display_math(text);
            g_object_unref(g_object_ref_sink(widget));
            widget = display;
        } else {
            for (guint i = 0; i < md->n_formulas; i++) {
                Formula f = md->formulas[i];
                if (f.display)
                    continue;
                if (GTK_IS_LABEL(widget))
                    widget = ioc_tex_overlay(GTK_LABEL(widget));
                ioc_inline_math(GTK_OVERLAY(widget), f.start, f.len);
            }
        }
    }
    md->visible = md->n_formulas = 0;
    if (cell) {
        gtk_grid_attach(md->table, widget, md->column++, md->row, 1, 1);
    } else {
        gtk_box_append(block->box, widget);
    }
    g_string_truncate(markup, 0);
    return 0;
}

static int enter_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (md->depth == MAX_DEPTH || ++md->events > MAX_EVENTS || flush(md))
        return 1;
    Block *parent = &md->blocks[md->depth];
    Block *block = &md->blocks[++md->depth];
    *block = (Block){ .kind = kind, .box = parent->box };
    switch (kind) {
    case MD_BLOCK_H: {
        static const char *const headings[] = { "title-1", "title-2", "title-3", "title-4", "heading", "heading" };
        block->heading_level = ((MD_BLOCK_H_DETAIL *)detail)->level;
        block->style = headings[block->heading_level - 1];
        break;
    }
    case MD_BLOCK_CODE:
        block->style = "markdown-code";
        break;
    case MD_BLOCK_HR:
        md->widgets++;
        gtk_box_append(parent->box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        break;
    case MD_BLOCK_QUOTE: {
        md->widgets++;
        GtkWidget *quote = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(quote, "markdown-quote");
        gtk_box_append(parent->box, quote);
        block->box = GTK_BOX(quote);
        break;
    }
    case MD_BLOCK_OL:
        block->ordered = TRUE;
        block->number = ((MD_BLOCK_OL_DETAIL *)detail)->start;
        break;
    case MD_BLOCK_LI: {
        MD_BLOCK_LI_DETAIL *item = detail;
        char number[24];
        const char *marker = "•";
        if (parent->ordered) {
            g_snprintf(number, sizeof number, "%u.", parent->number++);
            marker = number;
        }
        if (item->is_task)
            marker = item->task_mark == ' ' ? "☐" : "☑";
        md->widgets += 3;
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *bullet = gtk_label_new(marker);
        if (item->is_task)
            gtk_accessible_update_property(GTK_ACCESSIBLE(bullet), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           item->task_mark == ' ' ? "Incomplete task" : "Completed task", -1);
        gtk_widget_set_valign(bullet, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(row), bullet);
        GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_hexpand(body, TRUE);
        gtk_box_append(GTK_BOX(row), body);
        gtk_box_append(parent->box, row);
        block->box = GTK_BOX(body);
        break;
    }
    case MD_BLOCK_TABLE: {
        md->widgets += 2;
        GtkWidget *scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        md->table = GTK_GRID(gtk_grid_new());
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(md->table));
        gtk_box_append(parent->box, scroll);
        md->row = -1;
        break;
    }
    case MD_BLOCK_TR:
        md->row++;
        md->column = 0;
        break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        block->align = ((MD_BLOCK_TD_DETAIL *)detail)->align;
        if (kind == MD_BLOCK_TH)
            block->style = "heading";
        break;
    default:
        break;
    }
    return md->widgets > MAX_WIDGETS;
}

static int leave_block(MD_BLOCKTYPE kind, void *detail, void *data)
{
    (void)kind;
    (void)detail;
    Markdown *md = data;
    if (flush(md))
        return 1;
    md->depth--;
    return 0;
}

static void append_escaped(GString *markup, const char *text, gssize len)
{
    g_autofree char *escaped = g_markup_escape_text(text, len);
    g_string_append(markup, escaped);
}

static gboolean web_link(const char *url)
{
    if (g_ascii_strncasecmp(url, "https://", 8) && g_ascii_strncasecmp(url, "http://", 7))
        return FALSE;
    for (const char *p = url; *p; p++)
        if (g_ascii_iscntrl(*p) || strchr(" \\\"<>", *p))
            return FALSE;
    g_autoptr(GUri) uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    const char *host = uri ? g_uri_get_host(uri) : NULL;
    return host && *host && !g_uri_get_userinfo(uri) && !strpbrk(host, " \t\r\n/\\");
}

/* md4c reports displays as spans even between lines of prose. Split only
 * where we can close a complete label without breaking markup or a table. */
static gboolean split_display(const Markdown *md, MD_SPANTYPE kind)
{
    return kind == MD_SPAN_LATEXMATH_DISPLAY && !md->spans && !table_cell(&md->blocks[md->depth]);
}

static int enter_span(MD_SPANTYPE kind, void *detail, void *data)
{
    Markdown *md = data;
    if (md->spans == MAX_DEPTH || ++md->events > MAX_EVENTS)
        return 1;
    md->blocks[md->depth].after_display = FALSE;
    if (split_display(md, kind)) {
        GString *markup = md->markup;
        while (markup->len && g_ascii_isspace(markup->str[markup->len - 1])) {
            g_string_truncate(markup, markup->len - 1);
            md->visible--;
        }
        if (flush(md))
            return 1;
    }
    const char **close = &md->closing[md->spans++];
    *close = "";
    if (md->image_depth)
        return 0;
    const char *open = "";
    switch (kind) {
    case MD_SPAN_STRONG: open = "<b>"; *close = "</b>"; break;
    case MD_SPAN_EM: open = "<i>"; *close = "</i>"; break;
    case MD_SPAN_DEL: open = "<s>"; *close = "</s>"; break;
    case MD_SPAN_CODE: open = "<tt>"; *close = "</tt>"; break;
    case MD_SPAN_LATEXMATH:
    case MD_SPAN_LATEXMATH_DISPLAY:
        md->math_start = md->visible;
        open = *close = kind == MD_SPAN_LATEXMATH ? "$" : "$$";
        md->visible += strlen(open);
        break;
    case MD_SPAN_A: {
        MD_ATTRIBUTE href = ((MD_SPAN_A_DETAIL *)detail)->href;
        if (href.size && href.size <= MAX_DESTINATION) {
            g_autofree char *url = g_strndup(href.text, href.size);
            if (web_link(url)) {
                if (++md->links > MAX_LINKS)
                    return 1;
                md->link_start = md->visible;
                g_string_append(md->markup, "<a href=\"");
                append_escaped(md->markup, url, -1);
                open = "\">";
                *close = "</a>";
            }
        }
        break;
    }
    case MD_SPAN_IMG: {
        MD_ATTRIBUTE src = ((MD_SPAN_IMG_DETAIL *)detail)->src;
        md->image_depth = md->spans;
        md->candidate = NULL;
        g_string_truncate(md->alt, 0);
        if (md->spans == 1 && !md->markup->len && md->blocks[md->depth].kind == MD_BLOCK_P &&
            src.size && src.size <= MAX_DESTINATION && md->images < MAX_IMAGES) {
            g_autofree char *url = g_strndup(src.text, src.size);
            if (g_str_has_prefix(url, "attachment:")) {
                md->images++;
                const char *key = url + strlen("attachment:");
                md->candidate = yyjson_obj_get(md->attachments, key);
                if (!md->candidate) {
                    g_autofree char *decoded = g_uri_unescape_string(key, NULL);
                    if (decoded)
                        md->candidate = yyjson_obj_get(md->attachments, decoded);
                }
            }
        }
        break;
    }
    default:
        break;
    }
    g_string_append(md->markup, open);
    return md->markup->len > MAX_MARKUP;
}

static int leave_span(MD_SPANTYPE kind, void *detail, void *data)
{
    (void)detail;
    Markdown *md = data;
    if (!md->image_depth && (kind == MD_SPAN_LATEXMATH || kind == MD_SPAN_LATEXMATH_DISPLAY)) {
        gboolean display = kind == MD_SPAN_LATEXMATH_DISPLAY;
        md->visible += display ? 2 : 1;
        guint len = md->visible - md->math_start;
        if (len <= IOC_TEX_LIMIT && md->total_formulas < MAX_FORMULAS) {
            md->formulas[md->n_formulas++] = (Formula){ md->math_start, len, display };
            md->total_formulas++;
            md->widgets += 2;
        }
    }
    if (md->spans == md->image_depth) {
        md->image_depth = 0;
        if (!md->alt->len)
            g_string_append(md->alt, "Image");
        g_string_append_c(md->markup, '[');
        append_escaped(md->markup, md->alt->str, md->alt->len);
        g_string_append_c(md->markup, ']');
        md->visible += md->alt->len + 2;
        md->image_end = md->markup->len;
    }
    const char *close = md->closing[--md->spans];
    if (kind == MD_SPAN_A && *close && md->visible > md->link_start) {
        if (!md->linked)
            md->linked = gtk_bitset_new_empty();
        gtk_bitset_add_range(md->linked, md->link_start, md->visible - md->link_start);
    }
    g_string_append(md->markup, close);
    if (split_display(md, kind)) {
        md->blocks[md->depth].after_display = TRUE;
        return flush(md);
    }
    return 0;
}

gunichar ioc_markdown_entity(const char *text, gsize len)
{
    static const struct { const char *name; gunichar ch; } names[] = {
        { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' },
        { "&apos;", '\'' }, { "&nbsp;", 0xa0 }, { "&copy;", 0xa9 }
    };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++)
        if (strlen(names[i].name) == len && !memcmp(text, names[i].name, len))
            return names[i].ch;
    if (len > 3 && text[1] == '#') {
        gboolean hex = text[2] == 'x' || text[2] == 'X';
        g_autofree char *number = g_strndup(text, len - 1);
        guint64 value = g_ascii_strtoull(number + (hex ? 3 : 2), NULL, hex ? 16 : 10);
        if (value <= 0x10ffff && g_unichar_validate(value) && !g_unichar_iscntrl(value))
            return value;
    }
    return 0;
}

static int text_event(MD_TEXTTYPE kind, const char *text, MD_SIZE len, void *data)
{
    Markdown *md = data;
    if (++md->events > MAX_EVENTS)
        return 1;
    /* A display already supplies the break before the next line of prose. */
    Block *block = &md->blocks[md->depth];
    if (block->after_display) {
        block->after_display = FALSE;
        if (kind == MD_TEXT_SOFTBR || kind == MD_TEXT_BR)
            return 0;
        if (kind == MD_TEXT_NORMAL) {
            while (len && g_ascii_isspace(*text)) {
                text++;
                len--;
            }
        }
    }
    char utf8[6];
    if (kind == MD_TEXT_SOFTBR || kind == MD_TEXT_BR) {
        text = kind == MD_TEXT_BR ? "\n" : " ";
        len = 1;
    } else if (kind == MD_TEXT_ENTITY) {
        gunichar decoded = ioc_markdown_entity(text, len);
        if (decoded) {
            len = g_unichar_to_utf8(decoded, utf8);
            text = utf8;
        }
    }

    if (md->image_depth)
        g_string_append_len(md->alt, text, len);
    else {
        append_escaped(md->markup, text, len);
        md->visible += len;
    }
    return md->markup->len > MAX_MARKUP || md->alt->len > MAX_MARKUP;
}

static void clear(GtkBox *preview)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(preview))))
        gtk_box_remove(preview, child);
}

void ioc_markdown_show(GtkBox *preview, const IocCell *cell)
{
    clear(preview);
    if (!cell)
        return;
    static const MD_PARSER parser = {
        .flags = MD_FLAG_TABLES | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH | MD_FLAG_LATEXMATHSPANS,
        .enter_block = enter_block, .leave_block = leave_block,
        .enter_span = enter_span, .leave_span = leave_span, .text = text_event,
    };
    const GString *source = ioc_cell_source(cell);
    g_autoptr(GString) markup = g_string_new(NULL);
    g_autoptr(GString) alt = g_string_new(NULL);
    Markdown md = { .blocks[0].box = preview, .markup = markup, .alt = alt,
                    .attachments = ioc_cell_attachments(cell) };
    if (source->len > MAX_SOURCE || md_parse(source->str, source->len, &parser, &md)) {
        g_clear_pointer(&md.linked, gtk_bitset_unref);
        clear(preview);
        GtkWidget *notice = gtk_label_new("Markdown preview limited · Edit to see the full source");
        gtk_widget_add_css_class(notice, "dim-label");
        gtk_label_set_wrap(GTK_LABEL(notice), TRUE);
        gtk_box_append(preview, notice);
        const char *end = source->str + MIN(source->len, 16384);
        while ((*end & 0xc0) == 0x80)
            end--;
        g_autofree char *literal = g_strndup(source->str, end - source->str);
        GtkWidget *label = label_new(literal);
        gtk_widget_add_css_class(label, "markdown-code");
        gtk_box_append(preview, label);
    } else if (!gtk_widget_get_first_child(GTK_WIDGET(preview))) {
        GtkWidget *hint = gtk_label_new("Empty Markdown cell");
        gtk_widget_add_css_class(hint, "dim-label");
        gtk_box_append(preview, hint);
    }
}
