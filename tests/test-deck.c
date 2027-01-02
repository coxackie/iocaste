#include "deck.h"

#include <string.h>

#define MD(meta, text) "{\"cell_type\":\"markdown\",\"metadata\":{" meta "},\"source\":\"" text "\"}"
#define RAW(meta, text) "{\"cell_type\":\"raw\",\"metadata\":{" meta "},\"source\":\"" text "\"}"
#define CODE(meta, text, out) "{\"cell_type\":\"code\",\"metadata\":{" meta "},\"source\":\"" text "\"," \
                              "\"execution_count\":null,\"outputs\":[" out "]}"
#define STREAM(text) "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":" text "}"
#define OUT STREAM("\"result\"")
#define BLANK STREAM("\"\\n\"")
#define ROLE(type) "\"slideshow\":{\"slide_type\":\"" type "\"}"
#define MARK(type) MD(ROLE(type), "text")
#define MIME(type) "\"raw_mimetype\":\"" type "\""
#define HIDE_SOURCE "\"jupyter\":{\"source_hidden\":true}"
#define HIDE_OUTPUT "\"jupyter\":{\"outputs_hidden\":true}"
#define HIDE_BOTH "\"jupyter\":{\"source_hidden\":true,\"outputs_hidden\":true}"

static IocNotebook *snapshot(const char *cells)
{
    g_autofree char *json = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":4,"
        "\"metadata\":{\"foreign\":\"audit\"},\"cells\":[%s]}", cells);
    g_autoptr(GError) error = NULL;
    g_autoptr(IocNotebook) book = ioc_notebook_parse(json, strlen(json), &error);
    g_assert_no_error(error);
    return ioc_notebook_snapshot(book);
}

static IocDeck *project(const IocNotebook *book, const guint *levels, guint depth,
                        gboolean headings, IocDeckCode code)
{
    g_autoptr(GError) error = NULL;
    IocDeck *d = ioc_deck_new(book, levels, depth, headings, code, &error);
    g_assert_no_error(error);
    g_assert_nonnull(d);
    guint count = ioc_notebook_count(book);
    g_assert_cmpuint(d->n_items, >, 0);
    g_assert_cmpuint(d->n_items, <=, count);
    g_assert_cmpuint(d->n_steps, <=, count);
    for (guint i = 0; i < count; i++) {
        g_assert_cmpuint(d->cell_step[i], <, d->n_steps);
        if (i)
            g_assert_cmpuint(d->cell_step[i], >=, d->cell_step[i - 1]);
    }
    /* Two partitions of one ordered item array, including zero-length ranges. */
    guint step = 0, item = 0;
    for (guint i = 0; i < d->n_slides; i++) {
        const IocDeckSlide *slide = &d->slides[i];
        g_assert_cmpuint(slide->begin, ==, item);
        g_assert_cmpuint(slide->begin_step, ==, step);
        g_assert_cmpuint(slide->end_step, >, step);
        g_assert_cmpuint(slide->end_step, <=, d->n_steps);
        for (; step < slide->end_step; step++) {
            const IocDeckStep *s = &d->steps[step];
            g_assert_cmpuint(s->slide, ==, i);
            g_assert_cmpuint(s->cell, <, count);
            g_assert_cmpuint(d->cell_step[s->cell], ==, step);
            g_assert_cmpuint(s->begin, ==, item);
            g_assert_cmpuint(s->end, >=, item);
            g_assert_cmpuint(s->end, <=, d->n_items);
            for (; item < s->end; item++) {
                const IocDeckItem *it = &d->items[item];
                g_assert_true(it->source || it->outputs);
                g_assert_cmpuint(it->step, ==, step);
                g_assert_cmpuint(it->cell, <, count);
                g_assert_cmpuint(d->cell_step[it->cell], ==, step);
                if (item)
                    g_assert_cmpuint(it->cell, >, d->items[item - 1].cell);
            }
        }
        g_assert_cmpuint(slide->end, ==, item);
    }
    g_assert_cmpuint(step, ==, d->n_steps);
    g_assert_cmpuint(item, ==, d->n_items);
    return d;
}

/* N = source of cell N, RN = its results. Each | separates complete states. */
static void states(const IocDeck *d, const char *expected)
{
    g_auto(GStrv) labels = g_strsplit(expected, "|", -1);
    g_assert_cmpuint(d->n_steps, ==, g_strv_length(labels));
    guint step = 0;
    for (guint reverse = 0; reverse < 2; reverse++) {
        for (guint i = 0; i < d->n_steps; i++) {
            g_assert_cmpuint(step, ==, reverse ? d->n_steps - 1 - i : i);
            const IocDeckStep *s = &d->steps[step];
            g_autoptr(GString) actual = g_string_new(NULL);
            for (guint j = d->slides[s->slide].begin; j < s->end; j++) {
                const IocDeckItem *item = &d->items[j];
                if (item->source)
                    g_string_append_printf(actual, " %u", item->cell);
                if (item->outputs)
                    g_string_append_printf(actual, " R%u", item->cell);
            }
            g_assert_cmpstr(g_strstrip(actual->str), ==, labels[step]);
            g_assert_cmpuint(ioc_deck_move(d, step, IOC_DECK_HOME), ==, 0);
            g_assert_cmpuint(ioc_deck_move(d, step, IOC_DECK_END), ==, d->n_steps - 1);
            step = ioc_deck_move(d, step, reverse ? IOC_DECK_PREVIOUS : IOC_DECK_NEXT);
        }
    }
    g_assert_cmpuint(step, ==, 0);
}

static void leading_fragment(void)
{
    g_autoptr(IocNotebook) book = snapshot(MARK("notes") "," MARK("skip") ","
        MD(ROLE("fragment"), "A") "," MD("", "B") "," MD(ROLE("fragment"), "C"));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    g_assert_true(d->markers);
    g_assert_true(d->code);
    g_assert_cmpuint(d->n_slides, ==, 1);
    g_assert_cmpuint(d->steps[0].cell, ==, 2);
    g_assert_cmpuint(d->cell_step[3], ==, 0);
    states(d, "2 3|2 3 4");

    g_autoptr(IocNotebook) blank = snapshot(MARK("notes") "," MARK("skip") ","
        MD(ROLE("fragment"), "") "," MARK("notes") "," MARK("fragment"));
    g_autoptr(IocDeck) opening = project(blank, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(opening, "|4");
    g_assert_cmpuint(opening->steps[0].cell, ==, 2);
    g_assert_cmpuint(opening->cell_step[3], ==, 0);
}

static void filtered_marker(void)
{
    const char *roles[] = { "slide", "subslide", "fragment" };
    const guint levels[] = { 1, 1, 0, 0, 1 };
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        g_autofree char *cells = g_strdup_printf(MD("", "# One") "," MD("", "# Two") ","
            CODE(ROLE("%s") "," HIDE_BOTH, "private", OUT) "," MARK("notes") "," MD("", "# Three"), roles[i]);
        g_autoptr(IocNotebook) book = snapshot(cells);
        g_autoptr(IocDeck) d = project(book, levels, 2, FALSE, IOC_DECK_DEFAULT);
        g_assert_true(d->markers);
        states(d, i == 2 ? "0 1|0 1 4" : "0 1|4");
        g_assert_cmpuint(d->steps[1].cell, ==, 2);
        g_assert_cmpuint(d->cell_step[3], ==, 1);
        g_assert_cmpuint(ioc_deck_move(d, 0, IOC_DECK_DOWN), ==, i == 1 ? 1 : 0);
    }
}

static void continuations(void)
{
    g_autoptr(IocNotebook) book = snapshot(MARK("slide") "," MARK("fragment") "," MARK("notes") ","
        CODE(ROLE("notes"), "private", OUT) "," RAW(ROLE("skip"), "private") "," MARK("-") ","
        MARK("") "," MD("\"slideshow\":{\"owner\":42}", "more") "," MD("", "last") ","
        MARK("fragment") "," MARK("notes"));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "0|0 1 5 6 7 8|0 1 5 6 7 8 9");
    for (guint i = 1; i <= 8; i++)
        g_assert_cmpuint(d->cell_step[i], ==, 1);
    g_assert_cmpuint(d->cell_step[10], ==, 2);
}

static void blank_steps(void)
{
    g_autoptr(IocNotebook) book = snapshot(MD(ROLE("slide"), "") "," MD(ROLE("fragment"), "A") ","
        MD(ROLE("fragment"), "") "," MD(ROLE("fragment"), "B"));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "|1|1|1 3");
    g_assert_cmpuint(d->n_slides, ==, 1);
    for (guint i = 0; i < 4; i++)
        g_assert_cmpuint(d->steps[i].cell, ==, i);
}

static void filtered_steps(void)
{
    g_autoptr(IocNotebook) book = snapshot(CODE("", "preamble", "") ","
        MD(ROLE("slide") "," HIDE_SOURCE, "secret") ","
        RAW(ROLE("fragment") "," MIME("text/latex"), "target") "," MD("", "A") ","
        CODE(ROLE("fragment"), "B", "") "," CODE(ROLE("subslide") "," HIDE_OUTPUT, "C", OUT) ","
        RAW(ROLE("slide") "," MIME("text/html"), "target") "," MD(ROLE("fragment"), " ") "," MARK("notes"));
    g_autoptr(IocDeck) full = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    g_autoptr(IocDeck) results = project(book, NULL, 2, FALSE, IOC_DECK_RESULTS_ONLY);
    states(full, "0||3|3 4|5||");
    states(results, "|3|3|||");
    g_assert_cmpuint(results->n_slides, ==, 3);
    g_assert_cmpuint(results->steps[1].cell, ==, 2);
    g_assert_cmpuint(results->cell_step[3], ==, 1);
    g_assert_cmpuint(results->cell_step[full->steps[3].cell], ==, 2);
    g_assert_cmpuint(results->cell_step[8], ==, 5);
    g_assert_cmpuint(ioc_deck_move(results, 2, IOC_DECK_DOWN), ==, 3);
    g_assert_cmpuint(ioc_deck_move(results, 3, IOC_DECK_RIGHT), ==, 4);
}

static void navigation(void)
{
    g_autoptr(IocNotebook) book = snapshot(MARK("subslide") "," MARK("fragment") "," MARK("subslide") ","
        MARK("fragment") "," MARK("subslide") "," MARK("slide") "," MARK("fragment") ","
        MARK("subslide") "," MARK("slide"));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "0|0 1|2|2 3|4|5|5 6|7|8");
    g_assert_cmpuint(d->n_slides, ==, 6);
    const guint left[]  = { 0, 1, 2, 3, 4, 0, 0, 0, 5 };
    const guint right[] = { 5, 5, 5, 5, 5, 8, 8, 8, 8 };
    const guint up[]    = { 0, 1, 0, 0, 2, 5, 6, 5, 8 };
    const guint down[]  = { 2, 2, 4, 4, 4, 7, 7, 7, 8 };
    for (guint i = 0; i < d->n_steps; i++) {
        g_assert_cmpuint(ioc_deck_move(d, i, IOC_DECK_LEFT), ==, left[i]);
        g_assert_cmpuint(ioc_deck_move(d, i, IOC_DECK_RIGHT), ==, right[i]);
        g_assert_cmpuint(ioc_deck_move(d, i, IOC_DECK_UP), ==, up[i]);
        g_assert_cmpuint(ioc_deck_move(d, i, IOC_DECK_DOWN), ==, down[i]);
    }
}

static void headings(void)
{
    g_autoptr(IocNotebook) book = snapshot(MARK("notes") "," CODE("", "code", "") "," MARK("") ","
        MD(ROLE("-"), "# Title") "," MD(ROLE("skip"), "# Excluded") "," MD("", "body") ","
        MD(HIDE_SOURCE, "# Hidden") "," RAW("", "# Literal") "," MD("", "### Detail") ","
        CODE("", "# Code", OUT) "," MD("", "## End") "," MD("", " \\t"));
    const guint levels[] = { 1, 0, 0, 1, 1, 0, 1, 1, 3, 1, 2, 2 };
    g_autoptr(IocDeck) d = project(book, levels, 2, FALSE, IOC_DECK_DEFAULT);
    g_assert_false(d->markers);
    g_assert_false(d->code);
    states(d, "2|3 5 7 8 R9|10");
    g_assert_cmpuint(d->cell_step[4], ==, 1);
    g_assert_cmpuint(d->cell_step[8], ==, 1);
    g_autoptr(IocDeck) deep = project(book, levels, 3, FALSE, IOC_DECK_CODE_AND_RESULTS);
    states(deep, "1 2|3 5 7|8 9 R9|10");
    g_assert_cmpuint(d->cell_step[deep->steps[2].cell], ==, 1);
    g_autoptr(IocDeck) shallow = project(book, levels, 1, FALSE, IOC_DECK_DEFAULT);
    states(shallow, "2|3 5 7 8 R9 10");
}

static void override(void)
{
    g_autoptr(IocNotebook) book = snapshot(MD("", "# One") "," MD("", "## Two") ","
        MARK("notes") "," MARK("skip") "," CODE(ROLE("fragment"), "code", OUT) ","
        MARK("subslide") "," MD(ROLE("slide"), " ") "," MD(ROLE("fragment"), "# Three"));
    const guint levels[] = { 1, 2, 1, 1, 0, 0, 0, 1 };
    g_autoptr(IocDeck) auto_deck = project(book, levels, 2, FALSE, IOC_DECK_DEFAULT);
    states(auto_deck, "0 1|0 1 4 R4|5||7");
    g_autoptr(IocDeck) by_heading = project(book, levels, 2, TRUE, IOC_DECK_DEFAULT);
    g_assert_false(by_heading->markers);
    g_assert_false(by_heading->code);
    states(by_heading, "0|1 R4 5|7");
}

static void visibility(void)
{
    g_autoptr(IocNotebook) book = snapshot(CODE("", "both", OUT) "," CODE("", "no result", "") ","
        CODE(HIDE_SOURCE, "secret", OUT) "," CODE(HIDE_OUTPUT, "public", OUT) ","
        CODE(HIDE_BOTH, "secret", OUT) "," CODE("", " \\n", OUT) "," CODE(HIDE_SOURCE, "secret", "") ","
        CODE("\"collapsed\":true,\"tags\":[\"remove-input\",\"hide-output\"]", "public", OUT) ","
        MD(HIDE_OUTPUT "," MIME("text/html"), "public") "," RAW("", "<b>literal</b>") ","
        RAW(MIME("text/plain"), "public") "," RAW(MIME("text/html"), "target") ","
        RAW(MIME("text/latex"), "target") "," RAW("", "\\t\\n ") "," RAW(HIDE_SOURCE, "secret") ","
        MD("", "\\u2003\\u00a0") "," MD(HIDE_SOURCE, "secret") "," CODE(ROLE("notes"), "secret", OUT) ","
        CODE(ROLE("skip"), "secret", OUT) "," CODE("", " ", "") "," RAW(MIME(""), "public"));
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocDeck) results = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    g_autoptr(IocDeck) both = project(book, NULL, 2, FALSE, IOC_DECK_CODE_AND_RESULTS);
    states(results, "R0 R2 R5 R7 8 9 10 20");
    states(both, "0 R0 1 R2 3 R5 7 R7 8 9 10 20");
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(before);
    g_assert_cmpstr(after, ==, before);
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void raw_formats(void)
{
    g_autoptr(IocNotebook) book = snapshot(RAW(ROLE("slide") ",\"format\":\"text/latex\"", "target") ","
        RAW(ROLE("fragment") ",\"format\":\"text/html\"," MIME("text/plain"), "target") ","
        RAW("\"format\":\"text/plain\"," MIME("text/html"), "target") ","
        RAW("\"format\":false", "invalid") "," RAW("\"format\":\"\"", "literal") ","
        RAW("\"format\":\"text/plain\"," MIME(""), "literal") "," MD("\"format\":\"text/html\"", "public"));
    g_autoptr(IocDeck) marked = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(marked, "|4 5 6");
    g_assert_cmpuint(marked->steps[1].cell, ==, 1);
    g_autoptr(IocDeck) headings = project(book, NULL, 2, TRUE, IOC_DECK_DEFAULT);
    states(headings, "4 5 6");
}

static void blank_streams(void)
{
    g_autoptr(IocNotebook) book = snapshot(CODE("", "print()", BLANK) "," MD("", "# Title") ","
        CODE(HIDE_SOURCE, "private", STREAM("[\"\",\" \\t\",\"\\u2003\\n\"]") "," BLANK));
    const guint levels[] = { 0, 1, 0 };
    g_autoptr(IocDeck) results = project(book, levels, 2, FALSE, IOC_DECK_DEFAULT);
    states(results, "1");
    g_assert_cmpuint(results->steps[0].cell, ==, 1);
    g_autoptr(IocDeck) both = project(book, levels, 2, FALSE, IOC_DECK_CODE_AND_RESULTS);
    states(both, "0|1");

    g_autoptr(IocNotebook) marked = snapshot(CODE(ROLE("slide"), "print()", BLANK) ","
        CODE(ROLE("fragment"), "print()", STREAM("[]")) "," MARK("fragment"));
    g_autoptr(IocDeck) steps = project(marked, NULL, 2, FALSE, IOC_DECK_RESULTS_ONLY);
    states(steps, "||2");
}

static void other_outputs(void)
{
    g_autoptr(IocNotebook) book = snapshot(CODE("", "", BLANK "," OUT) ","
        CODE("", "", STREAM("[\" \",\"tail\"]")) "," CODE("", "", STREAM("\" \\u0000\"")) ","
        CODE("", "", BLANK ",{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{\"text/plain\":\" \"}}") ","
        CODE("", "", BLANK ",{\"output_type\":\"error\",\"ename\":\"E\",\"evalue\":\"\",\"traceback\":[]}") ","
        CODE("", "", STREAM("[\" \",null]")) "," CODE("", "", STREAM("null")) ","
        CODE("", "", "{\"output_type\":\"stream\",\"text\":\" \"}") ","
        CODE("", "", "{\"output_type\":\"stream\",\"name\":false,\"text\":\" \"}") ","
        CODE("", "", STREAM("\" \",\"text\":\"visible\"")) "," CODE("", "", BLANK ",{}") ","
        CODE("", "", BLANK ",{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"warning\"}"));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "R0 R1 R2 R3 R4 R5 R6 R7 R8 R9 R10 R11");
}

static void stream_budget(void)
{
    /* An oversized part must not hide a later result or consume the next cell's scan. */
    g_autofree char *spaces = g_strnfill(1u << 20, ' ');
    g_autofree char *cells = g_strdup_printf(CODE("", "", STREAM("[\"%s\",\"tail\"]")) ","
                                            CODE("", "", BLANK), spaces);
    g_autoptr(IocNotebook) book = snapshot(cells);
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "R0");
}

static void malformed(void)
{
    const char *bad[] = {
        ROLE("future"), ROLE("Notes"), ROLE(" skip "), ROLE("?"), ROLE("-\\u0000"),
        "\"slideshow\":null", "\"slideshow\":\"notes\"", "\"slideshow\":{\"slide_type\":42}",
        "\"slideshow\":{\"slide_type\":false}", "\"slideshow\":{\"slide_type\":null}",
        "\"slideshow\":{\"slide_type\":[\"notes\"]}", "\"slideshow\":{\"slide_type\":\"-\",\"slide_type\":\"skip\"}",
        ROLE("-") "," ROLE("notes")
    };
    const char *visibility[] = {
        "\"jupyter\":{\"source_hidden\":false,\"source_hidden\":true}",
        "\"jupyter\":{\"outputs_hidden\":false,\"outputs_hidden\":true}",
        "\"jupyter\":{\"source_hidden\":1}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad) + G_N_ELEMENTS(visibility); i++) {
        g_autofree char *invalid = i < G_N_ELEMENTS(bad) ?
            g_strdup_printf(RAW(HIDE_SOURCE "," MIME("text/html") ",%s", ""), bad[i]) :
            g_strdup_printf(CODE("%s", "private", OUT), visibility[i - G_N_ELEMENTS(bad)]);
        g_autofree char *cells = g_strconcat(MARK("slide") "," MARK("skip") ",", invalid, NULL);
        g_autoptr(IocNotebook) book = snapshot(cells);
        for (guint headings = 0; headings < 2; headings++) {
            g_autoptr(GError) error = NULL;
            g_assert_null(ioc_deck_new(book, NULL, 2, headings, IOC_DECK_DEFAULT, &error));
            g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
            g_assert_true(g_str_has_prefix(error->message, "Cell 3 "));
        }
    }
}

static void empty(void)
{
    const char *cases[] = {
        "", MARK("notes") "," MARK("skip"), CODE("", "source only", ""),
        CODE("", "print()", BLANK), CODE("", "", STREAM("\"\"") "," STREAM("[\" \",\"\\n\"]")),
        CODE(ROLE("slide") "," HIDE_SOURCE, "private", BLANK), RAW("\"format\":\"text/html\"", "target"),
        MD("", "\\t \\n") "," RAW(MIME("text/html"), "target"),
        MD(ROLE("slide"), "") "," MD(ROLE("subslide"), " ") "," MD(ROLE("fragment"), ""),
        MD(HIDE_SOURCE, "secret") "," CODE(ROLE("slide") "," HIDE_BOTH, "secret", OUT)
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(IocNotebook) book = snapshot(cases[i]);
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_deck_new(book, NULL, 2, FALSE, IOC_DECK_DEFAULT, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    }
    g_autoptr(IocNotebook) book = snapshot(CODE(ROLE("slide"), "source only", ""));
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    states(d, "0");
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_deck_new(book, NULL, 2, FALSE, IOC_DECK_RESULTS_ONLY, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}

static void audit(void)
{
    const char *kinds[] = { "markdown", "code", "raw" };
    const char *roles[] = { "slide", NULL, "notes", "fragment", "skip", "subslide", "" };
    g_autoptr(GString) cells = g_string_new(NULL);
    for (guint i = 0; i < 21; i++) {
        const char *role = roles[i % 7];
        gboolean code = i / 7 == 1;
        g_string_append_printf(cells, "%s{\"id\":\"cell%02u\",\"cell_type\":\"%s\","
            "\"source\":\"%sZ%02uX\",\"metadata\":{\"foreign\":\"cell%02u\"",
            i ? "," : "", i, kinds[i / 7], code ? "# " : "", i, i);
        if (role) {
            g_string_append_printf(cells, ",\"slideshow\":{\"slide_type\":\"%s\"", role);
            if (!*role)
                g_string_append_printf(cells, ",\"owner\":\"cell%02u\"", i);
            g_string_append_c(cells, '}');
        }
        g_string_append_c(cells, '}');
        if (code)
            g_string_append_printf(cells, ",\"execution_count\":%u,\"outputs\":[{\"output_type\":\"stream\","
                "\"name\":\"stdout\",\"text\":\"R%02uX\"}]", 20 + i, i);
        g_string_append_c(cells, '}');
    }
    g_autoptr(IocNotebook) book = snapshot(cells->str);
    g_autoptr(IocDeck) d = project(book, NULL, 2, FALSE, IOC_DECK_DEFAULT);
    g_assert_cmpuint(d->n_items, ==, 15);
    g_assert_cmpuint(d->n_slides, ==, 6);
    states(d, "0 1|0 1 3|5 6|7 R7 8 R8|7 R7 8 R8 10 R10|12 R12 13 R13|14 15|14 15 17|19 20");
    const guint steps[] = { 0, 0, 0, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6, 6, 6, 7, 7, 8, 8 };
    for (guint i = 0; i < G_N_ELEMENTS(steps); i++)
        g_assert_cmpuint(d->cell_step[i], ==, steps[i]);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/deck/leading-fragment", leading_fragment);
    g_test_add_func("/deck/continuations", continuations);
    g_test_add_func("/deck/blank-steps", blank_steps);
    g_test_add_func("/deck/filtered-steps", filtered_steps);
    g_test_add_func("/deck/filtered-marker", filtered_marker);
    g_test_add_func("/deck/navigation", navigation);
    g_test_add_func("/deck/headings", headings);
    g_test_add_func("/deck/override", override);
    g_test_add_func("/deck/visibility", visibility);
    g_test_add_func("/deck/raw-formats", raw_formats);
    g_test_add_func("/deck/blank-streams", blank_streams);
    g_test_add_func("/deck/other-outputs", other_outputs);
    g_test_add_func("/deck/stream-budget", stream_budget);
    g_test_add_func("/deck/malformed", malformed);
    g_test_add_func("/deck/empty", empty);
    g_test_add_func("/deck/audit", audit);
    return g_test_run();
}
