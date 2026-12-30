#pragma once

#include <glib.h>

/* Viewerless Broadway can submit the same frame for multiple surfaces.
 * Keep these two diagnostics visible and all other g_test failures fatal. */
static GLogWriterOutput broadway_log(GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data)
{
    if (level == G_LOG_LEVEL_WARNING) {
        gboolean gdk = FALSE, duplicate = FALSE;
        for (gsize i = 0; i < n; i++) {
            if (fields[i].length >= 0)
                continue;
            if (g_str_equal(fields[i].key, "GLIB_DOMAIN"))
                gdk = !g_strcmp0(fields[i].value, "Gdk");
            if (g_str_equal(fields[i].key, "MESSAGE"))
                duplicate = !g_strcmp0(fields[i].value,
                    "Duplicate call to gdk_frame_timings_submitted() with different values.") ||
                    !g_strcmp0(fields[i].value, "gdk_frame_timings_submitted() called on submitted frame.");
        }
        if (gdk && duplicate)
            return g_log_writer_standard_streams(level, fields, n, data);
    }
    return g_log_writer_default(level, fields, n, data);
}
