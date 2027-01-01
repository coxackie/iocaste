#include "slide-settings.h"

#include <glib/gstdio.h>

static void check(guint zoom, guint depth, gboolean markers)
{
    IocSlideSettings *s = ioc_slide_settings();
    g_assert_cmpuint(s->zoom, ==, zoom);
    g_assert_cmpuint(s->depth, ==, depth);
    g_assert_cmpint(s->markers, ==, markers);
}

static void first_run(const char *path)
{
    ioc_slide_settings_save();
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    check(0, 2, FALSE);
    IocSlideSettings *s = ioc_slide_settings();
    s->zoom = 100;
    s->zoom = 0;
    ioc_slide_settings_save();
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));

    *s = (IocSlideSettings){ .zoom = 400, .depth = 6, .markers = TRUE };
    g_assert_true(s == ioc_slide_settings());
    check(400, 6, TRUE);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    ioc_slide_settings_save();
    GStatBuf st;
    g_assert_cmpint(g_stat(path, &st), ==, 0);
    g_assert_cmpint(st.st_mode & 0777, ==, 0600);
}

static void restart(const char *path)
{
    check(400, 6, TRUE);
    const char *external = "[presentation]\nzoom=50\ndepth=1\nmarkers=true\nother=kept\n[extra]\nkey=value\n";
    g_assert_true(g_file_set_contents(path, external, -1, NULL));
    check(400, 6, TRUE);
    ioc_slide_settings_save();
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, external);

    ioc_slide_settings()->markers = FALSE;
    ioc_slide_settings_save();
    g_autoptr(GKeyFile) file = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL));
    g_autofree char *other = g_key_file_get_string(file, "presentation", "other", NULL);
    g_autofree char *key = g_key_file_get_string(file, "extra", "key", NULL);
    g_assert_cmpstr(other, ==, "kept");
    g_assert_cmpstr(key, ==, "value");
}

static void merged(const char *path)
{
    (void)path;
    check(50, 1, FALSE);
}

static void invalid(const char *path)
{
    const char *input = "[presentation]\nzoom=125\ndepth=7\nmarkers=true\n";
    g_assert_true(g_file_set_contents(path, input, -1, NULL));
    check(0, 2, TRUE);
    ioc_slide_settings_save();
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, input);
}

static void malformed(const char *path)
{
    const char *input = "[presentation]\nzoom=120\ndepth=bad\nmarkers=maybe\n";
    g_assert_true(g_file_set_contents(path, input, -1, NULL));
    check(120, 2, FALSE);
}

static void broken_file(const char *path)
{
    const char *input = "[presentation]\ndepth=5\n[unfinished\n";
    g_assert_true(g_file_set_contents(path, input, -1, NULL));
    check(0, 2, FALSE);
    ioc_slide_settings()->zoom = 150;
    ioc_slide_settings_save();
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, input);
}

static void unavailable(const char *path)
{
    g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
    check(0, 2, FALSE);
    ioc_slide_settings()->markers = TRUE;
    ioc_slide_settings_save();
    check(0, 2, TRUE);
    g_assert_cmpint(g_rmdir(path), ==, 0);
}

typedef struct {
    void (*run)(const char *path);
    gboolean fallback;
} Session;

static void launch(const char *name)
{
    g_test_trap_subprocess(name, 5 * G_TIME_SPAN_SECOND, 0);
    g_test_trap_assert_passed();
}

static void session(gconstpointer data)
{
    const Session *test = data;
    if (g_test_subprocess()) {
        const char *path = g_getenv("IOC_TEST_SETTINGS");
        g_assert_nonnull(path);
        test->run(path);
        return;
    }

    g_autofree char *home = g_dir_make_tmp("iocaste-settings-XXXXXX", NULL);
    g_assert_nonnull(home);
    g_autofree char *config = g_build_filename(home, test->fallback ? ".config" : "config", NULL);
    g_autofree char *dir = g_build_filename(config, "iocaste", NULL);
    g_autofree char *path = g_build_filename(dir, "presentation", NULL);
    g_assert_true(g_setenv("HOME", home, TRUE));
    g_assert_true(g_setenv("IOC_TEST_SETTINGS", path, TRUE));
    if (test->fallback)
        g_unsetenv("XDG_CONFIG_HOME");
    else
        g_assert_true(g_setenv("XDG_CONFIG_HOME", config, TRUE));
    if (test->run != first_run)
        g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
    launch(NULL);
    if (test->run == first_run) {
        launch("/settings/subprocess/restart");
        launch("/settings/subprocess/merged");
    }
    if (g_file_test(path, G_FILE_TEST_EXISTS))
        g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_assert_cmpint(g_rmdir(config), ==, 0);
    g_assert_cmpint(g_rmdir(home), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_data_func("/settings/restart", &(Session){ first_run, FALSE }, session);
    g_test_add_data_func("/settings/fallback", &(Session){ first_run, TRUE }, session);
    g_test_add_data_func("/settings/subprocess/restart", &(Session){ restart, FALSE }, session);
    g_test_add_data_func("/settings/subprocess/merged", &(Session){ merged, FALSE }, session);
    g_test_add_data_func("/settings/invalid", &(Session){ invalid, FALSE }, session);
    g_test_add_data_func("/settings/malformed", &(Session){ malformed, FALSE }, session);
    g_test_add_data_func("/settings/broken", &(Session){ broken_file, FALSE }, session);
    g_test_add_data_func("/settings/unavailable", &(Session){ unavailable, FALSE }, session);
    return g_test_run();
}
