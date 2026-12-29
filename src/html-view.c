#include "html-view.h"
#include "image.h"


static void add_attr(PangoAttrList *attrs, IocHtmlRun run, PangoAttribute *attr)
{
    attr->start_index = run.start;
    attr->end_index = run.end;
    pango_attr_list_insert(attrs, attr);
}

void ioc_html_style_label(GtkLabel *label, const GArray *runs, guint limit)
{
    if (!runs || !runs->len) {
        gtk_label_set_attributes(label, NULL);
        return;
    }

    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    for (guint i = 0; i < runs->len; i++) {
        IocHtmlRun run = g_array_index(runs, IocHtmlRun, i);
        run.end = MIN(run.end, limit);
        if (run.start >= run.end)
            continue;
        if (run.style & IOC_BOLD)
            add_attr(attrs, run, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        if (run.style & IOC_ITALIC)
            add_attr(attrs, run, pango_attr_style_new(PANGO_STYLE_ITALIC));
        if (run.style & IOC_MONO)
            add_attr(attrs, run, pango_attr_family_new("monospace"));
        if (run.style & IOC_SMALL)
            add_attr(attrs, run, pango_attr_scale_new(PANGO_SCALE_SMALL));
        if (run.style & (IOC_SUP | IOC_SUB)) {
            gboolean sup = run.style & IOC_SUP;
            add_attr(attrs, run, pango_attr_baseline_shift_new(sup ? PANGO_BASELINE_SHIFT_SUPERSCRIPT : PANGO_BASELINE_SHIFT_SUBSCRIPT));
            add_attr(attrs, run, pango_attr_font_scale_new(sup ? PANGO_FONT_SCALE_SUPERSCRIPT : PANGO_FONT_SCALE_SUBSCRIPT));
        }
        if (run.style & IOC_STRIKE)
            add_attr(attrs, run, pango_attr_strikethrough_new(TRUE));
        if (run.style & IOC_UNDERLINE)
            add_attr(attrs, run, pango_attr_underline_new(PANGO_UNDERLINE_SINGLE));
    }
    gtk_label_set_attributes(label, attrs);
}

static GtkWidget *horizontal(GtkWidget *child)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child);
    return scroll;
}

static GtkWidget *label_new(const IocHtmlBlock *block)
{
    GtkWidget *label = gtk_label_new(block->text);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_wrap(GTK_LABEL(label), block->kind != IOC_PRE && block->kind != IOC_CELL);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    ioc_html_style_label(GTK_LABEL(label), block->runs, G_MAXUINT);
    return label;
}

static GtkWidget *table_new(const GPtrArray *blocks, guint *index)
{
    const IocHtmlBlock *table = blocks->pdata[*index];
    const IocHtmlBlock *prev = *index ? blocks->pdata[*index - 1] : NULL;
    GtkWidget *grid = gtk_grid_new();
    g_object_set(grid, "accessible-role", GTK_ACCESSIBLE_ROLE_TABLE, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(grid), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   prev && prev->kind == IOC_CAPTION ? prev->text : "Table", -1);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(grid), GTK_ACCESSIBLE_RELATION_ROW_COUNT, (int)table->height,
                                   GTK_ACCESSIBLE_RELATION_COL_COUNT, (int)table->width, -1);
    while (*index + 1 < blocks->len) {
        const IocHtmlBlock *cell = blocks->pdata[*index + 1];
        if (cell->kind != IOC_CELL)
            break;
        (*index)++;
        GtkWidget *label = label_new(cell);
        gboolean heading = cell->th || cell->row < table->headings;
        gtk_widget_add_css_class(label, "markdown-table-cell");
        if (heading)
            gtk_widget_add_css_class(label, "heading");
        g_object_set(label, "accessible-role", cell->row_heading ? GTK_ACCESSIBLE_ROLE_ROW_HEADER :
                     heading ? GTK_ACCESSIBLE_ROLE_COLUMN_HEADER : GTK_ACCESSIBLE_ROLE_CELL, NULL);
        gtk_accessible_update_relation(GTK_ACCESSIBLE(label), GTK_ACCESSIBLE_RELATION_ROW_INDEX, (int)cell->row + 1,
                                       GTK_ACCESSIBLE_RELATION_COL_INDEX, (int)cell->column + 1,
                                       GTK_ACCESSIBLE_RELATION_ROW_SPAN, (int)cell->height,
                                       GTK_ACCESSIBLE_RELATION_COL_SPAN, (int)cell->width, -1);
        gtk_grid_attach(GTK_GRID(grid), label, cell->column, cell->row, cell->width, cell->height);
    }
    return horizontal(grid);
}

static GtkWidget *block_new(const IocHtmlBlock *block)
{
    if (block->kind == IOC_FORMULA)
        return ioc_display_math(block->text);
    GtkWidget *label = label_new(block);
    if (block->kind == IOC_PRE) {
        gtk_widget_add_css_class(label, "markdown-code");
        return horizontal(label);
    }
    if (block->kind == IOC_ITEM) {
        g_autofree char *number = block->number ? g_strdup_printf("%u.", block->number) : NULL;
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget *marker = gtk_label_new(number ? number : "•");
        g_object_set(row, "accessible-role", GTK_ACCESSIBLE_ROLE_LIST_ITEM, NULL);
        gtk_widget_set_valign(marker, GTK_ALIGN_START);
        gtk_widget_set_hexpand(label, TRUE);
        gtk_box_append(GTK_BOX(row), marker);
        gtk_box_append(GTK_BOX(row), label);
        return row;
    }
    if (block->kind == IOC_HEADING) {
        static const char *const styles[] = { "title-1", "title-2", "title-3", "title-4", "heading", "heading" };
        gtk_widget_add_css_class(label, styles[block->number - 1]);
        g_object_set(label, "accessible-role", GTK_ACCESSIBLE_ROLE_HEADING, NULL);
        gtk_accessible_update_property(GTK_ACCESSIBLE(label), GTK_ACCESSIBLE_PROPERTY_LEVEL, (int)block->number, -1);
    } else if (block->kind == IOC_CAPTION) {
        gtk_widget_add_css_class(label, "caption-heading");
        g_object_set(label, "accessible-role", GTK_ACCESSIBLE_ROLE_CAPTION, NULL);
    }
    return label;
}

GtkWidget *ioc_html_view_new(const GPtrArray *blocks)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(scroll, "frame");
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_accessible_update_property(GTK_ACCESSIBLE(scroll), GTK_ACCESSIBLE_PROPERTY_LABEL, "HTML Preview", -1);
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(body, "markdown-preview");
    for (guint i = 0; i < blocks->len; i++) {
        const IocHtmlBlock *block = blocks->pdata[i];
        gtk_box_append(GTK_BOX(body), block->kind == IOC_GRID ? table_new(blocks, &i) : block_new(block));
    }
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), body);
    return scroll;
}
