#include "table-actions.h"
#include "nbjson.h"

#include <string.h>

static void columns(void)
{
    IocTableCell cells[] = {
        {NULL, IOC_TABLE_NULL}, {"true", IOC_TABLE_BOOL}, {"2", IOC_TABLE_NUMBER}, {0},
        {"é", IOC_TABLE_TEXT}, {NULL, IOC_TABLE_NULL}, {"2", IOC_TABLE_TEXT}, {0},
        {"z", IOC_TABLE_TEXT}, {"false", IOC_TABLE_BOOL}, {NULL, IOC_TABLE_NULL}, {0}
    };
    IocTable table = { .rows = 3, .columns = 4, .cells = cells };
    g_assert_true(ioc_table_sortable(&table, 0));
    g_assert_true(ioc_table_sortable(&table, 1));
    g_assert_false(ioc_table_sortable(&table, 2));
    g_assert_false(ioc_table_sortable(&table, 3));
    g_assert_false(ioc_table_sortable(&table, 4));
    g_assert_cmpint(ioc_table_compare(&cells[8], &cells[4]), <, 0);
    g_assert_cmpint(ioc_table_compare(&cells[9], &cells[1]), <, 0);
    g_assert_cmpint(ioc_table_compare(&cells[2], &cells[6]), ==, 0);
    g_assert_cmpint(ioc_table_compare(&cells[0], &cells[4]), >, 0);
    g_assert_cmpint(ioc_table_compare(&cells[1], &cells[5]), <, 0);
    g_assert_cmpint(ioc_table_compare(&cells[0], &cells[5]), ==, 0);

    table.kind = IOC_TABLE_CSV;
    cells[4].text = "10";
    cells[8].text = "2";
    g_assert_true(ioc_table_sortable(&table, 0));
    g_assert_cmpint(ioc_table_compare(&cells[4], &cells[8]), <, 0);
    table.kind = IOC_TABLE_HTML;
    g_assert_false(ioc_table_sortable(&table, 0));
}

static void numbers(void)
{
    char *ordered[] = {
        "-1e400", "-10", "-2.001", "-2", "-1e-400", "0", "0.01e-2147483648", "1e-400",
        "0.00123", "1.23001E-3", "1", "1.00000000000000000001", "1.00000000000000000002",
        "9.99", "10", "9007199254740992", "9007199254740993", "1e400", "99e2147483647"
    };
    IocTableCell cells[G_N_ELEMENTS(ordered)];
    for (guint i = 0; i < G_N_ELEMENTS(cells); i++)
        cells[i] = (IocTableCell){ordered[i], IOC_TABLE_NUMBER};
    IocTable table = { .rows = G_N_ELEMENTS(cells), .columns = 1, .cells = cells };
    g_assert_true(ioc_table_sortable(&table, 0));
    for (guint i = 0; i < table.rows; i++) {
        for (guint j = 0; j < table.rows; j++)
            g_assert_cmpint(ioc_table_compare(&cells[i], &cells[j]), ==, (i > j) - (i < j));
    }

    char *equal[][2] = {
        {"-0", "0.000E-99"}, {"-0.1200E+2", "-12"}, {"0.0012300e+0004", "12.3"},
        {"1e400", "1000E397"}, {"9007199254740993", "9.007199254740993E15"}
    };
    for (guint i = 0; i < G_N_ELEMENTS(equal); i++) {
        IocTableCell a = {equal[i][0], IOC_TABLE_NUMBER}, b = {equal[i][1], IOC_TABLE_NUMBER};
        g_assert_cmpint(ioc_table_compare(&a, &b), ==, 0);
        g_assert_cmpint(ioc_table_compare(&b, &a), ==, 0);
    }
}

static void rejected_numbers(void)
{
    char *invalid[] = {
        "", "-", "01", ".1", "1.", "1e", "1E+", "1e 2", "1e2x", "NaN", "1e2147483648",
        "0e-2147483649", "1e999999999999999999999999999999999999999"
    };
    IocTableCell cells[] = {{"-0.1200E+2", IOC_TABLE_NUMBER}, {NULL, IOC_TABLE_NUMBER}};
    IocTable table = { .rows = 2, .columns = 1, .cells = cells };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        cells[1].text = invalid[i];
        g_assert_false(ioc_table_sortable(&table, 0));
    }
    const guint rows[] = {1, 0};
    g_autofree char *copy = ioc_table_delimited(&table, rows, 2, 0, 0, ',');
    g_assert_cmpstr(copy, ==, "1e999999999999999999999999999999999999999\n-0.1200E+2");
}

static void delimited(void)
{
    IocTableCell cells[] = {
        {"skip", IOC_TABLE_TEXT}, {"a,b", IOC_TABLE_TEXT}, {"x\ty", IOC_TABLE_TEXT},
        {"a\"b", IOC_TABLE_TEXT}, {"=1+2", IOC_TABLE_TEXT}, {"skip", IOC_TABLE_TEXT},
        {"skip", IOC_TABLE_TEXT}, {NULL, IOC_TABLE_NULL}, {"", IOC_TABLE_TEXT},
        {" α\r\nβ ", IOC_TABLE_TEXT}, {"true", IOC_TABLE_BOOL}, {"skip", IOC_TABLE_TEXT}
    };
    IocTable table = { .rows = 2, .columns = 6, .cells = cells };
    const guint rows[] = {1, 0, 1};
    g_autofree char *csv = ioc_table_delimited(&table, rows, 3, 1, 4, ',');
    g_assert_cmpstr(csv, ==, ",\"\",\" α\r\nβ \",true\n\"a,b\",x\ty,\"a\"\"b\",=1+2\n,\"\",\" α\r\nβ \",true");
    g_autofree char *tsv = ioc_table_delimited(&table, rows, 2, 1, 4, '\t');
    g_assert_cmpstr(tsv, ==, "\t\"\"\t\" α\r\nβ \"\ttrue\na,b\t\"x\ty\"\t\"a\"\"b\"\t=1+2");
    g_autofree char *empty = ioc_table_delimited(&table, rows, 1, 1, 1, ',');
    g_assert_cmpstr(empty, ==, "\n");
    g_autofree char *last_null = ioc_table_delimited(&table, rows + 1, 2, 1, 1, '\t');
    g_assert_cmpstr(last_null, ==, "a,b\n\n");
}

static void csv_roundtrip(void)
{
    IocTableCell cells[] = {{"", IOC_TABLE_TEXT}, {"\xef\xbb\xbf" "A", IOC_TABLE_TEXT}, {NULL, IOC_TABLE_NULL}};
    IocTable table = { .rows = 3, .columns = 1, .cells = cells };
    const guint rows[] = {1, 0, 1, 2, 2};
    g_autofree char *csv = ioc_table_delimited(&table, rows, G_N_ELEMENTS(rows), 0, 0, ',');
    g_assert_cmpstr(csv, ==, "\"\xef\xbb\xbf" "A\"\n\"\"\n\xef\xbb\xbf" "A\n\n\n");

    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *data = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, data, "text/csv", csv);
    g_autoptr(yyjson_doc) input = yyjson_mut_val_imut_copy(data, NULL);
    g_autoptr(IocTable) copy = ioc_table_parse(yyjson_doc_get_root(input), IOC_TABLE_CSV);
    g_assert_nonnull(copy);
    g_assert_cmpuint(copy->rows, ==, G_N_ELEMENTS(rows));
    g_assert_cmpuint(copy->columns, ==, 1);
    for (guint i = 0; i < copy->rows; i++)
        g_assert_cmpstr(copy->cells[i].text, ==, cells[rows[i]].text ? cells[rows[i]].text : "");
}

static void bounds(void)
{
    IocTableCell cells[] = {{"a", IOC_TABLE_TEXT}, {"b", IOC_TABLE_TEXT}};
    IocTable table = { .rows = 1, .columns = 2, .cells = cells };
    const guint rows[] = {0, 1};
    g_assert_false(ioc_table_sortable(NULL, 0));
    g_assert_null(ioc_table_delimited(NULL, rows, 1, 0, 1, ','));
    g_assert_null(ioc_table_delimited(&table, NULL, 1, 0, 1, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 0, 0, 1, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 2, 0, 1, ','));
    g_assert_null(ioc_table_delimited(&table, rows, G_MAXUINT, 0, 1, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 1, 0, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 0, 2, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 0, G_MAXUINT, ','));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 0, 1, ';'));
    table.rows = 0;
    g_assert_false(ioc_table_sortable(&table, 0));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 0, 1, ','));
    table.rows = IOC_TABLE_MAX_ROWS;
    table.columns = IOC_TABLE_MAX_COLUMNS;
    g_assert_false(ioc_table_sortable(&table, 0));
    g_assert_null(ioc_table_delimited(&table, rows, 1, 0, 1, ','));
}

static void copy_limit(void)
{
    g_autofree char *text = g_strnfill(IOC_TABLE_MAX_BYTES / 64 - 1, 'x');
    IocTableCell cells[] = {{text, IOC_TABLE_TEXT}, {text + 1, IOC_TABLE_TEXT}, {NULL, IOC_TABLE_NULL}};
    IocTable table = { .rows = 3, .columns = 1, .cells = cells };
    guint rows[65] = {[63] = 1, [64] = 2};
    g_autofree char *full = ioc_table_delimited(&table, rows, 65, 0, 0, ',');
    g_assert_nonnull(full);
    g_assert_cmpuint(strlen(full), ==, IOC_TABLE_MAX_BYTES);
    g_assert_true(g_str_has_suffix(full, "\n\n"));
    rows[63] = 0;
    g_assert_null(ioc_table_delimited(&table, rows, 65, 0, 0, ','));
    cells[2] = (IocTableCell){"x", IOC_TABLE_TEXT};
    g_assert_null(ioc_table_delimited(&table, rows, 65, 0, 0, ','));
    text[0] = '"';
    g_assert_null(ioc_table_delimited(&table, rows, 64, 0, 0, '\t'));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/table-actions/columns", columns);
    g_test_add_func("/table-actions/numbers", numbers);
    g_test_add_func("/table-actions/rejected-numbers", rejected_numbers);
    g_test_add_func("/table-actions/delimited", delimited);
    g_test_add_func("/table-actions/csv-roundtrip", csv_roundtrip);
    g_test_add_func("/table-actions/bounds", bounds);
    g_test_add_func("/table-actions/copy-limit", copy_limit);
    return g_test_run();
}
