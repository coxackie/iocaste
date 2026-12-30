/* Run GUI tests on an isolated GTK Broadway display with no TCP listener. */
#include "private-run.h"
#include <sys/un.h>

static gboolean selected(char **args, const char *path)
{
    for (int i = 0; args[i + 1]; i++)
        if (g_str_equal(args[i], "-p") && g_str_equal(args[i + 1], path))
            return TRUE;
    return FALSE;
}

static void offline_environment(char **args)
{
    const char *live_only[] = {
        "IOC_LIVE_KERNEL", "M3_LIVE", "M4_LIVE", "M5_REPLACE", "M6_EXECUTE",
        "IOC_M7", "IOC_M7_PROFILE", "IOC_M8_NOTEBOOK", "IOC_M10_NOTEBOOK",
        "IOC_M10_CHOICES", "IOC_M10_SCIENCE",
    };
    for (guint i = 0; i < G_N_ELEMENTS(live_only); i++)
        g_unsetenv(live_only[i]);

    /* A selector replaces the whole suite. Pass inputs only to an explicitly
     * selected offline probe, never to the standard GTK gate. */
    if (!selected(args, "/m1/baseline")) {
        g_unsetenv("M1_DIR");
        g_unsetenv("M1_MODE");
        g_unsetenv("M1_SUITE");
    }
    if (!selected(args, "/m25/animation")) {
        g_unsetenv("M25_NOTEBOOK");
        g_unsetenv("M25_SAVE");
    }
    if (!selected(args, "/m3/notebook"))
        g_unsetenv("M3_NOTEBOOK");
    if (!selected(args, "/m4/notebook") && !selected(args, "/m4/overlays") && !selected(args, "/m4/scenes")) {
        g_unsetenv("M4_NOTEBOOK");
        g_unsetenv("M4_SNAPSHOTS");
    }
    if (!selected(args, "/m6/export-dialog"))
        g_unsetenv("M6_PICKER");
    if (!selected(args, "/m9/notebook"))
        g_unsetenv("IOC_M9_NOTEBOOK");
}

static gboolean kernel_available(const char *kernel)
{
    g_autofree char *lower = g_ascii_strdown(kernel, -1);
    if (!g_str_equal(lower, "lysithea") && !strstr(lower, "wolfram"))
        return TRUE;

    g_autoptr(GError) error = NULL;
    g_autoptr(GDir) proc = g_dir_open("/proc", 0, &error);
    if (!proc) {
        g_printerr("Cannot check for running kernels: %s\n", error->message);
        return FALSE;
    }
    const char *name;
    while ((name = g_dir_read_name(proc))) {
        if (!g_ascii_isdigit(name[0]))
            continue;
        g_autofree char *path = g_build_filename("/proc", name, "comm", NULL);
        g_autofree char *comm = NULL;
        if (!g_file_get_contents(path, &comm, NULL, NULL))
            continue;
        g_strstrip(comm);
        if (g_str_equal(comm, "WolframKernel") || g_str_equal(comm, "MathKernel")) {
            g_printerr("Another Wolfram kernel is already running\n");
            return FALSE;
        }
    }
    return TRUE;
}

static void environment(const char *runtime, const char *kernel, char **args)
{
    g_unsetenv("IOC_LOAD_FIXTURES");
    if (kernel) {
        /* Keep installed kernelspecs discoverable before isolating XDG data. */
        g_autofree char *data = g_build_filename(g_get_user_data_dir(), "jupyter", NULL);
        g_setenv("JUPYTER_DATA_DIR", data, FALSE);
        g_setenv("IOC_LIVE_KERNEL", kernel, TRUE);
        g_setenv("JUPYTER_RUNTIME_DIR", runtime, TRUE);
        g_setenv("TMPDIR", runtime, TRUE);
    } else {
        offline_environment(args);
    }
    g_setenv("XDG_RUNTIME_DIR", runtime, TRUE);
    g_setenv("XDG_CONFIG_HOME", runtime, TRUE);
    g_setenv("XDG_CACHE_HOME", runtime, TRUE);
    g_setenv("XDG_DATA_HOME", runtime, TRUE);
    g_setenv("GDK_BACKEND", "broadway", TRUE);
    g_setenv("BROADWAY_DISPLAY", ":42", TRUE);
    g_setenv("GTK_A11Y", "none", TRUE);
    g_setenv("GIO_USE_VFS", "local", TRUE);
    g_setenv("GSETTINGS_BACKEND", "memory", TRUE);
    g_setenv("G_DEBUG", "fatal-criticals", TRUE);
    g_setenv("DBUS_SESSION_BUS_ADDRESS", "disabled:", TRUE);
    g_setenv("GTK_IM_MODULE", "gtk-im-context-simple", FALSE);
    g_unsetenv("DISPLAY");
    g_unsetenv("WAYLAND_DISPLAY");
    g_unsetenv("XAUTHORITY");
}


static int run(const char *runtime, gboolean live, char **args)
{
    g_autofree char *web = g_build_filename(runtime, "web.socket", NULL);
    g_autofree char *socket = g_build_filename(runtime, "broadway43.socket", NULL);
    if (strlen(socket) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        g_printerr("Broadway socket path too long: %s\n", socket);
        return 1;
    }
    const char *daemon[] = { "gtk4-broadwayd", "--unixsocket", web, ":42", NULL };
    GPid display = launch(NULL, daemon, NULL, NULL);
    int result = 1;
    if (wait_socket(&display, socket, deadline(5))) {
        GPid test = launch(NULL, (const char *const *)args, NULL, NULL);
        int status = wait_status(test, args[0], deadline(live ? 180 : 60));
        if (status >= 0)
            result = WIFEXITED(status) ? WEXITSTATUS(status) : 256 - WTERMSIG(status);
        if (live && !result && !connections_closed(runtime))
            result = 1;
    }
    if (display) {
        kill(-display, SIGTERM);
        if (wait_status(display, "Broadway shutdown", deadline(4)) < 0)
            return 1;
    }
    return result;
}

int main(int argc, char **argv)
{
    gboolean live = argc > 1 && g_str_equal(argv[1], "--live");
    if (live && (argc < 3 || !*argv[2])) {
        g_printerr("--live requires a kernel ID\n");
        return 1;
    }
    int first = live ? 3 : 1;
    if (argc <= first || !*argv[first]) {
        g_printerr("Usage: %s [--live KERNEL] COMMAND [ARG...]\n", argv[0]);
        return 1;
    }
    const char *kernel = live ? argv[2] : NULL;
    if (live && !kernel_available(kernel))
        return 1;

    catch_interrupts();
    g_autofree char *tmp = realpath(g_get_tmp_dir(), NULL);
    g_autofree char *runtime = tmp ? g_build_filename(tmp, "iocaste-display-XXXXXX", NULL) : NULL;
    if (!runtime || !g_mkdtemp(runtime)) {
        g_printerr("Cannot create Broadway runtime: %s\n", g_strerror(errno));
        return 1;
    }
    environment(runtime, kernel, argv + first);
    int result = run(runtime, live, argv + first);
    if (!remove_scratch(runtime))
        return 1;
    return interrupted ? 128 + interrupted : result;
}
