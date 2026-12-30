/* Only a fresh directory of screenshots is writable outside the sandbox. */
#include "private-run.h"
#include <locale.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    gboolean reading = FALSE, keys_only = FALSE, layout_only = FALSE, reading_only = FALSE;
    GOptionEntry flags[] = {
        { "reading", 0, 0, G_OPTION_ARG_NONE, &reading, "Include reading mode", NULL },
        { "keys-only", 0, 0, G_OPTION_ARG_NONE, &keys_only, "Skip the producer layout matrix", NULL },
        { "layout-only", 0, 0, G_OPTION_ARG_NONE, &layout_only, "Skip keyboard scenarios", NULL },
        { "reading-only", 0, 0, G_OPTION_ARG_NONE, &reading_only, "Only test reading mode", NULL },
        { 0 }
    };
    g_autoptr(GOptionContext) options = g_option_context_new("[IOCASTE] - test a workspace build on an isolated desktop");
    g_autoptr(GError) error = NULL;
    if (!parse_options(options, flags, &argc, &argv, &error) || argc > 2 ||
        keys_only + layout_only + reading_only > 1 || (layout_only && reading)) {
        g_printerr("%s\n", error ? error->message : "Expected [IOCASTE] and compatible test modes; see --help");
        return 2;
    }

    g_autofree char *root = realpath(".", NULL);
    g_autofree char *default_app = test_tool("iocaste");
    g_autofree char *app = realpath(argc == 2 ? argv[1] : default_app, NULL);
    g_autofree char *checks = test_tool("n8-checks");
    g_autofree char *fixture = realpath("tests/fixtures/m9-producers.ipynb", NULL);
    if (!root || !fixture || !app || !g_str_has_prefix(app, root) || app[strlen(root)] != '/' ||
        !executable(app) || !executable(checks)) {
        g_printerr("Run from the Iocaste source root with a workspace executable\n");
        return 2;
    }
    g_autofree char *build = g_path_get_dirname(app);
    g_autofree char *renderer = g_build_filename(build, "iocaste-render", NULL);
    g_autofree char *math = g_build_filename(renderer, "math", NULL);
    g_autofree char *dir = cyllene_libdir();
    if (!dir || !executable(math))
        return 1;
    g_autofree char *lib = g_build_filename(dir, "libcyllene.so.0", NULL);
    g_autofree char *out = g_build_filename(build, "n8-XXXXXX", NULL);
    if (!g_file_test(lib, G_FILE_TEST_IS_REGULAR) || !g_mkdtemp(out)) {
        g_printerr("Check %s and capture directory %s\n", lib, out);
        return 1;
    }
    g_print("%s\n%s\nCaptures: %s\n", app, lib, out);
    fflush(stdout);
    char a11y[] = "/usr/share/dbus-1/services/org.a11y.Bus.service";
    char *args[] = {
        "/usr/bin/bwrap", "--unshare-all", "--die-with-parent", "--new-session",
        "--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc",
        "--ro-bind", "/var/cache/fontconfig", "/var/cache/fontconfig",
        "--symlink", "usr/bin", "/bin", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64",
        "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", "--dir", "/tmp/.X11-unix", "--tmpfs", "/run",
        "--tmpfs", "/usr/share/jupyter/kernels", "--tmpfs", "/usr/share/dbus-1/services",
        "--ro-bind", a11y, a11y, "--bind", out, "/out", "--ro-bind", app, "/app/iocaste",
        "--ro-bind", renderer, "/app/iocaste-render", "--ro-bind", lib, "/app/libcyllene.so.0",
        "--ro-bind", fixture, "/tests/m9-producers.ipynb", "--ro-bind", checks, "/tests/n8-checks",
        "--chdir", "/tests", "/tests/n8-checks", NULL, NULL, NULL, NULL
    };
    guint next = G_N_ELEMENTS(args) - 4;
    if (!layout_only && !reading_only)
        args[next++] = "keys";
    if (!keys_only && !reading_only)
        args[next++] = "layout";
    if (reading || reading_only)
        args[next++] = "reading";
    char *env[] = { "PATH=/usr/bin", "LANG=C.UTF-8", NULL };
    execve(args[0], args, env);
    g_printerr("%s: %s\n", args[0], g_strerror(errno));
    return 1;
}
