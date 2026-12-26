/* Exercise cancellation at the launcher boundary without racing the host's
 * Bubblewrap startup or risking a real orphan on a regression. */
#include "image.h"
#include "tex.h"

#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static GCancellable *cancel_at_spawn;
static GSubprocess *child;
static gboolean stall;
static GtkWindow *close_at_spawn;

static void close_window(gpointer data)
{
    gtk_window_destroy(data);
    g_assert_nonnull(g_subprocess_get_identifier(child));
    close_at_spawn = NULL;
}

GSubprocess *__wrap_g_subprocess_launcher_spawn(GSubprocessLauncher *launcher, GError **error,
                                                const char *program, ...)
{
    g_assert_cmpstr(program, ==, "/usr/bin/bwrap");
    const char *args[] = { "/proc/self/exe", stall ? "--stall" : "--reply", NULL };
    child = g_subprocess_launcher_spawnv(launcher, args, error);
    g_assert_nonnull(child);
    if (cancel_at_spawn)
        g_cancellable_cancel(cancel_at_spawn);
    if (close_at_spawn)
        g_idle_add_once(close_window, close_at_spawn);
    return g_object_ref(child);
}

static int helper(void)
{
    /* A fresh launcher has not yet released its inner child. On a closed
     * output pipe simulate completing that handshake and exiting normally. */
    signal(SIGPIPE, SIG_IGN);
    IocTexSize size = { 1, 1, 1 };
    guint32 pixels[IOC_TEX_SCALE * IOC_TEX_SCALE] = {0};
    fwrite(&size, sizeof size, 1, stdout);
    fwrite(pixels, sizeof pixels, 1, stdout);
    return 0;
}

static void cancellation(void)
{
    g_autoptr(GString) tex = g_string_new("x");
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    IocTexSize size;
    cancel_at_spawn = cancel;
    g_assert_null(ioc_tex_render(tex, FALSE, 18, &size, cancel));
    g_assert_nonnull(child);
    g_assert_true(g_subprocess_get_successful(child));
    g_clear_object(&child);
    cancel_at_spawn = NULL;
    g_assert_null(ioc_tex_render(tex, FALSE, 18, &size, cancel));
    g_assert_null(child);
}

static void deadline(gconstpointer cancel_immediately)
{
    g_autoptr(GString) tex = g_string_new("x");
    g_autoptr(GCancellable) cancel = cancel_immediately ? g_cancellable_new() : NULL;
    IocTexSize size;
    stall = TRUE;
    cancel_at_spawn = cancel;
    gint64 start = g_get_monotonic_time();
    g_assert_null(ioc_tex_render(tex, TRUE, 20, &size, cancel));
    gint64 elapsed = g_get_monotonic_time() - start;
    g_assert_cmpint(elapsed, >=, 4500 * G_TIME_SPAN_MILLISECOND);
    g_assert_cmpint(elapsed, <, 9 * G_TIME_SPAN_SECOND);
    g_assert_true(g_subprocess_get_if_signaled(child));
    g_assert_cmpint(g_subprocess_get_term_sig(child), ==, SIGKILL);
    g_clear_object(&child);
    cancel_at_spawn = NULL;
    stall = FALSE;
    g_autoptr(GBytes) image = ioc_tex_render(tex, TRUE, 20, &size, NULL);
    g_assert_nonnull(image);
    g_assert_true(g_subprocess_get_successful(child));
    g_clear_object(&child);
}

static void activate(GtkApplication *app, gpointer data)
{
    (void)data;
    close_at_spawn = GTK_WINDOW(gtk_application_window_new(app));
    gtk_window_set_child(close_at_spawn, ioc_display_math("x"));
    gtk_window_present(close_at_spawn);
}

static void last_window(void)
{
    g_autoptr(AdwApplication) app = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    stall = TRUE;
    g_assert_cmpint(g_application_run(G_APPLICATION(app), 0, NULL), ==, 0);
    g_assert_null(close_at_spawn);
    g_assert_nonnull(child);
    g_assert_null(g_subprocess_get_identifier(child));
    g_assert_true(g_subprocess_get_if_signaled(child));
    g_assert_cmpint(g_subprocess_get_term_sig(child), ==, SIGKILL);
    g_clear_object(&child);
    stall = FALSE;
}

int main(int argc, char **argv)
{
    if (argc == 2 && g_str_equal(argv[1], "--reply"))
        return helper();
    if (argc == 2 && g_str_equal(argv[1], "--stall")) {
        alarm(10);
        pause();
        return 1;
    }
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/tex/cancellation", cancellation);
    g_test_add_data_func("/tex/deadline/wait", GINT_TO_POINTER(TRUE), deadline);
    g_test_add_data_func("/tex/deadline/read", NULL, deadline);
    g_test_add_func("/tex/last-window", last_window);
    return g_test_run();
}
