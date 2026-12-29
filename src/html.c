#include "html.h"

#include <gumbo.h>
#include <string.h>

#define MAX_HTML_BYTES 32768u
#define MAX_ROWS 64u
#define MAX_COLUMNS 16u
#define MAX_CELLS 256u
#define MAX_STYLES 8192u

G_STATIC_ASSERT(MAX_COLUMNS <= IOC_TABLE_MAX_COLUMNS);

typedef struct {
    GPtrArray *blocks;
    GHashTable *styles;
    guint nodes, attributes, css, offset, paragraphs, cells, formulas;
} Preview;

static void block_free(gpointer data)
{
    IocHtmlBlock *block = data;
    g_free(block->text);
    g_clear_pointer(&block->runs, g_array_unref);
    g_free(block);
}

static IocHtmlBlock *add_block(Preview *p, IocHtmlKind kind)
{
    IocHtmlBlock *block = g_new0(IocHtmlBlock, 1);
    block->kind = kind;
    g_ptr_array_add(p->blocks, block);
    return block;
}

static gboolean literal(const char *s, gsize len)
{
    if (!s || !g_utf8_validate(s, len, NULL))
        return FALSE;
    for (const char *c = s; c < s + len; c = g_utf8_next_char(c))
        if (*c != '\n' && *c != '\t' && g_unichar_iscntrl(g_utf8_get_char(c)))
            return FALSE;
    return TRUE;
}

static gboolean append(GString *input, yyjson_val *value)
{
    gsize len = yyjson_get_len(value);
    const char *s = yyjson_get_str(value);
    if (len > MAX_HTML_BYTES - input->len || !literal(s, len))
        return FALSE;
    g_string_append_len(input, s, len);
    return TRUE;
}

static GumboTag tag(const GumboNode *node)
{
    return node->type == GUMBO_NODE_ELEMENT ? node->v.element.tag : GUMBO_TAG_LAST;
}

static const char *attribute(const GumboNode *node, const char *key)
{
    const GumboAttribute *a = gumbo_get_attribute(&node->v.element.attributes, key);
    return a ? a->value : NULL;
}

/* Validate a deliberately small declaration language, never a CSS cascade.
 * Only explicit inline emphasis becomes a native text attribute. */
static gboolean declarations(char *css, guint *style)
{
    static const struct { const char *property; const char *values[8]; } allowed[] = {
        { "text-align", { "left", "right", "center", "start", "end", "justify" } },
        { "vertical-align", { "top", "bottom", "middle", "baseline" } },
        { "white-space", { "normal", "pre", "pre-wrap", "nowrap", "pre-line", "break-spaces" } },
        { "overflow-x", { "scroll", "auto", "visible" } },
        { "float", { "left", "right", "none" } },
        { "clear", { "both", "left", "right", "none" } }
    };
    g_auto(GStrv) parts = g_strsplit(css, ";", -1);
    for (guint i = 0; parts[i]; i++) {
        char *key = g_strstrip(parts[i]);
        if (!*key)
            continue;
        char *value = strchr(key, ':');
        if (!value)
            return FALSE;
        *value++ = 0;
        g_strstrip(value);
        g_strchomp(key);
        if (g_str_equal(key, "font-weight") && g_str_equal(value, "bold")) {
            *style |= IOC_BOLD;
        } else if (g_str_equal(key, "font-style") && g_str_equal(value, "italic")) {
            *style |= IOC_ITALIC;
        } else if (g_str_equal(key, "margin-bottom")) {
            gsize digits = strspn(value, "0123456789");
            if (!digits || digits > 3 || !g_str_equal(value + digits, "px"))
                return FALSE;
        } else if (g_str_equal(key, "font-family")) {
            if (!*value || value[strspn(value, "abcdefghijklmnopqrstuvwxyz0123456789, -_'\"")])
                return FALSE;
        } else {
            guint j = 0;
            while (j < G_N_ELEMENTS(allowed) && !g_str_equal(key, allowed[j].property))
                j++;
            if (j == G_N_ELEMENTS(allowed) || !g_strv_contains(allowed[j].values, value))
                return FALSE;
        }
    }
    return TRUE;
}

static gboolean style_ok(Preview *p, const GumboNode *node, const char *source, gboolean sheet)
{
    gsize len = strlen(source);
    if (len > MAX_STYLES - p->css)
        return FALSE;
    p->css += len;
    g_autofree char *css = g_ascii_strdown(source, len);
    guint style = 0;
    if (!sheet) {
        if (!declarations(css, &style))
            return FALSE;
        if (style)
            g_hash_table_insert(p->styles, (gpointer)node, GUINT_TO_POINTER(style));
        return TRUE;
    }
    for (char *s = g_strstrip(css); *s;) {
        /* Selectors are inert. No escapes, comments, functions or at-rules. */
        gsize n = strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789._-:>,#* \t\n");
        if (!n || s[n] != '{')
            return FALSE;
        char *body = s + n + 1;
        s = strchr(body, '}');
        if (!s)
            return FALSE;
        *s++ = 0;
        if (!declarations(body, &style))
            return FALSE;
    }
    return TRUE;
}

static gboolean attributes(Preview *p, const GumboNode *node)
{
    const GumboVector *attrs = &node->v.element.attributes;
    if (attrs->length > 12 || (p->attributes += attrs->length) > 1024)
        return FALSE;
    GumboTag t = tag(node);
    for (guint i = 0; i < attrs->length; i++) {
        const GumboAttribute *a = attrs->data[i];
        const char *name = a->name;
        if (a->attr_namespace != GUMBO_ATTR_NAMESPACE_NONE || !literal(a->value, strlen(a->value)))
            return FALSE;
        if (g_str_equal(name, "style")) {
            if (!style_ok(p, node, a->value, FALSE))
                return FALSE;
        } else if (g_str_equal(name, "class") || g_str_equal(name, "id") || g_str_equal(name, "title") ||
                   g_str_equal(name, "lang") || g_str_equal(name, "align") || g_str_equal(name, "halign") ||
                   g_str_equal(name, "valign") || (t == GUMBO_TAG_STYLE && g_str_equal(name, "scoped")) ||
                   (t == GUMBO_TAG_TABLE && (g_str_equal(name, "border") || g_str_equal(name, "cellpadding") ||
                                             g_str_equal(name, "cellspacing"))) ||
                   ((t == GUMBO_TAG_TH || t == GUMBO_TAG_TD) &&
                    (g_str_equal(name, "rowspan") || g_str_equal(name, "colspan"))) ||
                   (t == GUMBO_TAG_TH && g_str_equal(name, "scope"))) {
            continue;
        } else {
            return FALSE;
        }
    }
    return TRUE;
}

/* Gumbo can move stray text in front of a table without reporting an error.
 * Even recovered text must occur in source order. Limit optional tags to
 * those our structural reader understands. */
static gboolean validate(Preview *p, const GumboNode *node, guint depth)
{
    if (++p->nodes > 2048 || depth > 24)
        return FALSE;
    if (node->type == GUMBO_NODE_TEXT || node->type == GUMBO_NODE_WHITESPACE) {
        const GumboText *text = &node->v.text;
        if (text->start_pos.offset < p->offset || !literal(text->text, strlen(text->text)))
            return FALSE;
        p->offset = text->start_pos.offset;
        return TRUE;
    }
    if (node->type != GUMBO_NODE_ELEMENT || node->v.element.tag_namespace != GUMBO_NAMESPACE_HTML)
        return FALSE;
    const GumboElement *e = &node->v.element;
    if (depth) {
        guint allowed = 0;
        switch (e->tag) {
        case GUMBO_TAG_TBODY:
            allowed = GUMBO_INSERTION_BY_PARSER | GUMBO_INSERTION_IMPLIED;
            G_GNUC_FALLTHROUGH;
        case GUMBO_TAG_THEAD: case GUMBO_TAG_TR: case GUMBO_TAG_TH: case GUMBO_TAG_TD:
        case GUMBO_TAG_BR: case GUMBO_TAG_P: case GUMBO_TAG_LI:
            allowed |= GUMBO_INSERTION_IMPLICIT_END_TAG;
            break;
        default:
            if (!e->original_end_tag.length)
                return FALSE;
        }
        if ((node->parse_flags & ~allowed) || !attributes(p, node))
            return FALSE;
        if (e->original_tag.length) {
            if (e->start_pos.offset < p->offset)
                return FALSE;
            p->offset = e->start_pos.offset;
        }
    }
    for (guint i = 0; i < e->children.length; i++)
        if (!validate(p, e->children.data[i], depth + 1))
            return FALSE;
    return TRUE;
}

static guint emphasis(Preview *p, const GumboNode *node)
{
    return GPOINTER_TO_UINT(g_hash_table_lookup(p->styles, node));
}

static int inline_style(GumboTag t)
{
    switch (t) {
    case GUMBO_TAG_SPAN: case GUMBO_TAG_BR: case GUMBO_TAG_LAST: return 0;
    case GUMBO_TAG_B: case GUMBO_TAG_STRONG: return IOC_BOLD;
    case GUMBO_TAG_I: case GUMBO_TAG_EM: case GUMBO_TAG_VAR: return IOC_ITALIC;
    case GUMBO_TAG_CODE: case GUMBO_TAG_SAMP: case GUMBO_TAG_KBD: case GUMBO_TAG_TT: return IOC_MONO;
    case GUMBO_TAG_SMALL: return IOC_SMALL;
    case GUMBO_TAG_SUP: return IOC_SUP;
    case GUMBO_TAG_SUB: return IOC_SUB;
    case GUMBO_TAG_DEL: case GUMBO_TAG_S: return IOC_STRIKE;
    case GUMBO_TAG_U: return IOC_UNDERLINE;
    default: return -1;
    }
}

static gboolean inlines(Preview *p, IocHtmlBlock *block, GString *s, const GumboNode *node, guint style)
{
    GumboTag t = tag(node);
    if (t != GUMBO_TAG_LAST && t != GUMBO_TAG_BR) {
        int flags = inline_style(t);
        if (flags < 0 || ((flags & (IOC_SUB | IOC_SUP)) && (style & (IOC_SUB | IOC_SUP))))
            return FALSE;
        const GumboVector *children = &node->v.element.children;
        style |= flags | emphasis(p, node);
        for (guint i = 0; i < children->length; i++)
            if (!inlines(p, block, s, children->data[i], style))
                return FALSE;
        return TRUE;
    }
    guint start = s->len;
    g_string_append(s, t == GUMBO_TAG_BR ? "\n" : node->v.text.text);
    if (style && s->len > start) {
        if (!block->runs)
            block->runs = g_array_new(FALSE, FALSE, sizeof(IocHtmlRun));
        IocHtmlRun run = { start, s->len, style };
        g_array_append_val(block->runs, run);
    }
    return TRUE;
}

static gboolean content(Preview *p, IocHtmlBlock *block, const GumboVector *nodes, guint start, guint end, guint style)
{
    g_autoptr(GString) s = g_string_new(NULL);
    for (guint i = start; i < end; i++)
        if (!inlines(p, block, s, nodes->data[i], style))
            return FALSE;
    if (block->kind == IOC_CELL || block->kind == IOC_CAPTION) {
        if (s->len > IOC_HTML_FIELD_LIMIT)
            return FALSE;
    } else if (++p->paragraphs > 128 || s->len > 8192) {
        return FALSE;
    }
    if (block->kind == IOC_PROSE && !block->runs && s->len > 4 && s->len <= 4096 &&
        ((g_str_has_prefix(s->str, "$$") && g_str_has_suffix(s->str, "$$") && !memchr(s->str + 2, '$', s->len - 4)) ||
         (g_str_has_prefix(s->str, "\\[") && g_str_has_suffix(s->str, "\\]") && strstr(s->str, "\\]") == s->str + s->len - 2))) {
        if (++p->formulas > 16)
            return FALSE;
        block->kind = IOC_FORMULA;
    }
    block->text = g_string_free(g_steal_pointer(&s), FALSE);
    return TRUE;
}

static gboolean field(Preview *p, IocHtmlBlock *block, const GumboNode *node, guint style)
{
    const GumboVector *children = &node->v.element.children;
    return content(p, block, children, 0, children->length, style | emphasis(p, node));
}

static guint span(const GumboNode *node, const char *name, guint limit)
{
    const char *s = attribute(node, name);
    if (!s)
        return 1;
    guint value = 0;
    for (; *s; s++) {
        if (!g_ascii_isdigit(*s) || (value = 10 * value + (*s - '0')) > limit)
            return 0;
    }
    return value;
}

/* For each column track the first row not covered by a previous span.
 * Never infer a missing cell or allow a span across row groups. */
static gboolean group(Preview *p, IocHtmlBlock *grid, const GumboNode *section, guint style)
{
    guint until[MAX_COLUMNS] = { 0 };
    const GumboVector *rows = &section->v.element.children;
    gboolean head = tag(section) == GUMBO_TAG_THEAD;
    for (guint i = 0; i < rows->length; i++) {
        const GumboNode *tr = rows->data[i];
        if (tr->type == GUMBO_NODE_WHITESPACE)
            continue;
        guint r = grid->height, c = 0;
        if (tag(tr) != GUMBO_TAG_TR || r == MAX_ROWS)
            return FALSE;
        IocHtmlBlock *leading = NULL;
        gboolean all_th = TRUE;
        const GumboVector *cells = &tr->v.element.children;
        for (guint j = 0; j < cells->length; j++) {
            const GumboNode *node = cells->data[j];
            if (node->type == GUMBO_NODE_WHITESPACE)
                continue;
            if (tag(node) != GUMBO_TAG_TD && tag(node) != GUMBO_TAG_TH)
                return FALSE;
            while (c < MAX_COLUMNS && until[c] > r)
                c++;
            if (c == MAX_COLUMNS)
                return FALSE;
            IocHtmlBlock *cell = add_block(p, IOC_CELL);
            cell->row = r;
            cell->column = c;
            cell->width = span(node, "colspan", MAX_COLUMNS - c);
            cell->height = span(node, "rowspan", MAX_ROWS - r);
            if (!cell->width || !cell->height || (p->cells += cell->width * cell->height) > MAX_CELLS)
                return FALSE;
            for (guint k = 0; k < cell->width; k++, c++) {
                if (until[c] > r)
                    return FALSE;
                until[c] = r + cell->height;
            }
            cell->th = tag(node) == GUMBO_TAG_TH;
            const char *scope = attribute(node, "scope");
            cell->row_heading = scope && !g_ascii_strcasecmp(scope, "row");
            if ((scope && !cell->row_heading && g_ascii_strcasecmp(scope, "col")) || (head && cell->row_heading))
                return FALSE;
            all_th &= cell->th && !cell->row_heading;
            if (cell->column == 0 && cell->th && !scope)
                leading = cell;
            if (!field(p, cell, node, style | emphasis(p, tr)))
                return FALSE;
        }
        while (c < MAX_COLUMNS && until[c] > r)
            c++;
        if (!c || (r && c != grid->width))
            return FALSE;
        grid->width = c;
        grid->height++;
        if (head || (!r && all_th))
            grid->headings++;
        else if (leading)
            leading->row_heading = TRUE;
    }
    for (guint c = 0; c < grid->width; c++)
        if (until[c] > grid->height)
            return FALSE;
    return TRUE;
}

static gboolean table(Preview *p, const GumboNode *node, guint style)
{
    IocHtmlBlock *grid = NULL;
    gboolean caption = FALSE;
    const GumboVector *children = &node->v.element.children;
    for (guint i = 0; i < children->length; i++) {
        const GumboNode *child = children->data[i];
        if (child->type == GUMBO_NODE_WHITESPACE)
            continue;
        if (tag(child) == GUMBO_TAG_CAPTION && !grid && !caption) {
            if (!field(p, add_block(p, IOC_CAPTION), child, style))
                return FALSE;
            caption = TRUE;
            continue;
        }
        if (tag(child) != GUMBO_TAG_TBODY && (grid || tag(child) != GUMBO_TAG_THEAD))
            return FALSE;
        if (!grid)
            grid = add_block(p, IOC_GRID);
        if (!group(p, grid, child, style | emphasis(p, child)))
            return FALSE;
    }
    return grid && grid->height;
}

static gboolean flow(Preview *p, const GumboNode *parent, guint style)
{
    const GumboVector *children = &parent->v.element.children;
    for (guint i = 0; i < children->length; i++) {
        const GumboNode *node = children->data[i];
        if (node->type == GUMBO_NODE_WHITESPACE)
            continue;
        GumboTag t = tag(node);
        guint inherited = style | emphasis(p, node);
        if (t == GUMBO_TAG_DIV || t == GUMBO_TAG_SECTION || t == GUMBO_TAG_ARTICLE) {
            if (!flow(p, node, inherited))
                return FALSE;
        } else if (t == GUMBO_TAG_STYLE) {
            const GumboVector *rules = &node->v.element.children;
            for (guint j = 0; j < rules->length; j++) {
                const GumboNode *text = rules->data[j];
                if (tag(text) != GUMBO_TAG_LAST || !style_ok(p, node, text->v.text.text, TRUE))
                    return FALSE;
            }
        } else if (t == GUMBO_TAG_TABLE) {
            if (!table(p, node, inherited))
                return FALSE;
        } else if (t == GUMBO_TAG_UL || t == GUMBO_TAG_OL) {
            const GumboVector *items = &node->v.element.children;
            guint number = 0;
            for (guint j = 0; j < items->length; j++) {
                const GumboNode *item = items->data[j];
                if (item->type == GUMBO_NODE_WHITESPACE)
                    continue;
                IocHtmlBlock *block = add_block(p, IOC_ITEM);
                block->number = t == GUMBO_TAG_OL ? ++number : 0;
                if (tag(item) != GUMBO_TAG_LI || !field(p, block, item, inherited))
                    return FALSE;
            }
        } else if (t == GUMBO_TAG_P || t == GUMBO_TAG_PRE || (t >= GUMBO_TAG_H1 && t <= GUMBO_TAG_H6)) {
            IocHtmlBlock *block = add_block(p, t == GUMBO_TAG_P ? IOC_PROSE : t == GUMBO_TAG_PRE ? IOC_PRE : IOC_HEADING);
            if (block->kind == IOC_HEADING)
                block->number = t - GUMBO_TAG_H1 + 1;
            if (!field(p, block, node, style))
                return FALSE;
        } else if (inline_style(t) >= 0) {
            guint start = i;
            while (i + 1 < children->length && inline_style(tag(children->data[i + 1])) >= 0)
                i++;
            IocHtmlBlock *block = add_block(p, IOC_PROSE);
            if (!content(p, block, children, start, i + 1, style))
                return FALSE;
            /* Bare text beside a table is not a caption or footer. */
            if (t == GUMBO_TAG_LAST && tag(parent) == GUMBO_TAG_HTML && block->kind == IOC_PROSE)
                block->kind = IOC_TEXT;
        } else {
            return FALSE;
        }
    }
    return TRUE;
}

GPtrArray *ioc_html_parse(yyjson_val *value)
{
    if (!value)
        return NULL;
    g_autoptr(GString) input = g_string_new(NULL);
    if (yyjson_is_arr(value)) {
        if (yyjson_arr_size(value) > 1024)
            return NULL;
        size_t i, n;
        yyjson_val *part;
        yyjson_arr_foreach(value, i, n, part)
            if (!append(input, part))
                return NULL;
    } else if (!append(input, value)) {
        return NULL;
    }
    /* Bound potential tags before parsing (including Gumbo's own teardown),
     * not just the depth of the accepted presentation tree. */
    guint tags = 0;
    for (const char *s = input->str; *s; s++)
        if (*s == '<' && ++tags > 1024)
            return NULL;
    if (!tags || g_str_has_prefix(input->str, "\xef\xbb\xbf"))
        return NULL;
    GumboOptions options = kGumboDefaultOptions;
    options.fragment_context = GUMBO_TAG_DIV;
    options.max_errors = 1;
    GumboOutput *dom = gumbo_parse_with_options(&options, input->str, input->len);
    g_autoptr(GPtrArray) blocks = g_ptr_array_new_with_free_func(block_free);
    g_autoptr(GHashTable) styles = g_hash_table_new(g_direct_hash, g_direct_equal);
    Preview p = { .blocks = blocks, .styles = styles };
    gboolean ok = !dom->errors.length && dom->root && validate(&p, dom->root, 0) && flow(&p, dom->root, 0);
    gumbo_destroy_output(&options, dom);
    return ok && blocks->len ? g_steal_pointer(&blocks) : NULL;
}
