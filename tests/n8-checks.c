/* Offline accessibility, input and layout checks for the private N8 desktop. */
#include "n8-ui.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <yyjson.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_doc, yyjson_doc_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_mut_doc, yyjson_mut_doc_free)

#define COUNT "1234567890123456789"
#define EXECUTION "Execution " COUNT ", 2 outputs"
#define FIRST "Markdown cell 1 of 6, preview"
#define SECOND "Code cell 2 of 6"
#define RAW "Raw cell 3 of 6"
#define FOURTH "Markdown cell 4 of 6, preview"
#define FIND "Find in notebook"

enum Sample { NORMAL, LONG_KERNEL, LOCKED_RAW, READING, CELL_ACTIONS };

static void notebook(const char *name, const char *theme, enum Sample variant)
{
    const char *alpha = "{\"id\":\"n8-0\",\"cell_type\":\"markdown\",\"source\":\"# Alpha\",\"metadata\":{}}";
    const char *answer = "{\"id\":\"n8-4\",\"cell_type\":\"code\",\"source\":\"needle = 7\",\"metadata\":{},\"execution_count\":7,"
                         "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"answer\\n\"}]}";
    const char *metadata = variant == LONG_KERNEL ?
        "{\"kernelspec\":{\"name\":\"a-long-saved-kernel-identifier\",\"display_name\":\"Long kernel\"}}" : "{}";
    g_autofree char *cells = variant == READING ? g_strconcat(alpha, ",", answer, NULL) : g_strdup_printf(
        "%s,{\"id\":\"n8-1\",\"cell_type\":\"code\",\"source\":\"sample = 42\",\"metadata\":{},\"execution_count\":" COUNT ","
        "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"first result\\n\"},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"second result\\n\"}]},"
        "{\"id\":\"n8-2\",\"cell_type\":\"raw\",\"source\":\"raw text\",\"metadata\":%s},"
        "{\"id\":\"n8-3\",\"cell_type\":\"markdown\",\"source\":\"%s\",\"metadata\":{}},%s,"
        "{\"id\":\"n8-5\",\"cell_type\":\"code\",\"source\":\"locked\",\"execution_count\":null,\"outputs\":[],"
        "\"metadata\":{\"editable\":false,\"jupyter\":{\"source_hidden\":true}}}",
        alpha, variant == LOCKED_RAW ? "{\"deletable\":false}" : "{}",
        variant == CELL_ACTIONS ? "Paragraph\\n\\nSee [Documentation](https://example.invalid/) here." : "# Bravo", answer);
    g_autofree char *json = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":%s,\"cells\":[%s]}", metadata, cells);
    open_book(name, json, theme);
}


static void check_execution(Node *card)
{
    g_autofree char *description = atspi_accessible_get_description(card, NULL);
    CHECK(description && strstr(description, EXECUTION));
}

static void check_text(Node *node, const char *expected, gboolean selection)
{
    AtspiText *text = atspi_accessible_get_text_iface(node);
    CHECK(text);
    g_autofree AtspiRange *span = NULL;
    if (selection) {
        CHECK(atspi_text_get_n_selections(text, NULL) == 1);
        span = atspi_text_get_selection(text, 0, NULL);
        CHECK(span);
    }
    g_autofree char *actual = atspi_text_get_text(text, span ? span->start_offset : 0, span ? span->end_offset : -1, NULL);
    g_object_unref(text);
    if (g_strcmp0(actual, expected))
        fail("expected %s '%s', got '%s'", selection ? "selection" : "text", expected, actual);
}

static void toolbar(Node *bar)
{
    Rect area = bounds(bar);
    g_autoptr(GPtrArray) nodes = tree(bar);
    const char *required[] = { "Insert Code Cell Below", "Insert Cell Below", "Cell Actions", "Interrupt Kernel" };
    for (guint i = 0; i < G_N_ELEMENTS(required); i++)
        if (!find(nodes, required[i], "button"))
            fail("missing toolbar button '%s'", required[i]);

    gboolean run = FALSE;
    g_autoptr(GArray) buttons = g_array_new(FALSE, FALSE, sizeof(Rect));
    for (guint i = 0; i < nodes->len; i++) {
        Node *node = g_ptr_array_index(nodes, i);
        if (!role_is(node, "button"))
            continue;
        g_autofree char *name = name_of(node);
        run |= g_str_has_prefix(name, "Run Options");
        Rect a = bounds(node);
        if (!*name || !fits(a, area))
            fail("unnamed or clipped toolbar button '%s'", name);
        for (guint j = 0; j < buttons->len; j++) {
            Rect b = g_array_index(buttons, Rect, j);
            if (!(a.x + a.width <= b.x || b.x + b.width <= a.x || a.y + a.height <= b.y || b.y + b.height <= a.y))
                fail("overlapping toolbar button '%s'", name);
        }
        g_array_append_val(buttons, a);
    }
    CHECK(run);
}

static void menus(void)
{
    notebook("menus", "large", NORMAL);
    resize(640, 600);
    focused(FIRST, "grouping", "Enter");
    press("F6", "Insert Code Cell Below", "button", NULL);
    press("Tab", "Insert Cell Below", "toggle button", NULL);
    press("space", "Insert Code Cell Below", "menu item", NULL);
    expect("Insert Markdown Cell Below", "menu item");
    shot("insert");
    press("Escape", "Insert Cell Below", NULL, NULL);
    press("Tab", "Edit", NULL, "Markdown");
    g_autofree char *run = name_of(press("Tab", NULL, "toggle button", NULL));
    CHECK(g_str_has_prefix(run, "Run Options"));
    press("space", "Preview and Advance", "menu item", NULL);
    expect("Run All Code Cells", "menu item");
    expect("Run Section", "menu item");
    shot("run");
    press("Escape", run, NULL, NULL);
    press("Tab", "Cell Actions", NULL, NULL);
    press("space", "Navigate and Select", "menu item", NULL);
    shot("cells");
    key("Right");
    expect("Next Cell", "menu item");
    expect("Extend Selection Down", "menu item");
    shot("navigate");
    press("Left", "Navigate and Select", NULL, NULL);
    press("Escape", "Cell Actions", NULL, NULL);
    press("Tab", "Select Kernel", NULL, "Kernel Controls");
    press("space", NULL, "menu item", NULL);
    expect("Restart", "menu item");
    expect("Allow Input Prompts", "menu item");
    expect("Kernel History…", "menu item");
    shot("kernel");
    press("Escape", "Select Kernel", NULL, NULL);
    press("Escape", FIRST, NULL, NULL);
    press("F10", "New Notebook", "menu item", NULL);
    expect("Notebook Outline…", "menu item");
    expect("Navigate", "menu item");
    expect("Export Report…", "menu item");
    expect("Find in Notebook…", "menu item");
    expect("Keyboard Shortcuts", "menu item");
    shot("main");
    press("Escape", "Main Menu (F10)", NULL, NULL);
    press("F6", FIRST, NULL, NULL);
    key("Ctrl+Shift+slash");
    expect("Keyboard Shortcuts", NULL);
    expect("Toggle Reading Mode", NULL);
    shot("shortcuts");
    type_word("undo");
    expect("Undo Cell Operation", NULL);
    shot("shortcuts-search");
    key("Escape");
    press("Escape", FIRST, NULL, NULL);
    close_book();
}

static void navigation(void)
{
    notebook("navigation", "large", LONG_KERNEL);
    resize(640, 600);
    focused(FIRST, NULL, "Enter");
    Node *editor = press("Return", "Markdown cell 1 of 6", "text", NULL);
    CHECK(state(editor, ATSPI_STATE_EDITABLE));
    shot("markdown-edit");
    press("Ctrl+Return", FIRST, NULL, NULL);
    shot("markdown-preview");
    Node *code = press("Shift+Return", SECOND, "text", EXECUTION);
    Node *card = expect(SECOND, "grouping");
    check_execution(card);
    g_autoptr(GPtrArray) nodes = tree(card);
    Node *marker = find(nodes, "↳", "label");
    CHECK(marker);
    g_autofree char *description = atspi_accessible_get_description(marker, NULL);
    CHECK(!g_strcmp0(description, "2 outputs"));
    Rect count = bounds(find(nodes, "[" COUNT "]", NULL));
    Node *run = find(nodes, "Run Cell", "button");
    CHECK(run && state(run, ATSPI_STATE_SHOWING));
    Rect button = bounds(run), source = bounds(code), area = bounds(card);
    CHECK(fits(button, area));
    CHECK(button.x + button.width <= source.x && source.y <= button.y && button.y + button.height <= source.y + source.height);
    CHECK(area.x <= count.x && count.x + count.width <= source.x + source.width && count.y + count.height <= source.y);
    toolbar(expect("Notebook", "tool bar"));
    shot("long-count");
    press("Alt+Shift+Down", RAW, NULL, NULL);
    expect("Cells 2–3 of 6", "label");
    press("Alt+Shift+Down", FOURTH, NULL, NULL);
    expect("Cells 2–4 of 6", "label");
    shot("selection");
    resize(486, 600);
    focused(FOURTH, NULL, NULL);
    toolbar(expect("Notebook", "tool bar"));
    expect("Cells 2–4 of 6", "label");
    expect("a-long-saved-kernel-identifier", "toggle button");
    shot("compact-selection");
    press("Return", "Markdown cell 4 of 6", "text", NULL);
    resize(486, 600);
    toolbar(expect("Notebook", "tool bar"));
    shot("compact-edit");
    press("Ctrl+Return", FOURTH, NULL, NULL);
    press("F6", "Insert Code Cell Below", NULL, NULL);
    resize(640, 600);
    focused("Insert Code Cell Below", "button", NULL);
    press("F6", FOURTH, NULL, NULL);
    expect("Cells 2–4 of 6", "label");
    press("Alt+Shift+Up", RAW, NULL, NULL);
    expect("Cells 2–3 of 6", "label");
    press("Escape", RAW, NULL, NULL);
    expect("Cell 3 of 6", "label");
    press("Alt+Up", SECOND, "text", EXECUTION);
    press("Ctrl+g", "Cell number", NULL, NULL);
    key("4");
    press("Return", FOURTH, NULL, NULL);
    press("Alt+Left", SECOND, "text", EXECUTION);
    press("Ctrl+g", "Cell number", NULL, NULL);
    key("4");
    press("Alt+a", FOURTH, NULL, NULL);
    expect("2 of 6 selected", "label");
    press("F6", "Insert Code Cell Below", NULL, NULL);
    key("Ctrl+F10");
    expect("Copy Cells", "menu item");
    expect("Duplicate 2 Cells", "menu item");
    expect("Delete 2 Cells…", "menu item");
    press("Escape", FOURTH, NULL, NULL);
    expect("2 of 6 selected", "label");
    press("Return", "Markdown cell 4 of 6", "text", NULL);
    press("Ctrl+Shift+Return", "Markdown cell 4 of 6", "text", NULL);
    press("Ctrl+Return", FOURTH, NULL, NULL);
    expect("2 of 6 selected", "label");
    press("Ctrl+g", "Cell number", NULL, NULL);
    key("5");
    expect("Add Cells 4 to 5", "button");
    press("Alt+t", "Code cell 5 of 6", "text", NULL);
    expect("3 of 6 selected", "label");
    close_book();
}

static void group_margin(const char *cell, gboolean right)
{
    Rect view = bounds(expect(NULL, "scroll pane")), card = bounds(expect(cell, "grouping"));
    int start = right ? card.x + card.width : view.x;
    int end = right ? view.x + view.width : card.x;
    CHECK(start < end);
    pointer_at((start + end) / 2, card.y + card.height / 2, 3, 0);
    expect("Duplicate 3 Cells", "menu item");
    key("Escape");
    wait_gone("Duplicate 3 Cells", "menu item");
    CHECK(state(expect(cell, "text"), ATSPI_STATE_FOCUSED));
    expect("Cells 3–5 of 6", "label");
}

static void quick_actions(void)
{
    notebook("cell-actions", "light", CELL_ACTIONS);
    resize(640, 600);
    Node *source = expect(SECOND, "text");
    Node *raw = expect(RAW, "text");
    Node *preview = expect(FOURTH, "grouping");
    Rect before = bounds(raw);
    pointer(source, 0, 0);
    Node *duplicate = expect("Duplicate Cell", "button");
    expect("Run Cell", "button");
    Rect card = bounds(expect(SECOND, "grouping")), button = bounds(duplicate), after = bounds(raw);
    CHECK(card.y + card.height <= button.y && button.y + button.height <= after.y);
    CHECK(before.x == after.x && before.y == after.y && before.width == after.width && before.height == after.height);
    shot("quick-actions");
    pointer(expect("Paragraph", "label"), 3, 0);
    expect("Preview Markdown", "menu item");
    press("Escape", FOURTH, "grouping", NULL);
    expect("Cell 4 of 6", "label");
    pointer(source, 1, 0);
    pointer(source, 3, 0);
    expect("Paste", "menu item");
    g_autoptr(GPtrArray) editor = tree(NULL);
    CHECK(!find(editor, "Cell Actions", "menu item"));
    key("Escape");
    wait_gone("Paste", "menu item");
    pointer(preview, 1, ControlMask);
    expect("2 of 6 selected", "label");
    pointer(raw, 1, ControlMask);
    expect("Cells 2–4 of 6", "label");
    pointer(raw, 1, ControlMask);
    expect("2 of 6 selected", "label");
    pointer(source, 0, 0);
    shot("disjoint");
    CHECK(!state(expect("Move Up", "button"), ATSPI_STATE_SENSITIVE));
    pointer(expect("Cell Actions (Ctrl+F10)", "button"), 1, 0);
    expect("Copy Cells", "menu item");
    g_autoptr(GPtrArray) menu = tree(NULL);
    CHECK(!find(menu, "Move or Merge", "menu item"));
    shot("cell-menu");
    key("Escape");
    expect("2 of 6 selected", "label");
    pointer(source, 0, 0);
    pointer(expect("Duplicate 2 Cells", "button"), 1, 0);
    expect("Cells 5–6 of 8", "label");
    key("Ctrl+Alt+z");
    expect("2 of 6 selected", "label");
    key("Ctrl+F10");
    expect("Copy Cells", "menu item");
    key("Escape");
    key("Escape");
    pointer(expect("Raw", "label"), 3, 0);
    expect("Duplicate Cell", "menu item");
    key("Escape");
    expect("Cell 3 of 6", "label");
    /* Undo can leave the first heading above the viewport. */
    pointer(expect("Code cell 5 of 6", "text"), 1, ControlMask | ShiftMask);
    expect("Cells 3–5 of 6", "label");
    /* Use the wide margins outside the clamped column, clear of the scrollbar. */
    resize(1280, 700);
    group_margin(RAW, FALSE);
    group_margin("Code cell 5 of 6", TRUE);
    /* GTK exposes the label's link, but not its native popup, over AT-SPI. */
    pointer(expect("See Documentation here.", "label"), 3, 0);
    shot("markdown-link");
    g_autoptr(GPtrArray) link = tree(NULL);
    CHECK(!find(link, "Preview Markdown", "menu item") && !find(link, "Copy Cells", "menu item"));
    key("Escape");
    key("Ctrl+Shift+r");
    expect("Exit Reading Mode", "label");
    pointer(expect("Raw", "label"), 0, 0);
    g_autoptr(GPtrArray) reading = tree(NULL);
    CHECK(!find(reading, "Duplicate Cell", "button"));
    CHECK(!find(reading, "Duplicate 3 Cells", "button"));
    close_book();
}

static void quick_delete(void)
{
    notebook("cell-delete", "light", LOCKED_RAW);
    resize(640, 600);
    Node *source = expect(SECOND, "text");
    Node *locked = expect(RAW, "text");
    pointer(locked, 0, 0);
    CHECK(!state(expect("Delete Cell", "button"), ATSPI_STATE_SENSITIVE));
    pointer(locked, 1, ControlMask);
    pointer(expect(FIRST, "grouping"), 0, 0);
    CHECK(!state(expect("Delete 2 Cells", "button"), ATSPI_STATE_SENSITIVE));
    pointer(source, 0, 0);
    Node *trash = expect("Delete Cell", "button");
    CHECK(state(trash, ATSPI_STATE_SENSITIVE));
    pointer(trash, 1, 0);
    expect("Delete Cell?", NULL);
    key("Escape");
    expect("Cell 2 of 6", "label");
    pointer(expect(FOURTH, "grouping"), 1, ControlMask);
    expect("2 of 6 selected", "label");
    pointer(source, 0, 0);
    trash = expect("Delete 2 Cells", "button");
    Rect more = bounds(expect("Cell Actions (Ctrl+F10)", "button"));
    CHECK(more.x + more.width < bounds(trash).x);
    CHECK(fits(bounds(trash), bounds(expect(NULL, "scroll pane"))));
    pointer(trash, 0, 0);
    shot("delete-hover");
    pointer(trash, 1, 0);
    expect("Delete 2 Cells?", NULL);
    key("Alt+d");
    expect("Raw cell 2 of 4", "text");
    expect("Code cell 3 of 4", "text");
    key("Ctrl+Alt+z");
    expect("2 of 6 selected", "label");
    expect(RAW, "text");
    Node *restored = expect(SECOND, "grouping");
    check_execution(restored);
    g_autoptr(GPtrArray) nodes = tree(restored);
    CHECK(find(nodes, "first result\n[stderr] second result\n", "label"));
    close_book();
}

static void search(void)
{
    notebook("outline", "light", NORMAL);
    press("Ctrl+Shift+o", "Find a heading", "entry", "Enter");
    expect("Fold Section", "button");
    shot("outline");
    type_word("bravo");
    expect("Cell 4", "label");
    press("Return", FOURTH, NULL, NULL);
    expect("Cell 4 of 6", "label");
    press("Ctrl+Shift+o", NULL, "entry", NULL);
    press("Escape", "Notebook Outline", NULL, NULL);
    press("Escape", FOURTH, NULL, NULL);
    close_book();

    notebook("find", "light", NORMAL);
    expect_action("find");
    press("Ctrl+Shift+o", NULL, "entry", NULL);
    key("Tab");
    key("Tab");
    press("Tab", "Fold Section", NULL, NULL);
    press("space", FIRST, NULL, NULL);
    press("Alt+Down", FOURTH, NULL, NULL);
    press("Alt+Up", FIRST, NULL, NULL);
    press("Ctrl+f", FIND, "text", NULL);
    type_word("sample");
    expect("1 match", "label");
    press("Return", FIND, NULL, NULL);
    expect("1 / 1", "label");
    expect("Cell 2 of 6", "label");
    shot("find");
    check_text(press("Escape", SECOND, "text", NULL), "sample", TRUE);
    press("Alt+Down", RAW, NULL, NULL);
    press("Alt+Down", FOURTH, NULL, NULL);
    press("Alt+Down", "Code cell 5 of 6", "text", "Execution 7, 1 output");
    press("Alt+Down", "Show Source", "button", NULL);
    expect("Cell 6 of 6", "label");
    shot("hidden");
    Node *locked = press("space", "Code cell 6 of 6, read-only", "text", "No execution count, 0 outputs");
    CHECK(!state(locked, ATSPI_STATE_EDITABLE));
    close_book();
}

static void result(yyjson_doc *producers)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_doc_mut_copy(producers, NULL);
    yyjson_mut_val *cells = yyjson_mut_doc_ptr_get(doc, "/cells");
    yyjson_mut_val *formula = yyjson_mut_arr_remove(cells, 3);
    CHECK(formula && yyjson_mut_arr_clear(cells) && yyjson_mut_arr_append(cells, formula));
    const char *latex = yyjson_mut_get_str(yyjson_mut_ptr_get(formula, "/outputs/0/data/text~1latex"));
    CHECK(latex && *latex);
    g_autofree char *json = yyjson_mut_write(doc, 0, NULL);
    CHECK(json);
    open_book("formula", json, "light");
    focused("Code cell 1 of 1", "text", "Execution 3, 1 output");
    g_autofree char *image = name_of(press("Ctrl+Tab", NULL, "image", latex));
    CHECK(strstr(image, "Shift+F10"));
    press("Shift+F10", "Copy LaTeX", "menu item", NULL);
    expect("Copy Plain Text", "menu item");
    shot("formula-menu");
    press("Escape", NULL, "image", latex);
    close_book();
}

static double linear(unsigned channel)
{
    double c = (channel & 255) / 255.0;
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double luminance(unsigned rgb)
{
    return 0.2126 * linear(rgb >> 16) + 0.7152 * linear(rgb >> 8) + 0.0722 * linear(rgb);
}

static double contrast(XImage *image, Rect viewport, Node *label)
{
    /* Center the scroll pane to account for the client frame, then exclude
     * shadows and dividers. Compare the modal fill with the strongest ink. */
    int inset = (image->width - viewport.width) / 2 - viewport.x;
    Rect r = bounds(label);
    Rect crop = { r.x + inset + 5, r.y + inset + 4, r.width - 10, r.height - 8 };
    CHECK(fits(crop, (Rect){ 0, 0, image->width, image->height }));
    g_autoptr(GHashTable) colors = g_hash_table_new(g_direct_hash, g_direct_equal);
    unsigned fill = 0, most = 0;
    double low = 1.05, high = 0.05;
    for (int y = crop.y; y < crop.y + crop.height; y++) {
        for (int x = crop.x; x < crop.x + crop.width; x++) {
            unsigned rgb = XGetPixel(image, x, y) & 0xffffff;
            gpointer color = GUINT_TO_POINTER(rgb);
            unsigned count = GPOINTER_TO_UINT(g_hash_table_lookup(colors, color)) + 1;
            g_hash_table_insert(colors, color, GUINT_TO_POINTER(count));
            if (count > most || (count == most && rgb > fill)) {
                most = count;
                fill = rgb;
            }
            if (count == 1) {
                double value = luminance(rgb) + 0.05;
                low = MIN(low, value);
                high = MAX(high, value);
            }
        }
    }
    double background = luminance(fill) + 0.05;
    return MAX(high / background, background / low);
}

static void layout(const char *producers, const char *theme)
{
    open_book("m9-producers", producers, theme);
    const int sizes[][2] = { {920, 700}, {1280, 700}, {640, 600} };
    g_autoptr(GRegex) pattern = g_regex_new("^\\w+ cell \\d+ of 38\\z", 0, 0, NULL);
    g_autofree char *name = g_strconcat("m9-producers-", theme, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(sizes); i++) {
        int width = sizes[i][0], height = sizes[i][1];
        if (i)
            resize(width, height);
        g_autoptr(GPtrArray) nodes = tree(NULL);
        Rect viewport = bounds(find(nodes, NULL, "scroll pane"));
        g_autoptr(GPtrArray) cards = g_ptr_array_new();
        guint complete = 0;
        for (guint j = 0; j < nodes->len; j++) {
            Node *node = g_ptr_array_index(nodes, j);
            if (!role_is(node, "grouping"))
                continue;
            g_autofree char *title = name_of(node);
            if (g_regex_match(pattern, title, 0, NULL)) {
                g_ptr_array_add(cards, node);
                if (fits(bounds(node), viewport))
                    complete++;
            }
        }
        if (cards->len < 4)
            fail("expected at least 4 notebook cards in the AT-SPI tree, found %u", cards->len);
        Node *fourth = g_ptr_array_index(cards, 3);
        g_autofree char *title = name_of(fourth);
        CHECK(g_str_equal(title, "Code cell 4 of 38"));
        int usable = bounds(find(nodes, "Code cell 2 of 38", "text")).width - 24; /* GtkTextView side margins */
        XImage *image = capture(name);
        g_autoptr(GPtrArray) second = tree(g_ptr_array_index(cards, 1));
        double count = contrast(image, viewport, find(second, "[1]", "label"));
        double marker = contrast(image, viewport, find(second, "↳", "label"));
        XDestroyImage(image);
        g_print("%s %d×%d: %dpx code, %u whole cells, [1] %.2f:1, ↳ %.2f:1 (strongest ink)\n",
                theme, width, height, usable, complete, count, marker);
        CHECK(count >= 4.5 && marker >= 4.5);
        toolbar(find(nodes, "Notebook", "tool bar"));
        if (g_str_equal(theme, "light") && width >= 920) {
            CHECK(usable >= (width == 920 ? 796 : 1000));
            CHECK(complete >= 4 && fits(bounds(fourth), viewport));
            g_autoptr(GPtrArray) formula = tree(fourth);
            CHECK(fits(bounds(find(formula, NULL, "image")), viewport));
        }
    }
    close_book();
}

static void reading(void)
{
    /* Reading must fold ordinary editable input with an existing output,
     * not just respect metadata-hidden source. */
    notebook("reading", "light", READING);
    expect_action("reading");
    focused("Markdown cell 1 of 2, preview", NULL, NULL);
    CHECK(state(expect("Code cell 2 of 2", "text"), ATSPI_STATE_EDITABLE));
    key("Ctrl+Shift+r");
    Node *leave = expect("Exit Reading Mode", "label");
    g_autoptr(GPtrArray) nodes = tree(NULL);
    Rect frame = bounds(find(nodes, NULL, "frame"));
    CHECK(state(leave, ATSPI_STATE_SHOWING) && fits(bounds(leave), frame));
    Node *preview = focused(NULL, "grouping", NULL);
    g_autofree char *title = name_of(preview);
    CHECK(g_str_has_prefix(title, "Markdown cell 1 of 2") && strstr(title, "preview"));
    CHECK(!state(preview, ATSPI_STATE_EDITABLE));
    Node *card = NULL;
    for (guint i = 0; i < nodes->len && !card; i++) {
        Node *node = g_ptr_array_index(nodes, i);
        if (role_is(node, "grouping")) {
            g_autofree char *name = name_of(node);
            if (g_str_has_prefix(name, "Code cell 2 of 2"))
                card = node;
        }
    }
    CHECK(card);
    g_autoptr(GPtrArray) folded = tree(card);
    Node *output = find(folded, "answer\n", "label");
    Rect viewport = bounds(find(nodes, NULL, "scroll pane"));
    CHECK(output && state(output, ATSPI_STATE_SHOWING) && fits(bounds(output), viewport));
    CHECK(!find(folded, NULL, "text") && !find(folded, "needle = 7", NULL));
    shot("reading");
    press("Return", title, "grouping", NULL);
    Node *current = press("Alt+Down", "Show Source", "button", "Code cell 2 of 2");
    g_autoptr(GPtrArray) children = tree(card);
    CHECK(g_ptr_array_find(children, current, NULL));
    press("Ctrl+f", FIND, "text", NULL);
    type_word("needle");
    press("Return", FIND, NULL, NULL);
    expect("1 / 1", "label");
    shot("reading-find");
    const char *locked = "Code cell 2 of 2, read-only";
    Node *source = press("Escape", locked, "text", NULL);
    CHECK(!state(source, ATSPI_STATE_EDITABLE));
    const char *blocked[] = { "x", "Ctrl+h", "Shift+Return", "Ctrl+Shift+Return", "Ctrl+z", "Ctrl+Shift+d", "Ctrl+Shift+i" };
    for (guint i = 0; i < G_N_ELEMENTS(blocked); i++)
        press(blocked[i], locked, "text", NULL);
    check_text(source, "needle = 7", FALSE);
    press("F6", "Exit Reading Mode", NULL, NULL);
    press("space", "Code cell 2 of 2", "text", NULL);
    wait_gone("Exit Reading Mode", "label");
    CHECK(state(expect("Code cell 2 of 2", "text"), ATSPI_STATE_EDITABLE));
    close_book();
}

static void reading_undo(void)
{
    notebook("undo", "light", NORMAL);
    press("Alt+Down", SECOND, NULL, NULL);
    key("x");
    press("Ctrl+Shift+r", "Show Source", NULL, NULL);
    Node *code = press("space", SECOND ", read-only", NULL, NULL);
    CHECK(!state(code, ATSPI_STATE_EDITABLE));
    key("Ctrl+z");
    key("Ctrl+a");
    key("Tab");
    check_text(code, "xsample = 42", FALSE);
    code = press("Ctrl+Shift+r", SECOND, NULL, NULL);
    key("Ctrl+z");
    check_text(code, "sample = 42", FALSE);
    close_book();
}

int main(int argc, char **argv)
{
    setlocale(LC_CTYPE, "");
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *const *modes = (const char *const *)(argv + 1);
    if (argc < 2)
        fail("expected keys, layout and/or reading");
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "keys") && strcmp(argv[i], "layout") && strcmp(argv[i], "reading"))
            fail("unknown mode: %s", argv[i]);

    desktop_start();
    g_autofree char *json = NULL;
    gsize size;
    CHECK(g_file_get_contents("/tests/m9-producers.ipynb", &json, &size, NULL));
    g_autoptr(yyjson_doc) producers = yyjson_read(json, size, 0);
    CHECK(producers);
    if (g_strv_contains(modes, "keys")) {
        menus();
        navigation();
        quick_actions();
        quick_delete();
        search();
        result(producers);
    }
    if (g_strv_contains(modes, "layout")) {
        const char *themes[] = { "light", "large", "dark", "high-contrast" };
        for (guint i = 0; i < G_N_ELEMENTS(themes); i++)
            layout(json, themes[i]);
    }
    if (g_strv_contains(modes, "reading")) {
        reading();
        reading_undo();
    }
    desktop_stop();
    return 0;
}
