#pragma once

#include <glib.h>

/* Stringify in the local wrapper, before macros in the condition expand. */
#define GUI_WAIT(condition, seconds, condition_text) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + (seconds) * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", condition_text); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END
