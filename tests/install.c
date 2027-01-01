/* Check a staged desktop install and sandboxed math without a kernel. */
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

#define APP_ID "io.github.coxackie.Iocaste"
#define PREFIX "/opt/iocaste"

static gboolean run(const char *const argv[])
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_NONE, &error);
    if (process && g_subprocess_wait_check(process, NULL, &error))
        return TRUE;
    g_printerr("%s: %s\n", argv[0], error->message);
    return FALSE;
}

static void check_version(const char *app, const char *version)
{
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE);
    g_subprocess_launcher_setenv(launcher, "GDK_BACKEND", "none", TRUE);
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = g_subprocess_launcher_spawn(launcher, &error, app, "--version", NULL);
    g_assert_no_error(error);
    g_autoptr(GBytes) output = NULL;
    g_subprocess_communicate(process, NULL, NULL, &output, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(g_subprocess_get_successful(process));
    g_autofree char *expected = g_strdup_printf("Iocaste %s\n", version);
    g_assert_cmpmem(g_bytes_get_data(output, NULL), g_bytes_get_size(output), expected, strlen(expected));
}

static GBytes *contents(const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    GBytes *bytes = g_file_load_bytes(file, NULL, NULL, &error);
    g_assert_no_error(error);
    return bytes;
}

static void check_files(const char *share)
{
    static const struct {
        const char *source;
        const char *directory;
    } files[] = {
        {"data/" APP_ID ".desktop", "applications"},
        {"data/" APP_ID ".svg", "icons/hicolor/scalable/apps"},
        {"data/" APP_ID "-symbolic.svg", "icons/hicolor/symbolic/apps"},
        {"data/" APP_ID ".metainfo.xml", "metainfo"},
        {"LICENSE", "licenses/iocaste"},
        {"data/bakoma/LICENSE_BAKOMA", "licenses/iocaste"},
        {"README.md", "doc/iocaste"},
        {"CHANGELOG.md", "doc/iocaste"},
        {"CONTRIBUTING.md", "doc/iocaste"},
        {"packaging/README.md", "doc/iocaste/packaging"},
        {"docs/INSTALL.md", "doc/iocaste/docs"},
        {"docs/GUIDE.md", "doc/iocaste/docs"},
        {"docs/OUTPUTS.md", "doc/iocaste/docs"},
        {"docs/DEVELOPMENT.md", "doc/iocaste/docs"},
        {"docs/oscillations.ipynb", "doc/iocaste/docs"},
        {"docs/oscillations.webp", "doc/iocaste/docs"},
        {"docs/report.ipynb", "doc/iocaste/docs"},
        {"docs/slides.ipynb", "doc/iocaste/docs"},
        {"LICENSE", "doc/iocaste"},
        {"data/bakoma/LICENSE_BAKOMA", "doc/iocaste/data/bakoma"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
        g_autofree char *name = g_path_get_basename(files[i].source);
        g_autofree char *path = g_build_filename(share, files[i].directory, name, NULL);
        g_autoptr(GBytes) source = contents(files[i].source);
        g_autoptr(GBytes) installed = contents(path);
        if (!g_bytes_equal(source, installed))
            g_error("%s differs from %s", path, files[i].source);
    }
}

static void check_entry(GKeyFile *file, const char *group, const char *key, const char *expected)
{
    g_autofree char *value = g_key_file_get_value(file, group, key, NULL);
    g_assert_cmpstr(value, ==, expected);
}

static char *check_desktop(const char *share)
{
    g_autofree char *entry = g_build_filename(share, "applications/" APP_ID ".desktop", NULL);
    g_autofree char *bus = g_build_filename(share, "dbus-1/services/" APP_ID ".service", NULL);
    g_autoptr(GKeyFile) desktop = g_key_file_new();
    g_autoptr(GKeyFile) service = g_key_file_new();
    g_assert_true(g_key_file_load_from_file(desktop, entry, G_KEY_FILE_NONE, NULL));
    g_assert_true(g_key_file_load_from_file(service, bus, G_KEY_FILE_NONE, NULL));
    check_entry(desktop, "Desktop Entry", "Icon", APP_ID);
    check_entry(desktop, "Desktop Entry", "Exec", "iocaste %F");
    check_entry(desktop, "Desktop Entry", "MimeType", "application/x-ipynb+json;");
    g_assert_true(g_key_file_get_boolean(desktop, "Desktop Entry", "DBusActivatable", NULL));
    g_assert_true(g_key_file_get_boolean(desktop, "Desktop Entry", "StartupNotify", NULL));
    check_entry(service, "D-BUS Service", "Name", APP_ID);
    check_entry(service, "D-BUS Service", "Exec", "\"" PREFIX "/bin/iocaste\" --gapplication-service");
    return g_key_file_get_value(desktop, "Desktop Entry", "Name", NULL);
}

typedef struct {
    GString *path;
    GString *text;
    GHashTable *required;
} Metainfo;

/* Check the first matching field, not e.g. the developer's nested name or
 * the version of an older release. */
static void check_field(Metainfo *info, const char *value)
{
    const char *expected = g_hash_table_lookup(info->required, info->path->str);
    if (expected) {
        g_assert_cmpstr(value, ==, expected);
        g_hash_table_remove(info->required, info->path->str);
    }
}

static const char *attribute(const char **names, const char **values, const char *key)
{
    for (guint i = 0; names[i]; i++) {
        if (g_str_equal(names[i], key))
            return values[i];
    }
    return NULL;
}

static void start_element(GMarkupParseContext *, const char *name, const char **names,
                          const char **values, gpointer data, GError **)
{
    Metainfo *info = data;
    g_string_append_printf(info->path, "/%s", name);
    g_string_truncate(info->text, 0);
    if (g_str_equal(name, "launchable") && !g_strcmp0(attribute(names, values, "type"), "desktop-id"))
        g_string_append(info->path, "[desktop-id]");
    if (g_str_equal(name, "release"))
        check_field(info, attribute(names, values, "version"));
}

static void element_text(GMarkupParseContext *, const char *text, gsize length, gpointer data, GError **)
{
    Metainfo *info = data;
    g_string_append_len(info->text, text, length);
}

static void end_element(GMarkupParseContext *, const char *, gpointer data, GError **)
{
    Metainfo *info = data;
    check_field(info, info->text->str);
    g_string_truncate(info->text, 0);
    g_string_truncate(info->path, strrchr(info->path->str, '/') - info->path->str);
}

static void check_metainfo(const char *share, const char *name, const char *version)
{
    g_autoptr(GHashTable) required = g_hash_table_new(g_str_hash, g_str_equal);
    g_hash_table_insert(required, "/component/id", APP_ID);
    g_hash_table_insert(required, "/component/name", (gpointer)name);
    g_hash_table_insert(required, "/component/launchable[desktop-id]", APP_ID ".desktop");
    g_hash_table_insert(required, "/component/provides/binary", "iocaste");
    g_hash_table_insert(required, "/component/project_license", "GPL-3.0-only");
    g_hash_table_insert(required, "/component/releases/release", (gpointer)version);
    g_autoptr(GString) path = g_string_new(NULL);
    g_autoptr(GString) text = g_string_new(NULL);
    Metainfo info = {path, text, required};
    static const GMarkupParser parser = {
        .start_element = start_element, .text = element_text, .end_element = end_element,
    };
    g_autoptr(GMarkupParseContext) context = g_markup_parse_context_new(&parser, G_MARKUP_TREAT_CDATA_AS_TEXT, &info, NULL);
    g_autofree char *file = g_build_filename(share, "metainfo/" APP_ID ".metainfo.xml", NULL);
    g_autoptr(GBytes) xml = contents(file);
    g_autoptr(GError) error = NULL;
    g_markup_parse_context_parse(context, g_bytes_get_data(xml, NULL), g_bytes_get_size(xml), &error);
    g_assert_no_error(error);
    g_markup_parse_context_end_parse(context, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(g_hash_table_size(required), ==, 0);
}

static gboolean check_math(const char *broadway, const char *test, const char *prefix)
{
    g_autofree char *installed = g_build_filename(prefix, "bin/test-gui", NULL);
    g_autoptr(GFile) source = g_file_new_for_path(test);
    g_autoptr(GFile) dest = g_file_new_for_path(installed);
    g_autoptr(GError) error = NULL;
    g_file_copy(source, dest, G_FILE_COPY_ALL_METADATA, NULL, NULL, NULL, &error);
    g_assert_no_error(error);
    gboolean ok = run((const char *[]){broadway, test, "-p", "/gui/markdown-math", NULL}) &&
                  run((const char *[]){broadway, installed, "-p", "/gui/markdown-math", NULL});
    g_assert_cmpint(g_unlink(installed), ==, 0);
    return ok;
}

/* Never follow links. After removing the sentinel, even a dangling symlink
 * in the staging tree means uninstall missed an installed file. */
static void remove_tree(const char *path, gboolean directories_only)
{
    struct stat st;
    g_assert_cmpint(g_lstat(path, &st), ==, 0);
    if (!S_ISDIR(st.st_mode)) {
        if (directories_only)
            g_error("Left after uninstall: %s", path);
        g_assert_cmpint(g_unlink(path), ==, 0);
        return;
    }
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    g_assert_nonnull(dir);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        remove_tree(child, directories_only);
    }
    g_assert_cmpint(g_rmdir(path), ==, 0);
}

static gboolean check_install(const char *tmp, const char *version)
{
    /* A build directory named bin is not an installation. */
    g_autofree char *build = g_build_filename(tmp, "bin", NULL);
    g_autofree char *stage = g_build_filename(tmp, "stage", NULL);
    g_autofree char *prefix = g_build_filename(stage, PREFIX, NULL);
    g_autofree char *share = g_build_filename(prefix, "share", NULL);
    g_autofree char *build_arg = g_strconcat("BUILD=", build, NULL);
    g_autofree char *stage_arg = g_strconcat("DESTDIR=", stage, NULL);
    g_autofree char *app = g_build_filename(build, "iocaste", NULL);
    g_autofree char *test = g_build_filename(build, "test-gui", NULL);
    g_autofree char *broadway = g_build_filename(build, "broadway", NULL);

    /* Changing LIBDIR at install time must update an existing build. */
    if (!run((const char *[]){"make", "-s", build_arg, stage_arg, "PREFIX=" PREFIX, app, NULL}) ||
        !run((const char *[]){"make", "-s", build_arg, stage_arg, "PREFIX=" PREFIX, "LIBDIR=" PREFIX "/lib64",
                              "install", test, broadway, NULL}))
        return FALSE;
    g_autofree char *installed = g_build_filename(prefix, "bin/iocaste", NULL);
    check_version(installed, version);
    check_files(share);
    g_autofree char *name = check_desktop(share);
    g_assert_nonnull(name);
    check_metainfo(share, name, version);
    if (!check_math(broadway, test, prefix))
        return FALSE;

    g_autofree char *keep = g_build_filename(prefix, "lib64/iocaste/fonts/other.ttf", NULL);
    g_assert_true(g_file_set_contents(keep, "", 0, NULL));
    if (!run((const char *[]){"make", "-s", build_arg, stage_arg, "PREFIX=" PREFIX, "LIBDIR=" PREFIX "/lib64",
                              "uninstall", NULL}))
        return FALSE;
    g_assert_true(g_file_test(keep, G_FILE_TEST_IS_REGULAR));
    g_assert_cmpint(g_unlink(keep), ==, 0);
    remove_tree(stage, TRUE);
    return TRUE;
}

int main(int argc, char **argv)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *version = NULL;
    g_file_get_contents("VERSION", &version, NULL, &error);
    g_assert_no_error(error);
    g_strstrip(version);
    if (argc == 3 && g_str_equal(argv[1], "--check-version")) {
        check_version(argv[2], version);
        return 0;
    }
    if (argc != 1) {
        g_printerr("Usage: %s [--check-version EXECUTABLE]\n", argv[0]);
        return 2;
    }
    g_autofree char *tmp = g_dir_make_tmp("iocaste-install-XXXXXX", &error);
    g_assert_no_error(error);
    gboolean ok = check_install(tmp, version);
    remove_tree(tmp, FALSE);
    return ok ? 0 : 1;
}
