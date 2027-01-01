#include "slide-settings.h"

static gboolean loaded;
static IocSlideSettings current, saved;

static char *settings_path(void)
{
    const char *dir = g_get_user_config_dir();
    if (g_path_is_absolute(dir))
        return g_build_filename(dir, "iocaste", "presentation", NULL);
    return g_build_filename(g_get_home_dir(), ".config", "iocaste", "presentation", NULL);
}

static GKeyFile *read_settings(const char *path)
{
    g_autoptr(GKeyFile) file = g_key_file_new();
    g_autoptr(GError) error = NULL;
    GKeyFileFlags flags = G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS;
    if (!g_key_file_load_from_file(file, path, flags, &error) &&
        !g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        return NULL;
    return g_steal_pointer(&file);
}

static IocSlideSettings validated(IocSlideSettings s)
{
    if (s.depth < 1 || s.depth > 6)
        s.depth = 2;
    if (s.zoom < 50 || s.zoom > 400 || s.zoom % 10)
        s.zoom = 0;
    s.markers = !!s.markers;
    return s;
}

IocSlideSettings *ioc_slide_settings(void)
{
    if (!loaded) {
        g_autofree char *path = settings_path();
        g_autoptr(GKeyFile) file = read_settings(path);
        if (file) {
            current.depth = g_key_file_get_integer(file, "presentation", "depth", NULL);
            current.zoom = g_key_file_get_integer(file, "presentation", "zoom", NULL);
            current.markers = g_key_file_get_boolean(file, "presentation", "markers", NULL);
        }
        current = saved = validated(current);
        loaded = TRUE;
    }
    return &current;
}

void ioc_slide_settings_save(void)
{
    if (!loaded)
        return;
    IocSlideSettings s = validated(current);
    if (s.depth == saved.depth && s.zoom == saved.zoom && s.markers == saved.markers)
        return;

    /* Merge only local changes, without replacing an unreadable file. */
    g_autofree char *path = settings_path();
    g_autoptr(GKeyFile) file = read_settings(path);
    if (!file)
        return;
    if (s.depth != saved.depth)
        g_key_file_set_integer(file, "presentation", "depth", s.depth);
    if (s.zoom != saved.zoom)
        g_key_file_set_integer(file, "presentation", "zoom", s.zoom);
    if (s.markers != saved.markers)
        g_key_file_set_boolean(file, "presentation", "markers", s.markers);

    g_autofree char *dir = g_path_get_dirname(path);
    g_autofree char *data = g_key_file_to_data(file, NULL, NULL);
    if (g_mkdir_with_parents(dir, 0700) == 0 &&
        g_file_set_contents_full(path, data, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL))
        saved = s;
}
