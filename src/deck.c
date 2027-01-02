#include "deck.h"

void ioc_deck_free(IocDeck *deck)
{
    if (!deck)
        return;
    g_free(deck->items);
    g_free(deck->steps);
    g_free(deck->slides);
    g_free(deck->cell_step);
    g_free(deck);
}

static gsize leading_space(const char *text, gsize len)
{
    const char *p = text;
    while (p < text + len && g_unichar_isspace(g_utf8_get_char(p)))
        p = g_utf8_next_char(p);
    return p - text;
}

static gboolean has_source(const IocCell *cell, gboolean code)
{
    const char *kind = ioc_cell_kind(cell);
    if (ioc_cell_source_hidden(cell) || (!code && g_str_equal(kind, "code")) ||
        (g_str_equal(kind, "raw") && !ioc_cell_raw_plain(cell)))
        return FALSE;
    const GString *text = ioc_cell_source(cell);
    return text && leading_space(text->str, text->len) < text->len;
}

static gboolean blank_part(yyjson_val *part, gsize *budget)
{
    gsize len = yyjson_get_len(part);
    if (!yyjson_is_str(part) || len >= *budget)
        return FALSE;
    gsize spaces = leading_space(yyjson_get_str(part), len);
    *budget -= spaces + 1;
    return spaces == len;
}

static gboolean has_outputs(const IocCell *cell, gsize *budget)
{
    yyjson_val *outputs = ioc_cell_outputs(cell);
    if (!outputs || ioc_cell_outputs_hidden(cell))
        return FALSE;
    size_t i, n;
    yyjson_val *output;
    yyjson_arr_foreach(outputs, i, n, output) {
        /* Only a complete stream envelope can be proved blank. */
        if (*budget < 4 || yyjson_obj_size(output) != 3 ||
            !yyjson_equals_str(yyjson_obj_get(output, "output_type"), "stream") ||
            !yyjson_is_str(yyjson_obj_get(output, "name")))
            return TRUE;
        *budget -= 4;  /* Record and three fields, even for an empty array. */
        yyjson_val *text = yyjson_obj_get(output, "text");
        if (yyjson_is_arr(text)) {
            size_t j, m;
            yyjson_val *part;
            yyjson_arr_foreach(text, j, m, part) {
                if (!blank_part(part, budget))
                    return TRUE;
            }
        } else if (!blank_part(text, budget)) {
            return TRUE;
        }
    }
    return FALSE;
}

static void start_step(IocDeck *deck, guint cell, const char *role)
{
    /* A leading fragment is itself the opening state, not a reveal over a blank. */
    if (!deck->n_slides || !g_str_equal(role, "fragment")) {
        guint i = deck->n_slides++;
        deck->slides[i] = (IocDeckSlide){
            .begin = deck->n_items, .end = deck->n_items, .begin_step = deck->n_steps,
            .root = i && g_str_equal(role, "subslide") ? deck->slides[i - 1].root : i
        };
    }
    guint slide = deck->n_slides - 1;
    deck->steps[deck->n_steps++] = (IocDeckStep){ slide, cell, deck->n_items, deck->n_items };
    deck->slides[slide].end_step = deck->n_steps;
}

IocDeck *ioc_deck_new(const IocNotebook *book, const guint *levels, guint depth,
                      gboolean force_headings, IocDeckCode code, GError **error)
{
    guint count = ioc_notebook_count(book);
    g_autofree const char **roles = g_new(const char *, count);
    gboolean marked = FALSE;
    /* Validate the whole snapshot before any visibility or grouping decision. */
    for (guint i = 0; i < count; i++) {
        const IocCell *cell = ioc_notebook_cell(book, i);
        const char *role = ioc_cell_slide_type(cell);
        if (!role) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                        "Cell %u has a malformed or unrecognized slideshow marker.", i + 1);
            return NULL;
        }
        if (!ioc_cell_check_visibility(cell, i, error))
            return NULL;
        roles[i] = g_str_equal(role, "notes") || g_str_equal(role, "skip") ? NULL : role;
        if (roles[i] && !g_str_equal(role, "-"))
            marked = TRUE;
    }

    g_autoptr(IocDeck) deck = g_new0(IocDeck, 1);
    deck->markers = marked && !force_headings;
    deck->code = code == IOC_DECK_CODE_AND_RESULTS || (code == IOC_DECK_DEFAULT && deck->markers);
    deck->items = g_new(IocDeckItem, count);
    deck->steps = g_new(IocDeckStep, count);
    deck->slides = g_new(IocDeckSlide, count);
    deck->cell_step = g_new(guint, count);
    /* Regrouping is synchronous. Bound inspected stream bytes, records and
     * parts across the deck, keeping results when the budget runs out. */
    gsize stream_budget = 1u << 20;
    for (guint i = 0; i < count; i++) {
        deck->cell_step[i] = deck->n_steps ? deck->n_steps - 1 : 0;
        if (!roles[i])
            continue;
        const IocCell *cell = ioc_notebook_cell(book, i);
        gboolean source = has_source(cell, deck->code);
        gboolean outputs = has_outputs(cell, &stream_budget);
        gboolean boundary = deck->markers && !g_str_equal(roles[i], "-");
        if (!boundary && !source && !outputs)
            continue;
        gboolean heading = !deck->markers && levels && levels[i] && levels[i] <= depth &&
                           g_str_equal(ioc_cell_kind(cell), "markdown");
        if (!deck->n_steps || boundary || heading)
            start_step(deck, i, boundary ? roles[i] : "slide");
        guint step = deck->n_steps - 1;
        deck->cell_step[i] = step;
        if (source || outputs) {
            deck->items[deck->n_items++] = (IocDeckItem){ i, step, source, outputs };
            deck->steps[step].end = deck->n_items;
            deck->slides[deck->n_slides - 1].end = deck->n_items;
        }
    }
    if (!deck->n_items) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                            "There are no visible, nonempty cells to present in this mode.");
        return NULL;
    }
    return g_steal_pointer(&deck);
}

guint ioc_deck_move(const IocDeck *deck, guint step, IocDeckMove move)
{
    guint slide = deck->steps[step].slide;
    guint root = deck->slides[slide].root;
    switch (move) {
    case IOC_DECK_PREVIOUS: return step ? step - 1 : step;
    case IOC_DECK_NEXT: return step + 1 < deck->n_steps ? step + 1 : step;
    case IOC_DECK_HOME: return 0;
    case IOC_DECK_END: return deck->n_steps - 1;
    case IOC_DECK_LEFT:
        if (!root)
            return step;
        slide = deck->slides[root - 1].root;
        break;
    case IOC_DECK_RIGHT:
        do {
            if (++slide == deck->n_slides)
                return step;
        } while (deck->slides[slide].root == root);
        break;
    case IOC_DECK_UP:
        if (slide == root)
            return step;
        slide--;
        break;
    case IOC_DECK_DOWN:
        if (++slide == deck->n_slides || deck->slides[slide].root != root)
            return step;
        break;
    }
    return deck->slides[slide].begin_step;
}
