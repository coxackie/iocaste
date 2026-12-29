#include "table-actions.h"

#include <string.h>

typedef struct {
    int sign;
    gint64 order;
    const char *digits, *end;
} Decimal;

/* Keep the significand in the original token. The exponent is bounded to
 * 32 bits so adjusting for the decimal point cannot overflow the order. */
static gboolean decimal(const char *text, Decimal *value)
{
    gboolean negative = *text == '-';
    const char *start = text + negative;
    const char *point = start + strspn(start, "0123456789");
    if (point == start || (*start == '0' && point != start + 1))
        return FALSE;
    const char *end = point;
    if (*point == '.') {
        end = point + 1 + strspn(point + 1, "0123456789");
        if (end == point + 1)
            return FALSE;
    }
    gint64 exponent = 0;
    if (*end && ((*end != 'e' && *end != 'E') ||
                 !g_ascii_string_to_signed(end + 1, 10, G_MININT32, G_MAXINT32, &exponent, NULL)))
        return FALSE;

    const char *digits = start + strspn(start, "0.");
    value->sign = digits == end ? 0 : negative ? -1 : 1;
    value->order = exponent + (point - digits) + (digits > point);
    value->digits = digits;
    value->end = end;
    return TRUE;
}

static char next_digit(Decimal *value)
{
    if (*value->digits == '.')
        value->digits++;
    return value->digits < value->end ? *value->digits++ : '0';
}

static gboolean valid_table(const IocTable *table)
{
    return table && table->cells && table->rows && table->rows <= IOC_TABLE_MAX_ROWS &&
           table->columns && table->columns <= IOC_TABLE_MAX_COLUMNS &&
           table->rows * table->columns <= IOC_TABLE_MAX_CELLS;
}

gboolean ioc_table_sortable(const IocTable *table, guint column)
{
    if (!valid_table(table) || table->kind == IOC_TABLE_HTML || column >= table->columns)
        return FALSE;
    IocTableType type = IOC_TABLE_NULL;
    for (guint row = 0; row < table->rows; row++) {
        const IocTableCell *cell = ioc_table_cell(table, row, column);
        if (cell->type == IOC_TABLE_NULL)
            continue;
        if (!cell->text || (type != IOC_TABLE_NULL && type != cell->type))
            return FALSE;
        type = cell->type;
        if (type == IOC_TABLE_NUMBER) {
            Decimal value;
            if (!decimal(cell->text, &value))
                return FALSE;
        } else if (type != IOC_TABLE_TEXT && type != IOC_TABLE_BOOL) {
            return FALSE;
        }
    }
    return type != IOC_TABLE_NULL;
}

int ioc_table_compare(const IocTableCell *a, const IocTableCell *b)
{
    if (a->type == IOC_TABLE_NULL || b->type == IOC_TABLE_NULL)
        return (a->type == IOC_TABLE_NULL) - (b->type == IOC_TABLE_NULL);
    if (a->type != b->type || !a->text || !b->text)
        return 0;
    if (a->type == IOC_TABLE_TEXT || a->type == IOC_TABLE_BOOL)
        return strcmp(a->text, b->text);

    Decimal x, y;
    if (a->type != IOC_TABLE_NUMBER || !decimal(a->text, &x) || !decimal(b->text, &y))
        return 0;
    if (x.sign != y.sign)
        return x.sign < y.sign ? -1 : 1;
    if (x.order != y.order)
        return x.order < y.order ? -x.sign : x.sign;
    while (x.digits < x.end || y.digits < y.end) {
        char left = next_digit(&x), right = next_digit(&y);
        if (left != right)
            return left < right ? -x.sign : x.sign;
    }
    return 0;
}

static gboolean append_field(GString *out, const IocTableCell *cell, char delimiter)
{
    if (cell->type == IOC_TABLE_NULL)
        return TRUE;
    const char *text = cell->text;
    if (!text)
        return FALSE;
    /* A leading U+FEFF is field data, not a byte order mark. */
    gboolean quote = !*text || (!out->len && g_str_has_prefix(text, "\xef\xbb\xbf"));
    gsize bytes = 0;
    for (const char *p = text; *p; p++) {
        quote |= *p == delimiter || *p == '"' || *p == '\r' || *p == '\n';
        bytes += 1 + (*p == '"');
        if (bytes > IOC_TABLE_MAX_BYTES)
            return FALSE;
    }
    if (out->len + bytes + 2 * quote > IOC_TABLE_MAX_BYTES)
        return FALSE;
    if (!quote) {
        g_string_append_len(out, text, bytes);
        return TRUE;
    }
    g_string_append_c(out, '"');
    for (const char *p = text; *p; p++) {
        if (*p == '"')
            g_string_append_c(out, '"');
        g_string_append_c(out, *p);
    }
    g_string_append_c(out, '"');
    return TRUE;
}

char *ioc_table_delimited(const IocTable *table, const guint *rows, guint count,
                          guint first, guint last, char delimiter)
{
    if (!valid_table(table) || !rows || !count || count > IOC_TABLE_MAX_ROWS ||
        first > last || last >= table->columns || count * (last - first + 1) > IOC_TABLE_MAX_CELLS ||
        (delimiter != ',' && delimiter != '\t'))
        return NULL;

    g_autoptr(GString) out = g_string_new(NULL);
    for (guint i = 0; i < count; i++) {
        if (rows[i] >= table->rows)
            return NULL;
        for (guint col = first; col <= last; col++) {
            if (i || col != first) {
                if (out->len == IOC_TABLE_MAX_BYTES)
                    return NULL;
                g_string_append_c(out, col == first ? '\n' : delimiter);
            }
            if (!append_field(out, ioc_table_cell(table, rows[i], col), delimiter))
                return NULL;
        }
    }
    /* Without a terminator a final, entirely empty record disappears. */
    if (first == last && ioc_table_cell(table, rows[count - 1], first)->type == IOC_TABLE_NULL) {
        if (out->len == IOC_TABLE_MAX_BYTES)
            return NULL;
        g_string_append_c(out, '\n');
    }
    return g_string_free(g_steal_pointer(&out), FALSE);
}
