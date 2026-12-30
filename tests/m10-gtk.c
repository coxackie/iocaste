/* Explicitly opt into a trusted Lysithea checkout. No installed registration
 * or external test driver is used, even for the interactive demo. */
#include "private-wayland.h"
#include <locale.h>
#include <yyjson.h>

#define ENGINE "/opt/WolframEngine"
#define CHECKOUT "/tmp/lysithea"
#define RUNNER "/app/m10-gtk"
#define EXAMPLE "tests/fixtures/m10a-python.ipynb"

static gboolean kernels_idle(void)
{
    g_autoptr(GDir) proc = g_dir_open("/proc", 0, NULL);
    if (!proc) {
        g_printerr("Cannot check for running Wolfram kernels\n");
        return FALSE;
    }
    const char *pid;
    while ((pid = g_dir_read_name(proc))) {
        if (!g_ascii_isdigit(*pid))
            continue;
        g_autofree char *path = g_build_filename("/proc", pid, "comm", NULL);
        g_autofree char *name = NULL;
        g_autoptr(GError) error = NULL;
        if (!g_file_get_contents(path, &name, NULL, &error)) {
            GStatBuf st;
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT) ||
                (g_stat(path, &st) && (errno == ENOENT || errno == ESRCH)))
                continue; /* The process exited during enumeration. */
            g_printerr("Cannot check %s: %s\n", path, error->message);
            return FALSE;
        }
        g_strstrip(name);
        if (g_str_equal(name, "WolframKernel") || g_str_equal(name, "MathKernel")) {
            g_printerr("A Wolfram kernel is already running. Close it before testing this checkout.\n");
            return FALSE;
        }
    }
    return TRUE;
}

/* Serialize M10 invocations even during the interval before a kernel exists.
 * The abstract socket disappears when the outer runner exits. */
static GSocket *reserve_license(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSocketAddress) address = g_unix_socket_address_new_with_type(
        "iocaste-m10-licensed", -1, G_UNIX_SOCKET_ADDRESS_ABSTRACT);
    g_autoptr(GSocket) guard = g_socket_new(G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM,
                                            G_SOCKET_PROTOCOL_DEFAULT, &error);
    if (!guard || !g_socket_bind(guard, address, FALSE, &error)) {
        g_printerr("Cannot reserve an exclusive M10 session: %s\n", error->message);
        return NULL;
    }
    return g_steal_pointer(&guard);
}

static gboolean stage(const char *checkout, const char *prefix, const char *data)
{
    const char *args[] = { "python3", "-IB", "build.py", "--prefix", prefix, NULL };
    if (!run_command(checkout, args, NULL, 30))
        return FALSE;
    /* Fail closed rather than accidentally resolving a system kernelspec. */
    g_autofree char *spec = g_build_filename(data, "kernels/lysithea/kernel.json", NULL);
    g_autofree char *launcher = g_build_filename(prefix, "lib/lysithea/launcher", NULL);
    g_autofree char *adapter = g_build_filename(prefix, "lib/lysithea/KernelForWolframLanguageForJupyter.wl", NULL);
    yyjson_doc *doc = yyjson_read_file(spec, 0, NULL, NULL);
    yyjson_val *argv = doc ? yyjson_obj_get(yyjson_doc_get_root(doc), "argv") : NULL;
    gboolean ok = yyjson_equals_str(yyjson_arr_get(argv, 0), launcher) &&
                  yyjson_equals_str(yyjson_arr_get(argv, 1), adapter) && executable(launcher) &&
                  g_file_test(adapter, G_FILE_TEST_IS_REGULAR);
    yyjson_doc_free(doc);
    if (!ok)
        g_printerr("Invalid temporary Lysithea registration: %s\n", spec);
    return ok;
}


static gboolean check_widgets(const char *test, const char *data, const char *book, const char *choices)
{
    /* Viewerless Broadway can abort this long GTK test on duplicate frame submissions. */
    Wayland w = { 0 };
    gboolean ok = start_wayland(&w, "m10-wl-XXXXXX");
    if (ok) {
        w.env = g_environ_setenv(w.env, "HOME", g_get_home_dir(), TRUE);
        w.env = g_environ_setenv(w.env, "XDG_CACHE_HOME", w.runtime, TRUE);
        w.env = g_environ_setenv(w.env, "XDG_CONFIG_HOME", w.runtime, TRUE);
        w.env = g_environ_setenv(w.env, "XDG_DATA_HOME", w.runtime, TRUE);
        w.env = g_environ_setenv(w.env, "JUPYTER_PATH", data, TRUE);
        w.env = g_environ_setenv(w.env, "JUPYTER_RUNTIME_DIR", w.runtime, TRUE);
        w.env = g_environ_setenv(w.env, "IOC_LIVE_KERNEL", "lysithea", TRUE);
        w.env = g_environ_setenv(w.env, "IOC_M10_NOTEBOOK", book, TRUE);
        w.env = g_environ_setenv(w.env, "IOC_M10_CHOICES", choices, TRUE);
        w.env = g_environ_setenv(w.env, "LD_LIBRARY_PATH", "/app", TRUE);
        const char *args[] = { test, NULL };
        ok = kernels_idle() && run_command(NULL, args, w.env, 70);
        ok &= connections_closed(w.runtime);
        ok &= kernels_idle();
    }
    return stop_wayland(&w) && ok;
}

static gboolean demonstrate(const char *app, const char *tmp, const char *data, const char *book, const char *choices)
{
    const char *examples[] = { EXAMPLE, book, choices };
    g_auto(GStrv) copies = g_new0(char *, G_N_ELEMENTS(examples) + 1);
    for (guint i = 0; i < G_N_ELEMENTS(examples); i++) {
        g_autofree char *base = g_path_get_basename(examples[i]);
        copies[i] = g_build_filename(tmp, base, NULL);
        g_autoptr(GFile) from = g_file_new_for_path(examples[i]);
        g_autoptr(GFile) to = g_file_new_for_path(copies[i]);
        g_autoptr(GError) error = NULL;
        if (!g_file_copy(from, to, G_FILE_COPY_NONE, NULL, NULL, NULL, &error)) {
            g_printerr("%s\n", error->message);
            return FALSE;
        }
    }
    g_auto(GStrv) env = g_environ_setenv(g_get_environ(), "JUPYTER_PATH", data, TRUE);
    /* Never forward disposable paths to an existing GApplication which uses
     * another registration and outlives the temporary prefix. */
    env = g_environ_setenv(env, "DBUS_SESSION_BUS_ADDRESS", "disabled:", TRUE);
    const char *args[] = { app, copies[0], copies[1], copies[2], NULL };
    g_print("Temporary example copies: use Save As outside %s to keep changes.\n"
            "Shut down one Wolfram kernel before starting another.\n", tmp);
    return kernels_idle() && run_command(NULL, args, env, 0);
}

static gboolean with_checkout(const char *checkout, const char *program, const char *book,
                              const char *choices, gboolean demo)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *tmp = g_dir_make_tmp("iocaste-m10-XXXXXX", &error);
    if (!tmp) {
        g_printerr("%s\n", error->message);
        return FALSE;
    }
    g_autofree char *prefix = g_build_filename(tmp, "prefix", NULL);
    g_autofree char *data = g_build_filename(prefix, "share/jupyter", NULL);
    gboolean ok = stage(checkout, prefix, data) &&
        (demo ? demonstrate(program, tmp, data, book, choices) : check_widgets(program, data, book, choices));
    return remove_scratch(tmp) && ok;
}

static char *cyllene_library(void)
{
    const char *path = g_getenv("LD_LIBRARY_PATH");
    if (path) {
        g_auto(GStrv) dirs = g_strsplit(path, G_SEARCHPATH_SEPARATOR_S, -1);
        for (guint i = 0; dirs[i]; i++) {
            g_autofree char *lib = g_build_filename(dirs[i], "libcyllene.so.0", NULL);
            if (g_file_test(lib, G_FILE_TEST_IS_REGULAR))
                return realpath(lib, NULL);
        }
    }
    g_autofree char *dir = cyllene_libdir();
    if (!dir)
        return NULL;
    g_autofree char *lib = g_build_filename(dir, "libcyllene.so.0", NULL);
    return realpath(lib, NULL);
}

static gboolean sandbox(const char *checkout, const char *build, const char *test)
{
    g_autofree char *self = test_tool("m10-gtk");
    g_autofree char *renderer = program_path(build, "iocaste-render");
    g_autofree char *math = g_build_filename(renderer, "math", NULL);
    g_autofree char *lib = cyllene_library();
    if (!lib) {
        g_printerr("Cannot locate libcyllene.so.0\n");
        return FALSE;
    }
    if (!executable(self) || !executable(math))
        return FALSE;

    /* Only licensing is visible from the real profile, read-only. In particular
     * no user Kernel, Autoload or Applications trees, display or ProcessLink
     * sockets enter the namespace. Glycin needs /proc to match the PID namespace. */
    const char *home = g_get_home_dir();
    g_autofree char *license = g_build_filename(home, ".WolframEngine/Licensing", NULL);
    g_autofree char *streams = g_build_filename(home, ".WolframEngine/ApplicationData/ProcessLink/Streams", NULL);
    g_autofree char *home_env = g_strconcat("HOME=", home, NULL);
    char *env[] = { "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "TMPDIR=/tmp", home_env, NULL };
    const char *args[] = {
        "/usr/bin/bwrap", "--unshare-all", "--die-with-parent", "--new-session",
        "--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc", "--ro-bind", "/sys", "/sys",
        "--ro-bind", "/var/cache/fontconfig", "/var/cache/fontconfig",
        "--symlink", "usr/bin", "/bin", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64",
        "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/run", "--tmpfs", "/tmp", "--dir", "/tmp/.X11-unix",
        "--tmpfs", "/usr/share/jupyter/kernels", "--ro-bind", ENGINE, ENGINE,
        "--tmpfs", ENGINE "/SystemFiles/FrontEnd/Binaries", "--tmpfs", ENGINE "/SystemFiles/Libraries/Linux-x86-64/Qt",
        "--perms", "0700", "--dir", home, "--dir", streams, "--ro-bind", license, license,
        "--ro-bind", checkout, CHECKOUT, "--ro-bind", self, RUNNER, "--ro-bind", test, "/app/test-gui",
        "--ro-bind", renderer, "/app/iocaste-render", "--ro-bind", lib, "/app/libcyllene.so.0",
        "--chdir", "/tmp", RUNNER, CHECKOUT, "--private-display", NULL
    };
    return run_command(NULL, args, env, 120);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    g_autofree char *build = NULL;
    gboolean run = FALSE, demo = FALSE, inside = FALSE;
    GOptionEntry entries[] = {
        { "build", 0, 0, G_OPTION_ARG_FILENAME, &build, "Iocaste directory (default: beside this runner)", "DIR" },
        { "run", 0, 0, G_OPTION_ARG_NONE, &run, "Run licensed GTK checks on private Wayland", NULL },
        { "demo", 0, 0, G_OPTION_ARG_NONE, &demo, "Open disposable copies on your desktop", NULL },
        { "private-display", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE, &inside, NULL, NULL },
        { 0 }
    };
    g_autoptr(GOptionContext) options = g_option_context_new("LYSITHEA (--run | --demo)");
    g_option_context_set_summary(options, "Both modes build the supplied trusted checkout in temporary storage.\n"
                                  "Use only with a valid Wolfram license and no other Wolfram kernels running.");
    g_autoptr(GError) error = NULL;
    if (!parse_options(options, entries, &argc, &argv, &error) || argc != 2 || run + demo + inside != 1 ||
        (build && !*build)) {
        g_printerr("%s\n", error ? error->message : "Expected LYSITHEA [--build DIR] (--run | --demo)");
        return 2;
    }
    if (inside) {
        g_autofree char *self = g_file_read_link("/proc/self/exe", NULL);
        if (build || g_strcmp0(self, RUNNER) || !g_str_equal(argv[1], CHECKOUT) || getppid() != 1) {
            g_printerr("--private-display is reserved for the isolated --run child\n");
            return 2;
        }
    }
    g_autofree char *checkout = realpath(argv[1], NULL);
    if (!checkout) {
        g_printerr("%s: %s\n", argv[1], g_strerror(errno));
        return 2;
    }
    g_autofree char *tool = g_build_filename(checkout, "build.py", NULL);
    g_autofree char *book = g_build_filename(checkout, "tests/widgets-m10.ipynb", NULL);
    g_autofree char *choices = g_build_filename(checkout, "tests/widgets-choices.ipynb", NULL);
    if (!g_file_test(book, G_FILE_TEST_IS_REGULAR) || !g_file_test(choices, G_FILE_TEST_IS_REGULAR) ||
        !g_file_test(tool, G_FILE_TEST_IS_REGULAR) || (demo && !g_file_test(EXAMPLE, G_FILE_TEST_IS_REGULAR))) {
        g_printerr("Missing Lysithea build tool or M10 examples\n");
        return 2;
    }
    g_autofree char *program = program_path(build, demo ? "iocaste" : "test-gui");
    if (!executable(program))
        return 1;
    catch_interrupts();
    g_autoptr(GSocket) guard = inside ? NULL : reserve_license();
    /* The host check must precede --unshare-pid: the child cannot see other sessions. */
    if ((!inside && !guard) || !kernels_idle())
        return 1;
    gboolean ok = run ? sandbox(checkout, build, program) : with_checkout(checkout, program, book, choices, demo);
    return kernels_idle() && ok && !interrupted ? 0 : 1;
}
