#include "table.h"

#include <string.h>

#define MAX_PARTS 4096u
#define MAX_DESCRIPTOR_MEMBERS 16u
#define MAX_NAME 256u
#define MAX_NUMBER 128u
#define MAX_CELL (16u * 1024)

/* The input budget covers string/token bytes. Allow a terminator or a
 * generated boolean per cell, and generated CSV headings, in addition. */
G_STATIC_ASSERT(sizeof(IocTable) + IOC_TABLE_MAX_BYTES + IOC_TABLE_MAX_COLUMNS * sizeof("Column 32") +
                IOC_TABLE_MAX_CELLS * (sizeof(IocTableCell) + sizeof("false")) <= 2 * 1024 * 1024);

void ioc_table_free(IocTable *table)
{
    if (!table)
        return;
    for (guint i = 0; i < table->columns; i++)
        g_free(table->titles[i]);
    if (table->cells)
        for (guint i = 0; i < table->rows * table->columns; i++)
            g_free(table->cells[i].text);
    if (table->styles) {
        for (guint i = 0; i < table->rows * table->columns; i++)
            g_clear_pointer(&table->styles[i], g_array_unref);
        g_free(table->styles);
    }
    g_free(table->cells);
    g_free(table->caption);
    g_free(table->footer);
    g_free(table);
}

static gboolean valid_text(const char *s, gsize len, gboolean id)
{
    if (!s || !g_utf8_validate(s, len, NULL))
        return FALSE;
    gboolean nonblank = FALSE;
    for (const char *p = s; p < s + len; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) && (id || (c != '\t' && c != '\r' && c != '\n')))
            return FALSE;
        if (id && (c == 0x2028 || c == 0x2029))
            return FALSE;
        if (id && !g_unichar_isspace(c))
            nonblank = TRUE;
    }
    return !id || nonblank;
}

static gboolean charge(yyjson_val *v, gsize *room)
{
    gsize bytes = yyjson_is_str(v) || yyjson_is_raw(v) ? yyjson_get_len(v) : 0;
    if (bytes > *room)
        return FALSE;
    *room -= bytes;
    return TRUE;
}

/* Table Schema options affecting conversion, validation or ordering are not annotations. */
static gboolean annotation(const char *name, yyjson_val *v)
{
    static const char *const options[] = {
        "missingValues", "format", "decimalChar", "groupChar", "bareNumber", "trueValues", "falseValues",
        "constraints", "categories", "categoriesOrdered", "fieldsMatch", "foreignKeys", "uniqueKeys", NULL
    };
    if (g_strv_contains(options, name))
        return FALSE;
    if (yyjson_is_str(v))
        return yyjson_get_len(v) <= MAX_NAME && valid_text(yyjson_get_str(v), yyjson_get_len(v), FALSE);
    return yyjson_is_bool(v) || yyjson_is_null(v) || (yyjson_is_raw(v) && yyjson_get_len(v) <= MAX_NUMBER);
}

static gboolean descriptor(yyjson_val *obj, const char *const *names, gboolean extensible, gsize *room)
{
    if (!yyjson_is_obj(obj) || yyjson_obj_size(obj) > MAX_DESCRIPTOR_MEMBERS)
        return FALSE;
    size_t i, n;
    yyjson_val *key, *v;
    yyjson_obj_foreach(obj, i, n, key, v) {
        const char *name = yyjson_get_str(key);
        /* First-match lookup must find this exact member, including for extension keys. */
        if (yyjson_get_len(key) > MAX_NAME || !valid_text(name, yyjson_get_len(key), TRUE) ||
            yyjson_obj_get(obj, name) != v || !charge(key, room) || !charge(v, room))
            return FALSE;
        if (!g_strv_contains(names, name) && (!extensible || !annotation(name, v)))
            return FALSE;
    }
    return TRUE;
}

/* yyjson has already validated the JSON number grammar in raw-number mode. */
static gboolean integer(const char *raw, gsize len)
{
    for (gsize i = 0; i < len; i++)
        if (!g_ascii_isdigit(raw[i]) && !(i == 0 && raw[i] == '-'))
            return FALSE;
    return TRUE;
}

static char *identifier(yyjson_val *v)
{
    gsize len = yyjson_get_len(v);
    const char *raw = yyjson_get_raw(v);
    if (raw) {
        if (len > MAX_NUMBER || !integer(raw, len) || (len == 2 && !memcmp(raw, "-0", 2)))
            return NULL;
        return g_strndup(raw, len);
    }
    const char *s = yyjson_get_str(v);
    return len <= MAX_NAME && valid_text(s, len, TRUE) ? g_strndup(s, len) : NULL;
}

static int take_column(GHashTable *columns, const char *name, gboolean *seen)
{
    guint slot = name ? GPOINTER_TO_UINT(g_hash_table_lookup(columns, name)) : 0;
    if (!slot || seen[slot - 1])
        return -1;
    seen[slot - 1] = TRUE;
    return slot - 1;
}

typedef enum { INVALID, ANY, TEXT, BOOLEAN, INTEGER, NUMBER } Field;

static Field field_type(yyjson_val *v)
{
    if (yyjson_equals_str(v, "any"))
        return ANY;
    if (yyjson_equals_str(v, "string") || yyjson_equals_str(v, "datetime"))
        return TEXT;
    if (yyjson_equals_str(v, "boolean"))
        return BOOLEAN;
    if (yyjson_equals_str(v, "integer"))
        return INTEGER;
    if (yyjson_equals_str(v, "number"))
        return NUMBER;
    return INVALID;
}

static gboolean read_fields(IocTable *table, Field *types, GHashTable *columns, yyjson_val *schema, gsize *room)
{
    static const char *const schema_keys[] = { "fields", "primaryKey", "missingValues", NULL };
    static const char *const field_keys[] = { "name", "type", NULL };
    if (!descriptor(schema, schema_keys, TRUE, room))
        return FALSE;
    yyjson_val *missing = yyjson_obj_get(schema, "missingValues");
    if (missing && (!yyjson_is_arr(missing) || yyjson_arr_size(missing)))
        return FALSE;
    yyjson_val *fields = yyjson_obj_get(schema, "fields");
    if (!yyjson_arr_size(fields) || yyjson_arr_size(fields) > IOC_TABLE_MAX_COLUMNS)
        return FALSE;
    table->columns = yyjson_arr_size(fields);
    size_t i, n;
    yyjson_val *field;
    yyjson_arr_foreach(fields, i, n, field) {
        if (!descriptor(field, field_keys, TRUE, room))
            return FALSE;
        table->titles[i] = identifier(yyjson_obj_get(field, "name"));
        types[i] = field_type(yyjson_obj_get(field, "type"));
        if (!table->titles[i] || types[i] == INVALID ||
            !g_hash_table_insert(columns, table->titles[i], GUINT_TO_POINTER(i + 1)))
            return FALSE;
    }
    yyjson_val *primary = yyjson_obj_get(schema, "primaryKey");
    if (!primary)
        return TRUE;
    if (!yyjson_arr_size(primary) || yyjson_arr_size(primary) > table->columns)
        return FALSE;
    gboolean seen[IOC_TABLE_MAX_COLUMNS] = { FALSE };
    yyjson_arr_foreach(primary, i, n, field) {
        g_autofree char *name = identifier(field);
        if (!charge(field, room) || take_column(columns, name, seen) < 0)
            return FALSE;
    }
    return TRUE;
}

static gboolean read_cell(IocTableCell *cell, Field type, yyjson_val *v)
{
    gsize len = yyjson_get_len(v);
    if (yyjson_is_null(v)) {
        cell->type = IOC_TABLE_NULL;
    } else if (yyjson_is_bool(v) && (type == ANY || type == BOOLEAN)) {
        cell->type = IOC_TABLE_BOOL;
        cell->text = g_strdup(yyjson_get_bool(v) ? "true" : "false");
    } else if (yyjson_is_str(v) && (type == ANY || type == TEXT)) {
        if (len > MAX_CELL || !valid_text(yyjson_get_str(v), len, FALSE))
            return FALSE;
        cell->type = IOC_TABLE_TEXT;
        cell->text = g_strndup(yyjson_get_str(v), len);
    } else if (yyjson_is_raw(v) && len <= MAX_NUMBER &&
               (type == ANY || type == NUMBER || (type == INTEGER && integer(yyjson_get_raw(v), len)))) {
        cell->type = IOC_TABLE_NUMBER;
        cell->text = g_strndup(yyjson_get_raw(v), len);
    } else {
        return FALSE;
    }
    return TRUE;
}

static IocTable *resource(yyjson_val *value)
{
    static const char *const keys[] = { "schema", "data", NULL };
    gsize room = IOC_TABLE_MAX_BYTES;
    if (!descriptor(value, keys, FALSE, &room))
        return NULL;
    yyjson_val *rows = yyjson_obj_get(value, "data");
    if (!yyjson_is_arr(rows) || yyjson_arr_size(rows) > IOC_TABLE_MAX_ROWS)
        return NULL;
    g_autoptr(IocTable) table = g_new0(IocTable, 1);
    g_autoptr(GHashTable) columns = g_hash_table_new(g_str_hash, g_str_equal);
    Field types[IOC_TABLE_MAX_COLUMNS];
    if (!read_fields(table, types, columns, yyjson_obj_get(value, "schema"), &room))
        return NULL;
    table->kind = IOC_TABLE_RESOURCE;
    table->rows = yyjson_arr_size(rows);
    if (table->rows > IOC_TABLE_MAX_CELLS / table->columns)
        return NULL;
    table->cells = g_new0(IocTableCell, table->rows * table->columns);
    size_t i, n, j, m;
    yyjson_val *row, *key, *v;
    yyjson_arr_foreach(rows, i, n, row) {
        if (yyjson_obj_size(row) != table->columns)
            return NULL;
        gboolean seen[IOC_TABLE_MAX_COLUMNS] = { FALSE };
        yyjson_obj_foreach(row, j, m, key, v) {
            const char *name = yyjson_get_str(key);
            if (yyjson_get_len(key) > MAX_NAME || memchr(name, 0, yyjson_get_len(key)) ||
                !charge(key, &room) || !charge(v, &room))
                return NULL;
            int col = take_column(columns, name, seen);
            if (col < 0 || !read_cell(&table->cells[i * table->columns + col], types[col], v))
                return NULL;
        }
    }
    return g_steal_pointer(&table);
}

/* Pack decoded fields into the owned input buffer. Each NUL replaces a
 * consumed separator (or the final terminator), so output never overtakes p. */
static gboolean split_csv(IocTable *table, char *p)
{
    char *out = p;
    while (*p) {
        guint width = 0;
        char separator;
        do {
            if (++width > IOC_TABLE_MAX_COLUMNS)
                return FALSE;
            char *start = out;
            if (*p == '"') {
                p++;
                for (;;) {
                    if (!*p)
                        return FALSE;
                    if (*p == '"') {
                        p++;
                        if (*p != '"')
                            break;
                    }
                    *out++ = *p++;
                }
            } else {
                while (*p && *p != ',' && *p != '\r' && *p != '\n') {
                    if (*p == '"')
                        return FALSE;
                    *out++ = *p++;
                }
            }
            if (out - start > MAX_CELL)
                return FALSE;
            separator = *p;
            if (separator)
                p++;
            if (separator == '\r') {
                if (*p++ != '\n')
                    return FALSE;
            } else if (separator && separator != ',' && separator != '\n') {
                return FALSE;
            }
            *out++ = '\0';
        } while (separator == ',');
        if (!table->rows)
            table->columns = width;
        if (width != table->columns || ++table->rows > IOC_TABLE_MAX_ROWS ||
            table->rows > IOC_TABLE_MAX_CELLS / width)
            return FALSE;
    }
    return table->rows != 0;
}

static IocTable *csv(yyjson_val *value)
{
    g_autoptr(GString) text = g_string_new(NULL);
    if (yyjson_is_str(value)) {
        if (yyjson_get_len(value) > IOC_TABLE_MAX_BYTES)
            return NULL;
        g_string_append_len(text, yyjson_get_str(value), yyjson_get_len(value));
    } else {
        if (!yyjson_is_arr(value) || yyjson_arr_size(value) > MAX_PARTS)
            return NULL;
        size_t i, n;
        yyjson_val *part;
        yyjson_arr_foreach(value, i, n, part) {
            if (!yyjson_is_str(part) || yyjson_get_len(part) > IOC_TABLE_MAX_BYTES - text->len)
                return NULL;
            g_string_append_len(text, yyjson_get_str(part), yyjson_get_len(part));
        }
    }
    if (!valid_text(text->str, text->len, FALSE) || g_str_has_prefix(text->str, "\xef\xbb\xbf"))
        return NULL;
    g_autoptr(IocTable) table = g_new0(IocTable, 1);
    table->kind = IOC_TABLE_CSV;
    if (!split_csv(table, text->str))
        return NULL;
    for (guint i = 0; i < table->columns; i++)
        table->titles[i] = g_strdup_printf("Column %u", i + 1);
    table->cells = g_new0(IocTableCell, table->rows * table->columns);
    const char *p = text->str;
    for (guint i = 0; i < table->rows * table->columns; i++) {
        table->cells[i] = (IocTableCell){ g_strdup(p), IOC_TABLE_TEXT };
        p += strlen(p) + 1;
    }
    return g_steal_pointer(&table);
}

yyjson_val *ioc_table_data(yyjson_val *record)
{
    if (yyjson_obj_size(record) > 64)
        return NULL;
    yyjson_val *data = NULL, *type = NULL, *key, *value;
    size_t i, n;
    yyjson_obj_foreach(record, i, n, key, value) {
        if (yyjson_equals_str(key, "data")) {
            if (data)
                return NULL;
            data = value;
        } else if (yyjson_equals_str(key, "output_type")) {
            if (type || (!yyjson_equals_str(value, "display_data") && !yyjson_equals_str(value, "execute_result")))
                return NULL;
            type = value;
        }
    }
    return yyjson_is_obj(data) && yyjson_obj_size(data) <= 64 ? data : NULL;
}

yyjson_val *ioc_table_value(yyjson_val *data, IocTableKind kind)
{
    static const char *const mime[] = { IOC_TABLE_MIME, "text/csv", "text/html" };
    if ((guint)kind >= G_N_ELEMENTS(mime) || !yyjson_is_obj(data) || yyjson_obj_size(data) > 64)
        return NULL;
    size_t i, n;
    yyjson_val *key, *v, *value = NULL;
    yyjson_obj_foreach(data, i, n, key, v) {
        if (yyjson_equals_str(key, mime[kind])) {
            if (value)
                return NULL;
            value = v;
        }
    }
    return value;
}

IocTable *ioc_table_parse(yyjson_val *data, IocTableKind kind)
{
    yyjson_val *value = ioc_table_value(data, kind);
    if (!value)
        return NULL;
    if (kind == IOC_TABLE_HTML)
        return ioc_table_html(value);
    return kind == IOC_TABLE_CSV ? csv(value) : resource(value);
}
