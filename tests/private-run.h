#pragma once

#include "test-tools.h"
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <ftw.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

/* These drivers are single-threaded. Keep ownership of each new session until
 * waitpid, including during startup, a failed check or an interrupted wait. */
static volatile sig_atomic_t interrupted;

static void interrupt_run(int sig)
{
    interrupted = sig;
}

static inline void catch_interrupts(void)
{
    /* Don't let an inherited SIG_IGN auto-reap a child we still own. */
    struct sigaction action = { .sa_handler = SIG_DFL };
    sigemptyset(&action.sa_mask);
    sigaction(SIGCHLD, &action, NULL);
    action.sa_handler = interrupt_run;
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
}

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *info)
{
    (void)st;
    (void)type;
    (void)info;
    return g_remove(path);
}

static inline gboolean remove_scratch(const char *path)
{
    if (!path || nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS) == 0)
        return TRUE;
    g_printerr("Could not remove %s: %s\n", path, g_strerror(errno));
    return FALSE;
}

static inline gboolean connections_closed(const char *runtime)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GDir) dir = g_dir_open(runtime, 0, &error);
    if (!dir) {
        g_printerr("Cannot check kernel shutdown: %s\n", error->message);
        return FALSE;
    }
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        if (g_str_has_prefix(name, "cyllene-") && g_str_has_suffix(name, ".json")) {
            g_printerr("A kernel connection file survived shutdown\n");
            return FALSE;
        }
    }
    return TRUE;
}

static inline gint64 deadline(int seconds)
{
    return g_get_monotonic_time() + seconds * G_TIME_SPAN_SECOND;
}

/* GOption otherwise interprets even --run=false as an affirmative switch. */
static inline gboolean parse_options(GOptionContext *context, const GOptionEntry *entries,
                                     int *argc, char ***argv, GError **error)
{
    for (int i = 1; i < *argc; i++) {
        const char *arg = (*argv)[i];
        if (g_str_equal(arg, "--"))
            break;
        if (!g_str_has_prefix(arg, "--"))
            continue;
        for (const GOptionEntry *e = entries; e->long_name; e++) {
            if (e->arg == G_OPTION_ARG_NONE && g_str_has_prefix(arg + 2, e->long_name) &&
                arg[2 + strlen(e->long_name)] == '=') {
                g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                            "--%s takes no argument", e->long_name);
                return FALSE;
            }
        }
    }
    g_option_context_add_main_entries(context, entries, NULL);
    return g_option_context_parse(context, argc, argv, error);
}

static inline char *program_path(const char *build, const char *name)
{
    if (!build)
        return test_tool(name);
    g_autofree char *dir = g_canonicalize_filename(build, NULL);
    return g_build_filename(dir, name, NULL);
}

static inline gboolean executable(const char *path)
{
    if (g_file_test(path, G_FILE_TEST_IS_REGULAR) && !access(path, X_OK))
        return TRUE;
    g_printerr("Missing executable: %s\n", path);
    return FALSE;
}

static inline char *cyllene_libdir(void)
{
    char *args[] = { "pkg-config", "--variable=libdir", "cyllene", NULL };
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = NULL;
    int status;
    if (!g_spawn_sync(NULL, args, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &dir, NULL, &status, &error) ||
        !g_spawn_check_wait_status(status, &error) || !g_path_is_absolute(g_strstrip(dir))) {
        g_printerr("Cyllene libdir: %s\n", error ? error->message : "expected an absolute path");
        return NULL;
    }
    return g_steal_pointer(&dir);
}

static void private_session(gpointer parent)
{
    if (setsid() == -1 || prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != GPOINTER_TO_INT(parent))
        _exit(126);
}

static inline GPid launch(const char *cwd, const char *const argv[], char **env, int *output)
{
    g_autoptr(GError) error = NULL;
    GPid pid = 0;
    if (interrupted)
        return 0;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_SEARCH_PATH_FROM_ENVP;
    if (!cwd && !env)
        flags |= G_SPAWN_CHILD_INHERITS_STDIN;
    if (!g_spawn_async_with_pipes_and_fds(cwd, argv, (const char *const *)env, flags,
            private_session, GINT_TO_POINTER(getpid()), -1, -1, -1, NULL, NULL, 0,
            &pid, NULL, output, NULL, &error)) {
        g_printerr("%s: %s\n", argv[0], error->message);
        return 0;
    }
    return pid;
}

/* A zero pid is never a process group to signal. */
static inline gboolean running(GPid *pid, int *status)
{
    if (!*pid)
        return FALSE;
    int rc;
    do {
        rc = waitpid(*pid, status, WNOHANG);
    } while (rc < 0 && errno == EINTR);
    if (!rc)
        return TRUE;
    if (rc < 0) {
        g_printerr("waitpid: %s\n", g_strerror(errno));
        *status = -1;
    }
    g_spawn_close_pid(*pid);
    *pid = 0;
    return FALSE;
}

static inline gboolean stop_session(GPid *pid)
{
    int status;
    if (!running(pid, &status))
        return TRUE;
    const int signals[] = { SIGTERM, SIGKILL };
    for (guint i = 0; i < G_N_ELEMENTS(signals); i++) {
        kill(-*pid, signals[i]);
        gint64 until = deadline(3);
        do {
            if (!running(pid, &status))
                return TRUE;
            g_usleep(20000);
        } while (g_get_monotonic_time() < until);
    }
    g_printerr("Timed out stopping pid %d\n", *pid);
    return FALSE;
}

static inline int wait_status(GPid pid, const char *name, gint64 until)
{
    if (!pid)
        return -1;
    int status;
    while (running(&pid, &status)) {
        if (interrupted || (until && g_get_monotonic_time() >= until)) {
            g_printerr("%s: %s\n", name, interrupted ? "interrupted" : "timed out");
            stop_session(&pid);
            return -1;
        }
        g_usleep(20000);
    }
    return status;
}

static inline gboolean wait_for(GPid pid, const char *name, gint64 until, int expected_signal)
{
    int status = wait_status(pid, name, until);
    if (status < 0)
        return FALSE;
    if (expected_signal ? WIFSIGNALED(status) && WTERMSIG(status) == expected_signal : status == 0)
        return TRUE;
    g_printerr("%s: unexpected wait status %d\n", name, status);
    return FALSE;
}

static inline gboolean run_command(const char *cwd, const char *const argv[], char **env, int seconds)
{
    gint64 until = seconds ? deadline(seconds) : 0;
    return wait_for(launch(cwd, argv, env, NULL), argv[0], until, 0);
}

static inline gboolean wait_socket(GPid *pid, const char *path, gint64 until)
{
    int status;
    GStatBuf st;
    while (!interrupted && g_get_monotonic_time() < until && running(pid, &status)) {
        if (!g_stat(path, &st) && S_ISSOCK(st.st_mode))
            return TRUE;
        g_usleep(20000);
    }
    g_printerr("Private display failed to start: %s\n", path);
    return FALSE;
}
