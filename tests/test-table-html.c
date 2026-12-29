#include "html.h"
#include "nbjson.h"

#include <string.h>

#define BODY "<table><tbody>"
#define END "</tbody></table>"
#define ONE BODY "<tr><td>1</td></tr>" END

/* Free the input document before any caller inspects the snapshot. */
static IocTable *decode(yyjson_mut_val *value)
{
    g_autoptr(yyjson_doc) doc = yyjson_mut_val_imut_copy(value, NULL);
    g_assert_nonnull(doc);
    return ioc_table_html(yyjson_doc_get_root(doc));
}

static IocTable *html(const char *text)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    return decode(yyjson_mut_str(doc, text));
}

static void check(const IocTable *t, guint rows, guint columns, const char *const *expected)
{
    g_assert_nonnull(t);
    g_assert_cmpint(t->kind, ==, IOC_TABLE_HTML);
    g_assert_cmpuint(t->rows, ==, rows);
    g_assert_cmpuint(t->columns, ==, columns);
    for (guint i = 0; i < columns; i++)
        g_assert_cmpstr(t->titles[i], ==, expected[i]);
    for (guint i = 0; i < rows * columns; i++) {
        g_assert_cmpint(t->cells[i].type, ==, IOC_TABLE_TEXT);
        g_assert_cmpstr(t->cells[i].text, ==, expected[columns + i]);
    }
}

static yyjson_val *fixture(yyjson_doc *doc, const char *id)
{
    yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(doc), "cells"), *cell;
    size_t i, n;
    yyjson_arr_foreach(cells, i, n, cell) {
        if (yyjson_equals_str(yyjson_obj_get(cell, "id"), id)) {
            yyjson_val *out = yyjson_arr_get_first(yyjson_obj_get(cell, "outputs"));
            yyjson_val *value = yyjson_obj_get(yyjson_obj_get(out, "data"), "text/html");
            g_assert_true(yyjson_is_str(value));
            return value;
        }
    }
    g_error("Missing fixture: %s", id);
}

static void captures(void)
{
    g_autoptr(yyjson_doc) doc = yyjson_read_file("tests/fixtures/n6-outputs.ipynb",
                                                  YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_assert_nonnull(doc);
    const char *ids[] = { "py-frame", "py-schema" };
    for (guint i = 0; i < G_N_ELEMENTS(ids); i++) {
        g_autoptr(IocTable) py = ioc_table_html(fixture(doc, ids[i]));
        check(py, 2, 3, (const char *[]){ "", "item", "n", "0", "a|b", "2", "1", "**c**", "4" });
        g_assert_true(py->row_headers);
        g_assert_null(py->caption);
        g_assert_null(py->footer);
    }
    g_autoptr(IocTable) plain = ioc_table_html(fixture(doc, "py-html"));
    check(plain, 1, 1, (const char *[]){ "Column 1", "2" });
    g_assert_false(plain->row_headers);
    g_assert_null(plain->caption);
    g_assert_null(plain->footer);
    g_autoptr(IocTable) matrix = ioc_table_html(fixture(doc, "r-matrix"));
    g_autoptr(IocTable) frame = ioc_table_html(fixture(doc, "r-frame"));
    g_autoptr(IocTable) pipes = ioc_table_html(fixture(doc, "r-pipes"));
    g_clear_pointer(&doc, yyjson_doc_free);
    check(matrix, 2, 2, (const char *[]){ "Column 1", "Column 2", "1", "2", "3", "4" });
    g_assert_false(matrix->row_headers);
    g_assert_cmpstr(matrix->caption, ==, "A matrix: 2 × 2 of type int");
    check(frame, 2, 2, (const char *[]){ "item\n<chr>", "n\n<int>", "a", "2", "b", "4" });
    check(pipes, 2, 2, (const char *[]){ "item\n<chr>", "n\n<int>", "a|b  ", "2", "**c**", "4" });
    g_assert_cmpstr(pipes->caption, ==, "A data.frame: 2 × 2");
}

static IocTable *variant(const char *original, const char *const changes[][2], guint count)
{
    g_autoptr(GString) s = g_string_new(original);
    for (guint i = 0; i < count; i++)
        g_assert_cmpuint(g_string_replace(s, changes[i][0], changes[i][1], 1), ==, 1);
    return html(s->str);
}

static void reject_changes(const char *original, const char *const changes[][2], guint count)
{
    for (guint i = 0; i < count; i++) {
        g_autoptr(IocTable) t = variant(original, &changes[i], 1);
        if (t)
            g_test_message("Accepted '%s' instead of '%s'", changes[i][1], changes[i][0]);
        g_assert_null(t);
    }
}

static void pandas(void)
{
    g_autoptr(yyjson_doc) doc = yyjson_read_file("tests/fixtures/tables.ipynb", YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_assert_nonnull(doc);
    g_assert_null(ioc_table_html(fixture(doc, "py-multi")));
    g_autoptr(IocTable) types = ioc_table_html(fixture(doc, "py-schema-types"));
    check(types, 2, 5, (const char *[]){ "\nkey", "n", "enabled", "value", "date",
        "α", "9007199254740993", "True", "1.234568e+00", "2026-01-02", "β", "<NA>", "<NA>", "1.250000e-12", "NaT" });
    g_autoptr(IocTable) dup = ioc_table_html(fixture(doc, "py-schema-duplicate"));
    check(dup, 1, 3, (const char *[]){ "", "same", "same", "0", "1", "2" });
    g_assert_true(dup->titles[1] != dup->titles[2]);
    g_autoptr(IocTable) text = ioc_table_html(fixture(doc, "py-schema-literals"));
    check(text, 8, 2, (const char *[]){ "", "item", "0", "a  b", "1", "α <b> & β", "2", "a,b", "3", "line\\nbreak",
        "4", "\"quoted\"", "5", "", "6", "None", "7", "None" });
    const char *original = yyjson_get_str(fixture(doc, "py-frame"));
    const char *layout[][2] = {
        { "<style scoped>", "<style>" }, { "border=\"1\" class=\"dataframe\"", "class='records' border=1" },
        { "<th>item", "<th>&quot;item" }, { "<th>1</th>", "<th>007</th>" },
        { "</div>", "<p>65 rows × 1 columns!</p></div>" }
    };
    g_autoptr(IocTable) changed = variant(original, layout, G_N_ELEMENTS(layout));
    check(changed, 2, 3, (const char *[]){ "", "\"item", "n", "0", "a|b", "2", "007", "**c**", "4" });
    g_assert_true(changed->row_headers);
    g_assert_cmpstr(changed->footer, ==, "65 rows × 1 columns!");
    const char *changes[][2] = {
        { "vertical-align: top;", "display:none;" }, { "text-align: right;\"", "text-align: right;\" hidden" },
        { "<th>item", "<th colspan=2>item" }, { "</div>", "" }, { "<th>1</th>", "<td>1</td>" }
    };
    reject_changes(original, changes, G_N_ELEMENTS(changes));
}

/* Python Polars 2.2.0 DataFrame._repr_html_(), not a Series or plain HTML. */
#define PL_START "<div><style>\n.dataframe > thead > tr,\n.dataframe > tbody > tr {\n" \
                 "  text-align: right;\n  white-space: pre-wrap;\n}\n</style>\n<small>shape: ("
#define PL_GRID ")</small><table border=\"1\" class=\"dataframe\"><thead><tr>"
#define PL_END END "</div>"

static void polars(void)
{
    g_autoptr(IocTable) t = html(PL_START "7, 2" PL_GRID
        "<th> a  &lt;&amp;&gt;&quot;&#x27; </th><th>n</th></tr><tr><td>str</td><td>i64</td></tr></thead><tbody>"
        "<tr><td>&quot;&nbsp;&nbsp;α\t\n&nbsp;&nbsp;&nbsp;&lt;b&gt;&quot;&#x27;&amp;\u00a0 &quot;</td><td>1</td></tr>"
        "<tr><td>&quot;&amp;lt; &amp;nbsp; &amp;hellip;&quot;</td><td>2</td></tr>"
        "<tr><td>&quot;null&quot;</td><td>3</td></tr><tr><td>null</td><td>4</td></tr>"
        "<tr><td>&quot;&quot;</td><td>5</td></tr><tr><td>&quot;…&quot;</td><td>6</td></tr>"
        "<tr><td>&quot;012345678901234567890123456789…</td><td>null</td></tr>" PL_END);
    check(t, 7, 2, (const char *[]){ " a  <&>\"' \nstr", "n\ni64",
        "\"\u00a0\u00a0α\t\n\u00a0\u00a0\u00a0<b>\"'&\u00a0 \"", "1",
        "\"&lt; &nbsp; &hellip;\"", "2", "\"null\"", "3", "null", "4", "\"\"", "5", "\"…\"", "6",
        "\"012345678901234567890123456789…", "null" });
    g_assert_false(t->row_headers);
    g_assert_cmpstr(t->caption, ==, "shape: (7, 2)");
    g_assert_null(t->footer);
    g_autoptr(IocTable) empty = html(PL_START "0, 2" PL_GRID "<th></th><th>ts</th></tr>"
        "<tr><td>i64</td><td>datetime[μs, UTC]</td></tr></thead><tbody>" PL_END);
    check(empty, 0, 2, (const char *[]){ "\ni64", "ts\ndatetime[μs, UTC]" });
}

static void polars_omissions(void)
{
    g_autoptr(IocTable) t = html(PL_START "1_000, 1" PL_GRID
        "<th>i</th></tr><tr><td>i64</td></tr></thead><tbody>"
        "<tr><td>0</td></tr><tr><td>1</td></tr><tr><td>2</td></tr><tr><td>3</td></tr><tr><td>4</td></tr>"
        "<tr><td>&hellip;</td></tr><tr><td>995</td></tr><tr><td>996</td></tr><tr><td>997</td></tr>"
        "<tr><td>998</td></tr><tr><td>999</td></tr>" PL_END);
    check(t, 11, 1, (const char *[]){ "i\ni64", "0", "1", "2", "3", "4", "…", "995", "996", "997", "998", "999" });
    g_assert_cmpstr(t->caption, ==, "shape: (1_000, 1)");

    /* With tbl_rows=2 the marker can stand for exactly one row. */
    const char *original = PL_START "3, 2" PL_GRID
        "<th>a</th><th>b</th></tr><tr><td>i64</td><td>str</td></tr></thead><tbody>"
        "<tr><td>0</td><td>&quot;x&quot;</td></tr><tr><td>&hellip;</td><td>&hellip;</td></tr>"
        "<tr><td>2</td><td>&quot;y&quot;</td></tr>" PL_END;
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *a = yyjson_mut_arr(doc);
    const char *cut = strstr(original, "&hellip;") + 4;
    yyjson_mut_arr_add_strn(doc, a, original, cut - original);
    yyjson_mut_arr_add_str(doc, a, cut);
    g_autoptr(IocTable) split = decode(a);
    check(split, 3, 2, (const char *[]){ "a\ni64", "b\nstr", "0", "\"x\"", "…", "…", "2", "\"y\"" });
    /* Neither the label nor the position of an ellipsis describes the supplied grid. */
    const char *layout[][2] = {
        { "(3, 2)", "(18_446_744_073_709_551_616, 4)" }, { "<th>a</th>", "<th>&hellip;</th>" },
        { "<tr><td>0</td><td>&quot;x&quot;</td></tr>", "" }, { "&hellip;", "…" },
        { "<td>2</td><td>&quot;y&quot;", "<td>&hellip;</td><td>…" }
    };
    g_autoptr(IocTable) changed = variant(original, layout, G_N_ELEMENTS(layout));
    check(changed, 2, 2, (const char *[]){ "…\ni64", "b\nstr", "…", "…", "…", "…" });
    g_assert_cmpstr(changed->caption, ==, "shape: (18_446_744_073_709_551_616, 4)");
}

static const char polars_pair[] = PL_START "1, 2" PL_GRID
    "<th>a</th><th>b</th></tr><tr><td>i64</td><td>str</td></tr></thead><tbody>"
    "<tr><td>1</td><td>&quot;x&quot;</td></tr>" PL_END;

static void polars_variants(void)
{
    g_autoptr(IocTable) t = html(PL_START "01," PL_GRID
        "<th scope=col>b</th><th>b</th></tr><tr><th><b>i64</b>\nstr</th><td></td></tr></thead><tbody>"
        "<tr><th>1</th><td>&nbsp;x&#34;</td></tr><tr><th>1</th><td>&hellip;</td></tr>" PL_END);
    check(t, 2, 2, (const char *[]){ "b\ni64\nstr", "b", "1", "\u00a0x\"", "1", "…" });
    g_assert_true(t->row_headers);
    g_assert_cmpstr(t->caption, ==, "shape: (01,)");

    const char *layout[][2] = {
        { ".dataframe > thead", ".readings > thead" }, { ".dataframe > tbody", ".readings > tbody" },
        { "class=\"dataframe\"", "class=readings" }, { "<small>shape: (1, 2)</small>", "" },
        { "<th>a</th><th>b</th>", "<td>a</td><td>b</td>" },
        { "<tr><td>i64</td><td>str</td></tr>", "" }, { "&quot;x&quot;", "<span style=white-space:pre-wrap>x</span>" },
        { "</table>", "</table><p>1 rows × 2 columns</p>" }
    };
    g_autoptr(IocTable) changed = variant(polars_pair, layout, G_N_ELEMENTS(layout));
    check(changed, 1, 2, (const char *[]){ "a", "b", "1", "x" });
    g_assert_false(changed->row_headers);
    g_assert_null(changed->caption);
    g_assert_cmpstr(changed->footer, ==, "1 rows × 2 columns");
}

static void polars_reject(void)
{
    g_autoptr(IocTable) t = html(polars_pair);
    check(t, 1, 2, (const char *[]){ "a\ni64", "b\nstr", "1", "\"x\"" });
    const char *changes[][2] = {
        { "white-space: pre-wrap;", "display: none;" }, { "</style>", "</style><script>x</script>" },
        { "<td>i64</td>", "" }, { "<td>1</td>", "<td hidden>1</td>" }, { "<td>1</td>", "" },
        { "&quot;", "<img src=x>" }, { "</div>", "" }, { "</div>", "</div>" ONE }
    };
    reject_changes(polars_pair, changes, G_N_ELEMENTS(changes));
}

static void polars_limits(void)
{
    g_autoptr(GString) s = g_string_new(PL_START "1, 1" PL_GRID
        "<th>s</th></tr><tr><td>str</td></tr></thead><tbody><tr><td>&quot;");
    g_autofree char *prefix = g_strnfill(1018, 'x');
    g_string_append(s, prefix);
    g_string_append(s, "&nbsp;&nbsp;&quot;</td></tr>" PL_END);
    g_autoptr(IocTable) t = html(s->str);
    g_assert_nonnull(t);
    g_assert_cmpuint(strlen(t->cells[0].text), ==, 1024);
    g_assert_true(g_str_has_suffix(t->cells[0].text, "\u00a0\u00a0\""));
    g_string_replace(s, "&nbsp;", "&nbsp;x", 1);
    g_assert_null(html(s->str));
}

/* IJulia 1.34.5: automatic DataFrames 1.8.3 and explicit pretty_table(HTML, frame) 3.5.1. */
static const char julia_frame[] =
    "<div><div style = \"float: left;\"><span>3×2 DataFrame</span></div><div style = \"clear: both;\"></div></div>"
    "<div class = \"data-frame\" style = \"overflow-x: scroll;\">"
    "<table class = \"data-frame\" style = \"margin-bottom: 6px;\"><thead><tr class = \"columnLabelRow\">"
    "<th class = \"stubheadLabel\" style = \"font-weight: bold; text-align: right;\">Row</th>"
    "<th style = \"text-align: left;\">item</th><th style = \"text-align: left;\">n</th></tr>"
    "<tr class = \"columnLabelRow\">"
    "<th class = \"stubheadLabel\" style = \"font-weight: bold; text-align: right;\"></th>"
    "<th title = \"String\" style = \"text-align: left;\">String</th>"
    "<th title = \"Union{Missing, Int64}\" style = \"text-align: left;\">Int64?</th></tr></thead><tbody>"
    "<tr class = \"dataRow\"><td class = \"rowLabel\" style = \"font-weight: bold; text-align: right;\">1</td>"
    "<td style = \"text-align: left;\">α</td><td style = \"text-align: right;\">12</td></tr>"
    "<tr class = \"dataRow\"><td class = \"rowLabel\" style = \"font-weight: bold; text-align: right;\">2</td>"
    "<td style = \"text-align: left;\">a|b</td><td style = \"text-align: right;\">30</td></tr>"
    "<tr class = \"dataRow\"><td class = \"rowLabel\" style = \"font-weight: bold; text-align: right;\">3</td>"
    "<td style = \"text-align: left;\">x &lt; y &amp; β</td>"
    "<td style = \"font-style: italic; text-align: right;\">missing</td></tr>" END "</div>";

static const char julia_pretty[] =
    "<table>\n  <thead>\n    <tr class = \"columnLabelRow\">\n"
    "      <th style = \"font-weight: bold; text-align: right;\">item</th>\n"
    "      <th style = \"font-weight: bold; text-align: right;\">n</th>\n    </tr>\n"
    "    <tr class = \"columnLabelRow\">\n      <th style = \"text-align: right;\">String</th>\n"
    "      <th style = \"text-align: right;\">Int64?</th>\n    </tr>\n  </thead>\n  <tbody>\n"
    "    <tr class = \"dataRow\">\n      <td style = \"text-align: right;\">α</td>\n"
    "      <td style = \"text-align: right;\">12</td>\n    </tr>\n"
    "    <tr class = \"dataRow\">\n      <td style = \"text-align: right;\">a|b</td>\n"
    "      <td style = \"text-align: right;\">30</td>\n    </tr>\n"
    "    <tr class = \"dataRow\">\n      <td style = \"text-align: right;\">x &lt; y &amp; β</td>\n"
    "      <td style = \"text-align: right;\">missing</td>\n    </tr>\n  </tbody>\n</table>\n";

static void julia(void)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    g_autoptr(yyjson_doc) source = yyjson_mut_val_imut_copy(yyjson_mut_str(doc, julia_frame), NULL);
    yyjson_val *value = yyjson_doc_get_root(source);
    g_autoptr(IocTable) t = ioc_table_html(value);
    g_assert_cmpstr(yyjson_get_str(value), ==, julia_frame);
    g_clear_pointer(&source, yyjson_doc_free);
    check(t, 3, 3, (const char *[]){ "Row", "item\nString", "n\nInt64?", "1", "α", "12", "2", "a|b", "30",
                                     "3", "x < y & β", "missing" });
    g_assert_false(t->row_headers);
    g_assert_cmpstr(t->caption, ==, "3×2 DataFrame");
    g_assert_null(t->footer);

    g_autoptr(GString) s = g_string_new(julia_frame);
    g_string_replace(s, "item", " &lt;b&gt; &amp; ", 1);
    g_string_replace(s, "α", "  &quot;α&apos;  &amp;lt;\t\n ", 1);
    yyjson_mut_val *a = yyjson_mut_arr(doc);
    const char *cut = strstr(s->str, "&quot;") + 3;
    yyjson_mut_arr_add_strn(doc, a, s->str, cut - s->str);
    yyjson_mut_arr_add_str(doc, a, cut);
    g_autoptr(IocTable) split = decode(a);
    g_assert_nonnull(split);
    g_assert_cmpstr(split->titles[1], ==, " <b> & \nString");
    g_assert_cmpstr(split->cells[1].text, ==, "  \"α'  &lt;\t\n ");

    g_string_assign(s, julia_frame);
    g_string_replace(s, "α", "missing", 1);
    g_string_replace(s, "Int64", "Float64", 0);
    g_string_replace(s, ">12<", ">12.0<", 1);
    g_string_replace(s, ">30<", ">30.0<", 1);
    g_autoptr(IocTable) floats = html(s->str);
    g_assert_nonnull(floats);
    g_assert_cmpstr(floats->titles[2], ==, "n\nFloat64?");
    g_assert_cmpstr(floats->cells[1].text, ==, "missing");
    g_assert_cmpstr(floats->cells[2].text, ==, "12.0");
    g_autofree char *pad = g_strnfill(1023, 'x');
    g_string_replace(s, "a|b", pad, 1);
    g_string_replace(s, "xxx</td>", "xxx&amp;</td>", 1);
    g_autoptr(IocTable) full = html(s->str);
    g_assert_nonnull(full);
    g_assert_cmpuint(strlen(full->cells[4].text), ==, 1024);
    g_string_replace(s, "xxx&amp;", "xxxx&amp;", 1);
    g_assert_null(html(s->str));
}

static void pretty(void)
{
    g_autoptr(IocTable) t = html(julia_pretty);
    check(t, 3, 2, (const char *[]){ "item\nString", "n\nInt64?", "α", "12", "a|b", "30", "x < y & β", "missing" });
    g_assert_false(t->row_headers);
    g_assert_null(t->caption);
    g_assert_null(t->footer);
}

static void julia_variants(void)
{
    const char *frame[][2] = {
        { "3×2 DataFrame", "02×9 SubDataFrame" },
        { "<table class = \"data-frame\" style = \"margin-bottom: 6px;\">", "<table class='sample'>" },
        { ">Row</th>", ">Index</th>" }, { "item", "n" }, { "Union{Missing, Int64}", "Float64" },
        { ">String</th>", ">Int64</th>" }, { "Int64?", "Int64" }, { ">1</td>", ">3</td>" },
        { ">2</td>", ">02</td>" }, { "rowLabel", "continuationRow" }, { "missing", "text" },
        { "font-style: italic; ", "" }, { "left;\">α", "right;\"><span>&vellip;&#x27;&nbsp;</span>" }
    };
    g_autoptr(IocTable) changed = variant(julia_frame, frame, G_N_ELEMENTS(frame));
    check(changed, 3, 3, (const char *[]){ "Index", "n\nInt64", "n\nInt64", "3", "⋮'\u00a0", "12",
        "02", "a|b", "30", "3", "x < y & β", "text" });
    g_assert_false(changed->row_headers);
    g_assert_cmpstr(changed->caption, ==, "02×9 SubDataFrame");

    const char *layout[][2] = {
        { "dataRow", "continuationRow" }, { "columnLabelRow", "dataRow" }, { "font-weight: bold; ", "" },
        { "String", "String…" }, { "Int64?", "" }, { "right;\">α", "left;\">&ctdot;⋮" }
    };
    g_autoptr(IocTable) abbreviated = variant(julia_pretty, layout, G_N_ELEMENTS(layout));
    check(abbreviated, 3, 2, (const char *[]){ "item\nString…", "n", "⋯⋮", "12", "a|b", "30", "x < y & β", "missing" });

    g_autoptr(GString) s = g_string_new(julia_pretty);
    char *types = strstr(strstr(s->str, "</tr>"), "<tr");
    g_string_erase(s, types - s->str, strstr(types, "</thead>") - types);
    g_autoptr(IocTable) single = html(s->str);
    check(single, 3, 2, (const char *[]){ "item", "n", "α", "12", "a|b", "30", "x < y & β", "missing" });
}

static void julia_reject(void)
{
    const char *frame[][2] = {
        { "clear: both;", "display: none;" }, { "overflow-x: scroll;", "overflow-x: hidden;" },
        { "title = \"String\"", "title = \"String\" hidden" }, { "<td style = \"text-align: right;\">12</td>", "" },
        { "12</td>", "12</td><td style = \"text-align: right;\">13</td>" }, { "</table></div>", "</table>" }
    };
    reject_changes(julia_frame, frame, G_N_ELEMENTS(frame));
    const char *pretty_changes[][2] = {
        { "<table>", "<table hidden>" }, { "<td style", "<td colspan=2 style" }, { "α", "<img src=x>" },
        { "</table>", "</table></div>" }, { "</table>", "</table>" ONE }
    };
    reject_changes(julia_pretty, pretty_changes, G_N_ELEMENTS(pretty_changes));
}

static void omissions(void)
{
    g_autoptr(yyjson_doc) doc = yyjson_read_file("tests/fixtures/tables.ipynb", YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_autoptr(IocTable) py = ioc_table_html(fixture(doc, "py-schema-long"));
    g_autoptr(IocTable) r = ioc_table_html(fixture(doc, "r-long"));
    g_clear_pointer(&doc, yyjson_doc_free);
    check(py, 11, 2, (const char *[]){ "", "n", "0", "0", "1", "1", "2", "2", "3", "3", "4", "4", "...", "...",
        "60", "60", "61", "61", "62", "62", "63", "63", "64", "64" });
    g_assert_cmpstr(py->footer, ==, "65 rows × 1 columns");
    g_assert_nonnull(r);
    g_assert_cmpstr(r->caption, ==, "A data.frame: 65 × 1");
    g_assert_cmpuint(r->rows, ==, 61);
    g_assert_cmpuint(r->columns, ==, 1);
    g_assert_cmpstr(r->cells[0].text, ==, " 0");
    g_assert_cmpstr(r->cells[29].text, ==, "29");
    g_assert_cmpstr(r->cells[30].text, ==, "⋮");
    g_assert_cmpstr(r->cells[31].text, ==, "35");
    g_assert_cmpstr(r->cells[60].text, ==, "64");
}

static void fragments(void)
{
    g_autoptr(IocTable) t = html("\n<DiV class='survey'><TaBlE CLASS='measurements' border=1>"
        "<Caption>  Sample&nbsp;&amp;lt;\t</Caption>"
        "<tHead><TR><TH>id</TH><th scope=col class='a'>rate</th><th class='b' scope=col>rate</th></TR>"
        "<tr><td></td><td>µs</td><td>µs</td></tr></tHead>"
        "<Tr><Th>north</Th><TD rowspan='1' colspan=1> a<strong>b</strong> <em>c</em><Br>d </TD>"
        "<td><b>2</b><br/><i>3</i></td></Tr>"
        "<tr><th>north</th><td>x<span style=white-space:pre-wrap>  y</span>z</td><td></td></tr>"
        "</TABLE><p>\tTotals &amp; notes&nbsp; \n</p></div>\n");
    check(t, 2, 3, (const char *[]){ "id", "rate\nµs", "rate\nµs", "north", " ab c\nd ", "2\n3",
        "north", "x  yz", "" });
    g_assert_true(t->row_headers);
    g_assert_cmpstr(t->caption, ==, "  Sample\u00a0&lt;\t");
    g_assert_cmpstr(t->footer, ==, "\tTotals & notes\u00a0 \n");

    g_autoptr(IocTable) direct = html("<table><tr><th>key</th><td>1</td></tr>"
                                      "<tr><th>⋮</th><td>...</td></tr></table>");
    check(direct, 2, 2, (const char *[]){ "Column 1", "Column 2", "key", "1", "⋮", "..." });
    g_assert_true(direct->row_headers);

    /* HTML permits a cell end tag to be omitted at the end of a row. */
    g_autoptr(IocTable) implied = html(BODY "<tr><td>ok</td></tr><tr><td>x</tr>" END);
    check(implied, 2, 1, (const char *[]){ "Column 1", "ok", "x" });
}

static void references(void)
{
    g_autoptr(IocTable) t = html("<table><thead><tr><th>&nbsp;&amp;nbsp;</th></tr></thead>"
        "<tr><td>&#65;&#x27;&quot;&apos;&lt;&gt;&amp;&#x3b2;</td></tr>"
        "<tr><td> &nbsp;&nbsp;&#160;\u00a0 </td></tr>"
        "<tr><td>&amp;lt; &#38;nbsp; &amp;#65; &amp;unknown;</td></tr>"
        "<tr><td>&hellip;…&vellip;&ctdot;...</td></tr><tr><td>&</td></tr></table>");
    check(t, 5, 1, (const char *[]){ "\u00a0&nbsp;", "A'\"'<>&β", " \u00a0\u00a0\u00a0\u00a0 ",
        "&lt; &nbsp; &#65; &unknown;", "……⋮⋯...", "&" });
    g_assert_false(t->row_headers);
}

static void literals(void)
{
    g_autoptr(IocTable) t = html("<table class=\"dataframe\"><caption>A data.frame: 65 × 2</caption>"
        "<thead><tr><th></th><th scope=col>a</th><th scope=col>b</th></tr></thead><tbody>"
        "<tr><th scope=row>α</th><td><span style=white-space:pre-wrap>  &lt;b&gt; &amp; β\t </span></td>"
        "<td>line\nbreak</td></tr><tr><th scope=row>⋮</th><td>⋮</td><td>⋮</td></tr>"
        "<tr><th scope=row>α</th><td>&amp;lt;\\n</td><td></td></tr>" END);
    check(t, 3, 3, (const char *[]){ "", "a", "b", "α", "  <b> & β\t ", "line\nbreak",
        "⋮", "⋮", "⋮", "α", "&lt;\\n", "" });
    g_assert_true(t->row_headers);
    g_assert_cmpstr(t->caption, ==, "A data.frame: 65 × 2");
    g_autoptr(IocTable) named = html(BODY "<tr><th scope=row>left</th><td>1</td></tr>" END);
    check(named, 1, 2, (const char *[]){ "Column 1", "Column 2", "left", "1" });
    g_assert_true(named->row_headers);
    g_autoptr(IocTable) empty = html("<table><thead><tr><th scope=col>x</th></tr></thead><tbody>" END);
    check(empty, 0, 1, (const char *[]){ "x" });
}

static void reject_fragment(const char *input)
{
    g_autoptr(IocTable) t = html(input);
    if (t) {
        g_autofree char *escaped = g_strescape(input, NULL);
        g_test_message("Accepted fragment: %s", escaped);
    }
    g_assert_null(t);
}

static void reject(void)
{
    const char *bad[] = {
        "", "42", "<pre>table</pre>", ONE ONE, ONE "<script>x</script>", "<!DOCTYPE html>" ONE,
        "<!--hidden-->" ONE, "prefix" ONE, ONE "tail", BODY END, BODY "<tr></tr>" END,
        BODY "<tr><td>a</td><td>b</td></tr><tr><td>c</td></tr>" END,
        BODY "<tr><td>1</td></tr></tbody>", "<table><tr><td>1</td></tr>",
        "<table><tr><td title='</table>'>1</td></tr>", "<table>lost<tr><td>x</td></tr></table>",
        "<table><tr><td>x</td></tr><tr><td>y</td><td>z</td></tr></table>",
        BODY "<tr><td rowspan=2>1</td></tr>" END, BODY "<tr><td COLSPAN='2'>1</td></tr>" END,
        BODY "<tr onclick=run()><td>x</td></tr>" END, BODY "<tr><td hidden>1</td></tr>" END,
        BODY "<tr><td>" ONE "</td></tr>" END, "<div onMouseOver='run()'>" ONE "</div>",
        "<div style='visibility: hidden'>" ONE "</div>", "<div><style>td { display: none }</style>" ONE "</div>",
        "<table><caption><script>x</script></caption><tr><td>1</td></tr></table>",
        "<table><thead><tr><th scope=col>x</th></tr></thead><tbody><tr><th scope=row>1</th><td>y</td></tr>" END,
        BODY "<tr><th scope=row>x</th><td>1</td></tr><tr><td>y</td><td>2</td></tr>" END,
        "<table><thead><tr><th scope=col>x</th></tr><tr><th scope=col>t</th></tr>"
        "<tr><th scope=col>z</th></tr></thead><tbody>" END
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++)
        reject_fragment(bad[i]);
    const char *fields[] = {
        "&lt", "&unknown;", "&#0;", "&#13;", "&#x1b;", "&#xd800;", "&#x110000;",
        "\x1b[31m", "\r", "\r\n", "\xc2\x80", "\xff", "<script>x</script>",
        "<img src=file:///x>", "<a href=https://example.org>x</a>", "<iframe src=x></iframe>",
        "<span style=display:none>x</span>", "<em style='DISPLAY: none'>x</em>",
        "<b OnClick='run()'>x</b>", "<span style='background-image: url(file:///x)'>x</span>"
    };
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++) {
        g_autofree char *s = g_strconcat(BODY "<tr><td>", fields[i], "</td></tr>" END, NULL);
        reject_fragment(s);
    }
}

static void parts(void)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    g_assert_null(ioc_table_html(NULL));
    g_assert_null(decode(yyjson_mut_obj(doc)));
    g_assert_null(decode(yyjson_mut_strn(doc, ONE "\0x", sizeof(ONE) + 1)));
    static const char nul[] = BODY "<tr><td>x\0y</td></tr>" END;
    g_assert_null(decode(yyjson_mut_strn(doc, nul, sizeof(nul) - 1)));
    yyjson_mut_val *a = yyjson_mut_arr(doc);
    yyjson_mut_arr_add_str(doc, a, BODY "<tr><td>");
    yyjson_mut_arr_add_strn(doc, a, "x\0y", 3);
    yyjson_mut_arr_add_str(doc, a, "</td></tr>" END);
    g_assert_null(decode(a));
    a = yyjson_mut_arr(doc);
    yyjson_mut_arr_add_str(doc, a, BODY "<tr><t");
    yyjson_mut_arr_add_str(doc, a, "d>&am");
    yyjson_mut_arr_add_str(doc, a, "p;</td></tr>" END);
    g_autoptr(IocTable) split = decode(a);
    check(split, 1, 1, (const char *[]){ "Column 1", "&" });
    yyjson_mut_arr_add_null(doc, a);
    g_assert_null(decode(a));
    a = yyjson_mut_arr(doc);
    yyjson_mut_arr_add_str(doc, a, ONE);
    for (guint i = 1; i < 1024; i++)
        yyjson_mut_arr_add_str(doc, a, "");
    g_autoptr(IocTable) full = decode(a);
    g_assert_nonnull(full);
    yyjson_mut_arr_add_str(doc, a, "");
    g_assert_null(decode(a));
    g_autofree char *pad = g_strnfill(32768 - strlen(ONE), ' ');
    a = yyjson_mut_arr(doc);
    yyjson_mut_arr_add_str(doc, a, ONE);
    yyjson_mut_arr_add_str(doc, a, pad);
    g_autoptr(IocTable) limit = decode(a);
    g_assert_nonnull(limit);
    yyjson_mut_arr_add_str(doc, a, " ");
    g_assert_null(decode(a));
}

static void limits(void)
{
    g_autofree char *prefix = g_strnfill(1021, 'x');
    g_autofree char *field = g_strconcat(prefix, "&β", NULL);
    g_autofree char *full = g_strdup_printf("<div><table><caption>%s&amp;β</caption>"
        "<thead><tr><th>%s&amp;β</th></tr></thead><tbody><tr><td>%s<b>&amp;</b>β</td></tr>" END
        "<p>%s&amp;β</p></div>", prefix, prefix, prefix, prefix);
    g_autoptr(IocTable) t = html(full);
    check(t, 1, 1, (const char *[]){ field, field });
    g_assert_cmpstr(t->caption, ==, field);
    g_assert_cmpstr(t->footer, ==, field);
    const char *over[][2] = {
        { "β</caption>", "βx</caption>" }, { "β</th>", "βx</th>" },
        { "β</td>", "βx</td>" }, { "β</p>", "βx</p>" }
    };
    reject_changes(full, over, G_N_ELEMENTS(over));

    g_autoptr(GString) s = g_string_new(NULL);
    const guint shapes[][3] = { { 64, 1, 1 }, { 65, 1, 0 }, { 2, 16, 1 }, { 2, 17, 0 }, { 16, 16, 1 }, { 17, 16, 0 } };
    for (guint i = 0; i < G_N_ELEMENTS(shapes); i++) {
        g_string_assign(s, "<table><thead><tr>");
        for (guint c = 0; c < shapes[i][1]; c++)
            g_string_append(s, "<th scope=col>x</th>");
        g_string_append(s, "</tr></thead><tbody>");
        for (guint r = 1; r < shapes[i][0]; r++) {
            g_string_append(s, "<tr>");
            for (guint c = 0; c < shapes[i][1]; c++)
                g_string_append(s, "<td></td>");
            g_string_append(s, "</tr>");
        }
        g_string_append(s, END);
        g_autoptr(IocTable) grid = html(s->str);
        g_assert_cmpuint(grid != NULL, ==, shapes[i][2]);
    }
}

static GPtrArray *document(const char *s)
{
    g_autoptr(yyjson_mut_doc) d = yyjson_mut_doc_new(NULL);
    g_autoptr(yyjson_doc) input = yyjson_mut_val_imut_copy(yyjson_mut_str(d, s), NULL);
    return ioc_html_parse(yyjson_doc_get_root(input));
}

static void blocks(void)
{
    g_autoptr(GPtrArray) doc = document("<article><h2>α</h2><p>β <em><b>&lt;x&gt;</b></em></p>"
        "<ol><li>One<li>Two</ol><pre>  a\t&amp;b\n</pre>"
        "<p>$$x^2$$</p><p>\\[x + y\\]</p><p><code>$$not math$$</code></p>"
        "<p>$$a$$ or $$b$$</p><p>Price $5</p></article>");
    g_assert_nonnull(doc);
    g_assert_cmpuint(doc->len, ==, 10);
    IocHtmlBlock *title = doc->pdata[0], *note = doc->pdata[1];
    g_assert_cmpint(title->kind, ==, IOC_HEADING);
    g_assert_cmpuint(title->number, ==, 2);
    g_assert_cmpstr(note->text, ==, "β <x>");
    IocHtmlRun run = g_array_index(note->runs, IocHtmlRun, 0);
    g_assert_cmpuint(run.start, ==, 3);
    g_assert_cmpuint(run.end, ==, 6);
    g_assert_cmpuint(run.style, ==, IOC_BOLD | IOC_ITALIC);
    for (guint i = 2; i < 4; i++) {
        IocHtmlBlock *item = doc->pdata[i];
        g_assert_cmpint(item->kind, ==, IOC_ITEM);
        g_assert_cmpuint(item->number, ==, i - 1);
    }
    IocHtmlBlock *pre = doc->pdata[4];
    g_assert_cmpstr(pre->text, ==, "  a\t&b\n");
    for (guint i = 5; i < doc->len; i++) {
        IocHtmlBlock *block = doc->pdata[i];
        g_assert_cmpint(block->kind, ==, i < 7 ? IOC_FORMULA : IOC_PROSE);
    }
    g_assert_null(ioc_html_table(doc));
}

static void layout(void)
{
    g_autoptr(GPtrArray) doc = document(BODY "<tr><td rowspan=2>X<td colspan=2>Y<tr><td>1<td>2" END);
    g_assert_nonnull(doc);
    g_assert_cmpuint(doc->len, ==, 5);
    IocHtmlBlock *grid = doc->pdata[0], *x = doc->pdata[1], *y = doc->pdata[2], *one = doc->pdata[3];
    g_assert_cmpuint(grid->width, ==, 3);
    g_assert_cmpuint(grid->height, ==, 2);
    g_assert_cmpuint(x->height, ==, 2);
    g_assert_cmpuint(y->width, ==, 2);
    g_assert_cmpuint(one->column, ==, 1);
    g_assert_null(ioc_html_table(doc));
    const char *rich[] = { ONE ONE, "<p>prose</p><p>more</p>" ONE,
        BODY "<tr><td>10<sup>3</sup></td></tr>" END, BODY "<tr><th>x<sub>1</sub></th></tr>" END,
        BODY "<tr><td><del>old</del>new</td></tr>" END,
        BODY "<tr><th><i>m</i></th><th>m</th></tr><tr><td>1</td><td>2</td></tr>" END };
    for (guint i = 0; i < G_N_ELEMENTS(rich); i++) {
        g_autoptr(GPtrArray) blocks = document(rich[i]);
        g_assert_nonnull(blocks);
        g_assert_null(ioc_html_table(blocks));
    }
}

static void unsafe(void)
{
    const char *bad[] = {
        "<p>note</p><img src='file:///x'>", "<p>note</p><script>run()</script>", "<link rel=stylesheet>",
        "<p hidden>lost</p>", "<p style='display&#58;none'>lost</p>", "<p oncopy=run()>text</p>",
        "<p class=x class=y>ambiguous</p>", "<style>@import 'x';</style>" ONE,
        "<style>td{color:transparent}</style>" ONE, "<style>td{white-space:normal;opacity:0}</style>" ONE,
        "<p><svg><text>svg</text></svg></p>", "<p><a href='https://example.org'>link</a></p>",
        "<p>ok</p><template>no</template>", "<p>ok</p><!-- comment -->", "<p>&#0;</p>",
        "<p><b>unclosed</p>", "<p><em>bad</b></p>", "<p>safe</p><div>", ONE "<", ONE "</div>",
        BODY "<tr><td>" ONE "</td></tr>" END, "<table>lost<tr><td>1</td></tr></table>",
        "<table><tr><td>1</td></tr>", "<table><tr><td>1</td></tr><tr><td>2</td><td>3</td></tr></table>",
        BODY "<tr><td rowspan=2>x</td></tr>" END, BODY "<tr><td colspan=0>x</td></tr>" END,
        BODY "<tr><td colspan=17>x</td></tr>" END, BODY "<tr><td colspan=2x>x</td></tr>" END,
        BODY "<tr><td>1<td rowspan=2>2<tr><td colspan=2>3" END,
        "<table><thead><tr><th rowspan=2>a<th>b</thead><tbody><tr><td>c" END,
        BODY "<tr><td colspan=16 rowspan=17>x</td></tr>" END,
        "<p><span style='font-size:0'>hidden</span></p>"
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GPtrArray) blocks = document(bad[i]);
        if (blocks)
            g_test_message("Accepted: %s", bad[i]);
        g_assert_null(blocks);
    }
}

static void budgets(void)
{
    g_autoptr(GString) s = g_string_new(NULL);
    for (guint i = 0; i < 25; i++)
        g_string_append(s, "<div>");
    g_string_append(s, ONE);
    for (guint i = 0; i < 25; i++)
        g_string_append(s, "</div>");
    g_assert_null(document(s->str));
    g_string_assign(s, "<p>");
    for (guint i = 0; i < 1024; i++)
        g_string_append(s, "<br>");
    g_string_append(s, "</p>");
    g_assert_null(document(s->str));
    g_string_truncate(s, 0);
    for (guint i = 0; i < 128; i++)
        g_string_append(s, "<p>x</p>");
    g_autoptr(GPtrArray) full = document(s->str);
    g_assert_nonnull(full);
    g_string_append(s, "<p>y</p>");
    g_assert_null(document(s->str));
    g_string_truncate(s, 0);
    for (guint i = 0; i < 17; i++)
        g_string_append(s, "<p>$$x$$</p>");
    g_assert_null(document(s->str));
    g_autofree char *spaces = g_strnfill(8193, ' ');
    g_autofree char *css = g_strconcat("<style>", spaces, "td {text-align:left;}</style>", ONE, NULL);
    g_assert_null(document(css));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/table/html/captures", captures);
    g_test_add_func("/table/html/pandas", pandas);
    g_test_add_func("/table/html/polars", polars);
    g_test_add_func("/table/html/polars-omissions", polars_omissions);
    g_test_add_func("/table/html/polars-variants", polars_variants);
    g_test_add_func("/table/html/polars-reject", polars_reject);
    g_test_add_func("/table/html/polars-limits", polars_limits);
    g_test_add_func("/table/html/julia", julia);
    g_test_add_func("/table/html/pretty", pretty);
    g_test_add_func("/table/html/julia-variants", julia_variants);
    g_test_add_func("/table/html/julia-reject", julia_reject);
    g_test_add_func("/table/html/omissions", omissions);
    g_test_add_func("/table/html/fragments", fragments);
    g_test_add_func("/table/html/references", references);
    g_test_add_func("/table/html/literals", literals);
    g_test_add_func("/table/html/reject", reject);
    g_test_add_func("/table/html/parts", parts);
    g_test_add_func("/table/html/limits", limits);
    g_test_add_func("/html/blocks", blocks);
    g_test_add_func("/html/layout", layout);
    g_test_add_func("/html/unsafe", unsafe);
    g_test_add_func("/html/budgets", budgets);
    return g_test_run();
}
