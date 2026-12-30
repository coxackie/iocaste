#include "table.h"
#include "nbjson.h"

#include <string.h>

#define FIELD(name, type) "{\"name\":" name ",\"type\":\"" type "\"}"
#define X FIELD("\"x\"", "any")
#define RESOURCE(fields, rows) "{\"schema\":{\"fields\":[" fields "]},\"data\":[" rows "]}"
#define ONE(value) RESOURCE(X, "{\"x\":" value "}")

static IocTable *parse(const char *bundle, IocTableKind kind)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(bundle, strlen(bundle), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(doc);
    return ioc_table_parse(yyjson_doc_get_root(doc), kind);
}

static IocTable *resource(const char *json)
{
    g_autofree char *bundle = g_strconcat("{\"" IOC_TABLE_MIME "\":", json, "}", NULL);
    return parse(bundle, IOC_TABLE_RESOURCE);
}

static IocTable *csv(const char *json)
{
    g_autofree char *bundle = g_strconcat("{\"text/csv\":", json, "}", NULL);
    return parse(bundle, IOC_TABLE_CSV);
}

static void cell(const IocTable *table, guint row, guint column, IocTableType type, const char *text)
{
    g_assert_nonnull(table);
    g_assert_cmpuint(row, <, table->rows);
    g_assert_cmpuint(column, <, table->columns);
    const IocTableCell *v = ioc_table_cell(table, row, column);
    g_assert_cmpint(v->type, ==, type);
    g_assert_cmpstr(v->text, ==, text);
}

static void saved(void)
{
    g_autoptr(yyjson_doc) doc = yyjson_read_file("tests/fixtures/tables.ipynb", YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_assert_nonnull(doc);
    yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(doc), "cells");
    guint checked = 0;
    size_t i, n;
    yyjson_val *item;
    yyjson_arr_foreach(cells, i, n, item) {
        yyjson_val *id = yyjson_obj_get(item, "id");
        yyjson_val *output = yyjson_arr_get_first(yyjson_obj_get(item, "outputs"));
        yyjson_val *data = yyjson_obj_get(output, "data");
        g_autoptr(IocTable) r = ioc_table_parse(data, IOC_TABLE_RESOURCE);
        g_autoptr(IocTable) c = ioc_table_parse(data, IOC_TABLE_CSV);
        if (yyjson_equals_str(id, "py-schema") || yyjson_equals_str(id, "py-resource")) {
            cell(r, 0, 1, IOC_TABLE_TEXT, "a|b");
            cell(r, 1, 2, IOC_TABLE_NUMBER, "4");
        } else if (yyjson_equals_str(id, "py-schema-types")) {
            cell(r, 0, 1, IOC_TABLE_NUMBER, "9007199254740993");
            cell(r, 0, 2, IOC_TABLE_BOOL, "true");
            cell(r, 0, 3, IOC_TABLE_NUMBER, "1.2345678901");
            cell(r, 0, 4, IOC_TABLE_TEXT, "2026-01-02T00:00:00.000");
            cell(r, 1, 2, IOC_TABLE_NULL, NULL);
            cell(r, 1, 3, IOC_TABLE_NUMBER, "0.0");
        } else if (yyjson_equals_str(id, "py-schema-literals")) {
            cell(r, 0, 1, IOC_TABLE_TEXT, "  a  b  ");
            cell(r, 1, 1, IOC_TABLE_TEXT, "α <b> & β");
            cell(r, 5, 1, IOC_TABLE_TEXT, "");
            cell(r, 6, 1, IOC_TABLE_NULL, NULL);
            cell(r, 7, 1, IOC_TABLE_TEXT, "None");
        } else if (yyjson_equals_str(id, "py-schema-long")) {
            cell(r, 59, 1, IOC_TABLE_NUMBER, "59");
            g_assert_cmpuint(r->rows, ==, 60);
        } else if (yyjson_equals_str(id, "py-schema-duplicate")) {
            g_assert_nonnull(yyjson_obj_get(data, IOC_TABLE_MIME));
            g_assert_null(r);
        } else if (yyjson_equals_str(id, "py-csv")) {
            cell(c, 3, 0, IOC_TABLE_TEXT, "a,b");
            cell(c, 4, 0, IOC_TABLE_TEXT, "line\nbreak");
            cell(c, 5, 0, IOC_TABLE_TEXT, "\"quoted\"");
            cell(c, 6, 0, IOC_TABLE_TEXT, "");
            cell(c, 7, 0, IOC_TABLE_TEXT, "");
            g_assert_cmpuint(c->rows, ==, 9);
        } else if (yyjson_equals_str(id, "jl-csv") || yyjson_equals_str(id, "r-csv")) {
            cell(c, 0, 1, IOC_TABLE_TEXT, "n");
            cell(c, 2, 0, IOC_TABLE_TEXT, "**c**");
            g_assert_cmpuint(c->rows, ==, 3);
        } else {
            g_assert_null(r);
            g_assert_null(c);
            continue;
        }
        checked++;
    }
    g_assert_cmpuint(checked, ==, 9);
}

static void identifiers(void)
{
    g_autoptr(IocTable) table = resource("{\"schema\":{\"fields\":[" FIELD("0", "integer") "," FIELD("-1", "number")
        "," FIELD("\"01\"", "string") "],\"primaryKey\":[0,\"-1\"],\"missingValues\":[]},\"data\":["
        "{\"01\":\" a \",\"-1\":-0.1200E+2,\"0\":-0},{\"0\":-0,\"-1\":1e400,\"01\":null}]}");
    cell(table, 0, 0, IOC_TABLE_NUMBER, "-0");
    cell(table, 0, 1, IOC_TABLE_NUMBER, "-0.1200E+2");
    cell(table, 0, 2, IOC_TABLE_TEXT, " a ");
    cell(table, 1, 1, IOC_TABLE_NUMBER, "1e400");
    g_assert_cmpint(table->kind, ==, IOC_TABLE_RESOURCE);
    g_assert_cmpstr(table->titles[0], ==, "0");
    g_assert_cmpstr(table->titles[1], ==, "-1");
    g_assert_cmpstr(table->titles[2], ==, "01");
    g_autoptr(IocTable) empty = resource(RESOURCE(FIELD("\" x \"", "any") "," X, ""));
    g_assert_nonnull(empty);
    g_assert_cmpuint(empty->rows, ==, 0);
    g_assert_cmpuint(empty->columns, ==, 2);
    g_assert_cmpstr(empty->titles[0], ==, " x ");
    g_autoptr(IocTable) mixed = resource(RESOURCE(X, "{\"x\":false},{\"x\":null},{\"x\":1.00},{\"x\":\"1.00\"}"));
    cell(mixed, 0, 0, IOC_TABLE_BOOL, "false");
    cell(mixed, 1, 0, IOC_TABLE_NULL, NULL);
    cell(mixed, 2, 0, IOC_TABLE_NUMBER, "1.00");
    cell(mixed, 3, 0, IOC_TABLE_TEXT, "1.00");
}

static void annotations(void)
{
    g_autoptr(IocTable) table = resource("{\"schema\":{\"revision\":3,\"fields\":["
        "{\"unit\":\"µs\",\"name\":\"x\",\"title\":\"Duration\",\"type\":\"number\",\"estimated\":false}],"
        "\"description\":\"Line 1\\nLine 2\",\"note\":null},\"data\":[{\"x\":-0.1200E+2}]}");
    cell(table, 0, 0, IOC_TABLE_NUMBER, "-0.1200E+2");
    g_assert_cmpstr(table->titles[0], ==, "x");

    g_autoptr(GString) schema = g_string_new("{\"schema\":{\"fields\":[" X "]");
    for (guint i = 1; i < 16; i++)
        g_string_append_printf(schema, ",\"note%u\":null", i);
    g_autoptr(IocTable) full = resource(g_string_append(schema, "},\"data\":[]}")->str);
    g_assert_nonnull(full);
    g_assert_null(resource(g_string_insert(schema, strlen("{\"schema\":{"), "\"another\":null,")->str));

    const char *bad[] = {
        "\"note\":true,\"n\\u006fte\":false", "\"note\\u0000\":1", "\"note\":\"a\\u0000b\"",
        "\"note\":{}", "\"note\":[1]", "\"format\":\"binary\"", "\"decimalChar\":\",\"", "\"groupChar\":\" \"",
        "\"bareNumber\":false", "\"missingValues\":[\"NA\"]", "\"trueValues\":[\"yes\"]", "\"falseValues\":[\"no\"]",
        "\"categoriesOrdered\":true", "\"constraints\":{\"required\":true}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *json = g_strdup_printf(RESOURCE("{\"name\":\"x\",\"type\":\"any\",%s}", ""), bad[i]);
        g_assert_null(resource(json));
    }
}

static void invalid_resources(void)
{
    const char *bad[] = {
        "null", "[]", "\"{}\"", "{\"schema\":{\"fields\":[" X "]},\"data\":{}}", RESOURCE("", ""),
        "{\"schema\":{\"fields\":[" X "]},\"data\":[],\"path\":\"remote\"}",
        "{\"schema\":{\"fields\":[" X "]},\"data\":[],\"d\\u0061ta\":[]}",
        "{\"schema\":{\"fields\":[" X "],\"fields\":[" X "]},\"data\":[]}",
        "{\"schema\":{\"fields\":[" X "," FIELD("0", "any") "],\"primaryKey\":[0,\"0\"]},\"data\":[]}",
        RESOURCE("{\"name\":\"x\",\"name\":\"y\",\"type\":\"string\"}", ""),
        "{\"schema\":{\"fields\":[" X "]},\"data\":[],\"note\":true}",
        RESOURCE("{\"name\":\"x\"}", ""), RESOURCE(FIELD("0", "string") "," FIELD("\"0\"", "string"), ""),
        RESOURCE(X "," FIELD("\"\\u0078\"", "number"), ""), RESOURCE(FIELD("\"x\"", "array"), ""),
        RESOURCE(X, "[]"), RESOURCE(X, "{}"), RESOURCE(X, "{\"y\":0}"), RESOURCE(X, "{\"x\":0,\"y\":1}"),
        RESOURCE(X, "{\"x\":1},{\"x\":[]}"), RESOURCE(X, "{\"x\\u0000\":1}"), ONE("{}"),
        RESOURCE(X "," FIELD("\"y\"", "any"), "{\"x\":null,\"\\u0078\":null}"),
        RESOURCE(FIELD("\"x\"", "integer"), "{\"x\":1.0}"), RESOURCE(FIELD("\"x\"", "integer"), "{\"x\":1e2}"),
        RESOURCE(FIELD("\"x\"", "boolean"), "{\"x\":0}"), RESOURCE(FIELD("\"x\"", "number"), "{\"x\":\"1\"}"),
        RESOURCE(FIELD("\"x\"", "datetime"), "{\"x\":true}"), ONE("\"a\\u0000b\""), ONE("\"\\u0085\"")
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++)
        g_assert_null(resource(bad[i]));
    const char *names[] = { "null", "true", "[]", "-0", "1.0", "1e2", "\"\"", "\" 　\"", "\"x\\t\"", "\"x\\u2028\"" };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autofree char *json = g_strdup_printf(RESOURCE(FIELD("%s", "any"), ""), names[i]);
        g_assert_null(resource(json));
    }
    const char *options[] = { "\"primaryKey\":[]", "\"primaryKey\":[\"y\"]", "\"primaryKey\":\"x\"",
        "\"missingValues\":null", "\"missingValues\":[\"\"]", "\"fieldsMatch\":\"subset\"", "\"other\":{}",
        "\"note\":1,\"note\":2", "\"foreignKeys\":[]" };
    for (guint i = 0; i < G_N_ELEMENTS(options); i++) {
        g_autofree char *json = g_strdup_printf("{\"schema\":{\"fields\":[" X "],%s},\"data\":[]}", options[i]);
        g_assert_null(resource(json));
    }
}

static void csv_parts(void)
{
    g_autoptr(IocTable) table = csv("[\"a,b,\\r\",\"\",\"\\n\\\"x\\\"\",\"\\\"y\\r\\nz\\\",=1,\\n\",\" , 0,\\t\"]");
    cell(table, 0, 2, IOC_TABLE_TEXT, "");
    cell(table, 1, 0, IOC_TABLE_TEXT, "x\"y\r\nz");
    cell(table, 1, 1, IOC_TABLE_TEXT, "=1");
    cell(table, 2, 0, IOC_TABLE_TEXT, " ");
    cell(table, 2, 2, IOC_TABLE_TEXT, "\t");
    g_assert_cmpint(table->kind, ==, IOC_TABLE_CSV);
    g_assert_cmpstr(table->titles[0], ==, "Column 1");
    g_assert_cmpstr(table->titles[2], ==, "Column 3");
    g_autoptr(IocTable) blank = csv("\"\\n\\r\\n\\\"\\\"\\n\"");
    cell(blank, 2, 0, IOC_TABLE_TEXT, "");
    g_assert_cmpuint(blank->rows, ==, 3);
    g_autoptr(IocTable) trailing = csv("\",,\"");
    cell(trailing, 0, 2, IOC_TABLE_TEXT, "");
    const char *bad[] = { "null", "[]", "\"\"", "[\"\",\"\"]", "[\"x\",1]", "\"\\ufeffa,b\"", "\"a\\rb\"", "\"a\\r\"",
        "\"a,b\\nc\"", "\"a\\nb,\"", "\"a\\\"b\"", "\"\\\"a\"", "\"\\\"x\\\" z\"", "\"\\\"a\\\"\\\"\"",
        "\"\\u001b[31m\"", "\"a\\u0000b\"", "[\"a\",\"\\u0000b\"]", "\"\\u007f\"", "\"\\u009b\"" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++)
        g_assert_null(csv(bad[i]));
}

static void dimensions(void)
{
    const struct { guint rows, columns; gboolean valid; } cases[] = {
        { 2048, 1, TRUE }, { 2049, 1, FALSE }, { 1, 32, TRUE }, { 1, 33, FALSE },
        { 512, 32, TRUE }, { 565, 29, FALSE }  /* 16,384 and 16,385 cells */
    };
    for (guint k = 0; k < G_N_ELEMENTS(cases); k++) {
        g_autoptr(GString) data = g_string_new("{\"schema\":{\"fields\":[");
        g_autoptr(GString) row = g_string_new("{");
        g_autoptr(GString) lines = g_string_new("\"");
        for (guint i = 0; i < cases[k].columns; i++) {
            g_string_append_printf(data, "%s" FIELD("%u", "integer"), i ? "," : "", i);
            g_string_append_printf(row, "%s\"%u\":%u", i ? "," : "", i, i);
        }
        g_string_append(data, "]},\"data\":[");
        for (guint i = 0; i < cases[k].rows; i++) {
            g_string_append_printf(data, "%s%s}", i ? "," : "", row->str);
            for (guint j = 1; j < cases[k].columns; j++)
                g_string_append_c(lines, ',');
            g_string_append(lines, "\\n");
        }
        g_autoptr(IocTable) r = resource(g_string_append(data, "]}")->str);
        g_autoptr(IocTable) c = csv(g_string_append_c(lines, '"')->str);
        if (cases[k].valid) {
            guint last = cases[k].columns - 1;
            g_autofree char *number = g_strdup_printf("%u", last);
            cell(r, cases[k].rows - 1, last, IOC_TABLE_NUMBER, number);
            cell(c, cases[k].rows - 1, last, IOC_TABLE_TEXT, "");
        } else {
            g_assert_null(r);
            g_assert_null(c);
        }
    }
}

static void limits(void)
{
    for (guint extra = 0; extra <= 1; extra++) {
        g_autofree char *num = g_strnfill(128 + extra, '9');
        g_autofree char *name = g_strnfill(256 + extra, 'a');
        g_autofree char *s = g_strnfill(16382 + extra, 'x');
        g_autofree char *token = g_strdup_printf(ONE("%s"), num);
        g_autofree char *id = g_strdup_printf(RESOURCE(FIELD("%s", "integer"), ""), num);
        g_autofree char *title = g_strdup_printf(RESOURCE(FIELD("\"%s\"", "string"), ""), name);
        g_autofree char *key = g_strdup_printf("\"%s\":true", name);
        g_autofree char *note = g_strdup_printf("\"note\":\"%s\"", name);
        g_autofree char *revision = g_strdup_printf("\"revision\":%s", num);
        const char *annotations[] = { key, note, revision };
        for (guint i = 0; i < G_N_ELEMENTS(annotations); i++) {
            g_autofree char *json = g_strdup_printf("{\"schema\":{\"fields\":[" X "],%s},\"data\":[]}", annotations[i]);
            g_autoptr(IocTable) annotated = resource(json);
            if (extra)
                g_assert_null(annotated);
            else
                g_assert_nonnull(annotated);
        }
        g_autofree char *value = g_strdup_printf(ONE("\"α%s\""), s);
        g_autofree char *literal = g_strdup_printf("\"α%s\"", s);
        g_autoptr(GString) parts = g_string_new("[\"x\"");
        for (guint i = 1; i < 4096 + extra; i++)
            g_string_append(parts, ",\"\"");
        g_autoptr(IocTable) number = resource(token), numeric_id = resource(id), text_id = resource(title);
        g_autoptr(IocTable) string = resource(value), single = csv(literal);
        g_autoptr(IocTable) split = csv(g_string_append_c(parts, ']')->str);
        if (!extra) {
            cell(number, 0, 0, IOC_TABLE_NUMBER, num);
            g_assert_nonnull(numeric_id);
            g_assert_nonnull(text_id);
            g_assert_cmpstr(numeric_id->titles[0], ==, num);
            g_assert_cmpstr(text_id->titles[0], ==, name);
            g_autofree char *expected = g_strconcat("α", s, NULL);
            cell(string, 0, 0, IOC_TABLE_TEXT, expected);
            cell(single, 0, 0, IOC_TABLE_TEXT, expected);
            cell(split, 0, 0, IOC_TABLE_TEXT, "x");
        } else {
            g_assert_null(number);
            g_assert_null(numeric_id);
            g_assert_null(text_id);
            g_assert_null(string);
            g_assert_null(single);
            g_assert_null(split);
        }
    }
}

static void bytes(void)
{
    g_autofree char *s = g_strnfill(16384, 'x');
    for (guint extra = 0; extra <= 1; extra++) {
        g_autoptr(GString) data = g_string_new("{\"schema\":{\"fields\":[" X "],\"note\":\"α\",\"n\":1.00},\"data\":[");
        g_autoptr(GString) lines = g_string_new("[\"");
        /* Include annotation keys and values as well as the 64 row keys. */
        gsize overhead = strlen("schemafieldsnamextypeanynoteαn1.00data") + 64;
        for (guint i = 0; i < 64; i++) {
            g_string_append_printf(data, "%s{\"x\":\"", i ? "," : "");
            g_string_append_len(data, s, i == 63 ? 16384 - overhead + extra : 16384);
            g_string_append(data, "\"}");
            g_string_append_len(lines, s, 16383);
            g_string_append(lines, "\\n");
        }
        g_autoptr(IocTable) r = resource(g_string_append(data, "]}")->str);
        g_autoptr(IocTable) c = csv(g_string_append(lines, extra ? "\",\"x\"]" : "\"]")->str);
        if (extra) {
            g_assert_null(r);
            g_assert_null(c);
        } else {
            cell(r, 63, 0, IOC_TABLE_TEXT, s + overhead);
            cell(c, 63, 0, IOC_TABLE_TEXT, s + 1);
        }
    }
}

static void bundle(void)
{
    g_assert_null(ioc_table_parse(NULL, IOC_TABLE_CSV));
    g_assert_null(parse("{\"text/csv;header=present\":\"x\",\"text/plain\":\"a,b\"}", IOC_TABLE_CSV));
    g_assert_null(parse("{\"text/csv\":\"x\",\"text\\u002fcsv\":\"y\"}", IOC_TABLE_CSV));
    g_assert_null(parse("{\"application/json\":" ONE("1") "}", IOC_TABLE_RESOURCE));
    const char *both = "{\"text/csv\":\"x\",\"" IOC_TABLE_MIME "\":" ONE("42") "}";
    g_autoptr(IocTable) r = parse(both, IOC_TABLE_RESOURCE), c = parse(both, IOC_TABLE_CSV);
    cell(r, 0, 0, IOC_TABLE_NUMBER, "42");
    cell(c, 0, 0, IOC_TABLE_TEXT, "x");
    g_autoptr(GString) data = g_string_new("{");
    for (guint i = 0; i < 63; i++)
        g_string_append_printf(data, "\"other%u\":[],", i);
    g_autoptr(IocTable) last = parse(g_string_append(data, "\"text/csv\":\"x\"}")->str, IOC_TABLE_CSV);
    cell(last, 0, 0, IOC_TABLE_TEXT, "x");
    g_assert_null(parse(g_string_insert(data, 1, "\"another\":null,")->str, IOC_TABLE_CSV));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/table/bundle", bundle);
    g_test_add_func("/table/saved", saved);
    g_test_add_func("/table/identifiers", identifiers);
    g_test_add_func("/table/annotations", annotations);
    g_test_add_func("/table/invalid-resources", invalid_resources);
    g_test_add_func("/table/csv-parts", csv_parts);
    g_test_add_func("/table/dimensions", dimensions);
    g_test_add_func("/table/limits", limits);
    g_test_add_func("/table/bytes", bytes);
    return g_test_run();
}
