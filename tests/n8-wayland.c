/* Offline layout, keyboard GL plot and PNG cache checks on private Wayland. */
#include "private-wayland.h"
#include <locale.h>

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    g_autofree char *build = NULL;
    GOptionEntry entries[] = {
        { "build", 0, 0, G_OPTION_ARG_FILENAME, &build, "Test directory (default: beside this runner)", "DIR" },
        { 0 }
    };
    g_autoptr(GOptionContext) options = g_option_context_new("- run the offline Wayland tests");
    g_autoptr(GError) error = NULL;
    if (!parse_options(options, entries, &argc, &argv, &error) || argc != 1 || (build && !*build)) {
        g_printerr("%s\n", error ? error->message : "Expected only [--build DIR]");
        return 2;
    }
    const char *tests[] = { "test-reading", "test-rich-access", "test-residency",
                            "test-navigation", "test-find", "test-outline", "test-presentation", "test-slides" };
    g_auto(GStrv) programs = g_new0(char *, G_N_ELEMENTS(tests) + 1);
    for (guint i = 0; i < G_N_ELEMENTS(tests); i++) {
        programs[i] = program_path(build, tests[i]);
        if (!executable(programs[i]))
            return 1;
    }
    g_autofree char *libdir = cyllene_libdir();
    if (!libdir)
        return 1;
    catch_interrupts();
    Wayland w = { 0 };
    gboolean ok = start_wayland(&w, "n8-XXXXXX");
    if (ok) {
        w.env = g_environ_unsetenv(w.env, "LIBGL_ALWAYS_SOFTWARE");
        w.env = g_environ_setenv(w.env, "GSK_RENDERER", "gl", TRUE);
        w.env = g_environ_setenv(w.env, "LD_LIBRARY_PATH", libdir, TRUE);
        w.env = g_environ_setenv(w.env, "ASAN_OPTIONS", "detect_leaks=0", TRUE);
        for (guint i = 0; ok && programs[i]; i++) {
            const char *command[] = { programs[i], NULL };
            ok = run_command(NULL, command, w.env, 45);
        }
    }
    return stop_wayland(&w) && ok && !interrupted ? 0 : 1;
}
