#pragma once

#include <glib.h>

/* A test can run from any BUILD directory, including a temporary install. */
static inline char *test_tool(const char *name)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *self = g_file_read_link("/proc/self/exe", &error);
    if (!self)
        g_error("Cannot locate %s beside the test executable: %s", name, error->message);
    g_autofree char *dir = g_path_get_dirname(self);
    return g_build_filename(dir, name, NULL);
}
