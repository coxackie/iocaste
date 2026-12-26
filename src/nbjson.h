#pragma once

#include <glib.h>
#include <yyjson.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_doc, yyjson_doc_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_mut_doc, yyjson_mut_doc_free)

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
