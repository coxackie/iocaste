#pragma once

#include <glib.h>
#include <yyjson.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_doc, yyjson_doc_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_mut_doc, yyjson_mut_doc_free)

/* Join a complete nbformat string or string array. Preserve empty values
 * and embedded NULs for the caller's format-specific checks. */
static inline GString *join_payload(yyjson_val *value, gsize limit, gsize max_parts)
{
    if (yyjson_is_str(value)) {
        gsize len = yyjson_get_len(value);
        return len <= limit ? g_string_new_len(yyjson_get_str(value), len) : NULL;
    }
    if (!yyjson_is_arr(value) || yyjson_arr_size(value) > max_parts)
        return NULL;
    g_autoptr(GString) text = g_string_new(NULL);
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(value, i, n, part) {
        if (!yyjson_is_str(part) || yyjson_get_len(part) > limit - text->len)
            return NULL;
        g_string_append_len(text, yyjson_get_str(part), yyjson_get_len(part));
    }
    return g_steal_pointer(&text);
}

/* Never pass opaque numbers through double or uint64. Interpret only the
 * unsigned integer fields needed by notebook and kernel output handling. */
static inline gboolean unsigned_field(yyjson_val *value, guint64 *out)
{
    const char *raw = yyjson_get_raw(value);
    if (!raw)
        return FALSE;
    guint64 result = 0;
    for (gsize i = 0; i < yyjson_get_len(value); i++) {
        guint digit = raw[i] - '0';
        if (digit > 9 || result > (G_MAXUINT64 - digit) / 10)
            return FALSE;
        result = result * 10 + digit;
    }
    *out = result;
    return TRUE;
}
