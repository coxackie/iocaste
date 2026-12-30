/* Opt-in, offline crash/recovery matrix. Each case re-execs this program in
 * its own namespace with an empty /run and a private Broadway display. */
#include "private-run.h"
#include <locale.h>
#include <sys/resource.h>
#include <yyjson.h>

#define RUNTIME "/run/user/0"
#define DRAFTS RUNTIME "/iocaste-drafts"
#define BOOKS "/tmp/books"
#define SEED BOOKS "/seed.ipynb"
#define ORIGINAL BOOKS "/original.ipynb"
#define COPY BOOKS "/copy.ipynb"
#define RUNNER "/app/w5-run"
#define EDITOR "/app/editor"

typedef struct {
    int seconds;
    gboolean named, save;
    const char *mode;
    GPid pid;
    gint64 until;
} Case;

static gboolean cutting(const Case *c)
{
    return g_str_equal(c->mode, "before") || g_str_equal(c->mode, "after");
}

/* Keep the original 500-cell fixture's whitespace and key order. Only the
 * last source may change: x is explicitly saved, y and the re-edit z are not. */
static char *notebook(const char *suffix)
{
    GString *s = g_string_new("{\"nbformat\": 4, \"nbformat_minor\": 5, \"metadata\": {}, \"cells\": [");
    for (int i = 0; i < 500; i++)
        g_string_append_printf(s, "%s{\"cell_type\": \"code\", \"id\": \"cell-%d\", \"source\": [\"2 + %d%s\"], "
                               "\"metadata\": {}, \"execution_count\": null, \"outputs\": []}",
                               i ? ", " : "", i, i, i == 499 ? suffix : "");
    return g_string_free(g_string_append(s, "]}"), FALSE);
}

static gboolean saved_source(const char *bytes, gsize size, const char *text)
{
    yyjson_doc *doc = yyjson_read(bytes, size, 0);
    if (!doc)
        return FALSE;
    yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(doc), "cells");
    yyjson_val *source = yyjson_obj_get(yyjson_arr_get_last(cells), "source");
    gboolean ok = yyjson_equals_str(source, text);
    if (yyjson_is_arr(source)) {
        g_autoptr(GString) joined = g_string_new(NULL);
        size_t i, count;
        yyjson_val *part;
        yyjson_arr_foreach(source, i, count, part) {
            if (!yyjson_is_str(part))
                break;
            g_string_append_len(joined, yyjson_get_str(part), yyjson_get_len(part));
        }
        ok = i == count && joined->len == strlen(text) && !memcmp(joined->str, text, joined->len);
    }
    yyjson_doc_free(doc);
    return ok;
}

static gboolean check_books(GHashTable *expected, const char *saved)
{
    g_autoptr(GDir) dir = g_dir_open(BOOKS, 0, NULL);
    if (!dir)
        return FALSE;
    guint count = 0;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(BOOKS, name, NULL);
        const char *want = g_hash_table_lookup(expected, path);
        g_autofree char *bytes = NULL;
        gsize size;
        if (!g_hash_table_contains(expected, path) || !g_file_get_contents(path, &bytes, &size, NULL) ||
            (want && (size != strlen(want) || memcmp(bytes, want, size))) ||
            (g_str_equal(path, COPY) && !saved_source(bytes, size, saved))) {
            g_printerr("Unexpected file, bytes or saved source: %s\n", path);
            return FALSE;
        }
        count++;
    }
    return count == g_hash_table_size(expected);
}

/* Even an O_TMPFILE stage has a name immediately before rename. It must
 * survive recovery unchanged, not be offered as a draft or swept away. */
static char *stage_path(void)
{
    g_autoptr(GDir) dir = g_dir_open(BOOKS, 0, NULL);
    if (!dir)
        return NULL;
    const char *name;
    while ((name = g_dir_read_name(dir)))
        if (g_str_has_prefix(name, ".iocaste-"))
            return g_build_filename(BOOKS, name, NULL);
    return NULL;
}

static char *only_record(void)
{
    g_autoptr(GDir) dir = g_dir_open(DRAFTS, 0, NULL);
    if (!dir)
        return NULL;
    g_autofree char *record = NULL;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(DRAFTS, name, "record", NULL);
        if (g_file_test(path, G_FILE_TEST_EXISTS)) {
            if (record || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
                return NULL;
            record = g_steal_pointer(&path);
        }
    }
    return g_steal_pointer(&record);
}

#define CHECK(test) G_STMT_START { \
    if (!(test)) { g_printerr("W5 check failed: %s\n", #test); return FALSE; } \
} G_STMT_END

static gboolean check_case(const Case *c)
{
    CHECK(!g_mkdir(BOOKS, 0700));
    g_autofree char *seconds = g_strdup_printf("%d", c->seconds);
    g_autofree char *text = c->named ? g_strdup("2 + 499xy") :
        g_strdup_printf("# unsaved · %ds %s", c->seconds, c->save ? "save" : "discard");
    g_auto(GStrv) env = g_get_environ();
    env = g_environ_setenv(env, "W5_TEXT", text, TRUE);
    g_autoptr(GHashTable) expected = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (c->named) {
        char *seed = notebook("");
        g_hash_table_insert(expected, g_strdup(SEED), seed);
        CHECK(g_file_set_contents(SEED, seed, -1, NULL));
        g_hash_table_insert(expected, g_strdup(ORIGINAL), notebook("x"));
        env = g_environ_setenv(env, "W5_ORIGINAL", ORIGINAL, TRUE);
    }
    g_auto(GStrv) first = g_environ_setenv(g_strdupv(env), "W5_SECONDS", seconds, TRUE);
    if (cutting(c))
        first = g_environ_setenv(first, "W5_CUT", c->mode, TRUE);
    const char *initial[] = { EDITOR, c->named ? SEED : NULL, NULL };
    gint64 earliest = deadline(c->seconds);
    CHECK(wait_for(launch(NULL, initial, first, NULL), EDITOR, earliest + 12 * G_TIME_SPAN_SECOND, SIGKILL));
    CHECK(g_get_monotonic_time() >= earliest);
    if (cutting(c)) {
        char *path = g_str_equal(c->mode, "before") ? stage_path() : g_strdup(ORIGINAL);
        CHECK(path);
        g_hash_table_replace(expected, path, notebook("xy"));
    }
    CHECK(check_books(expected, NULL));
    g_autofree char *record = only_record();
    CHECK(record);
    const char *recover[] = { EDITOR, NULL };
    gboolean twice = g_str_equal(c->mode, "twice");
    if (twice) {
        /* An independent writer can replace or remove the original while down. */
        if (c->named && c->save) {
            const char *seed = g_hash_table_lookup(expected, SEED);
            CHECK(g_file_set_contents(ORIGINAL, seed, -1, NULL));
            g_hash_table_replace(expected, g_strdup(ORIGINAL), g_strdup(seed));
        } else if (c->named) {
            CHECK(!g_unlink(ORIGINAL));
            g_hash_table_remove(expected, ORIGINAL);
        }
        g_autofree char *edit = g_strconcat(text, "z", NULL);
        g_auto(GStrv) second = g_environ_setenv(g_strdupv(env), "W5_REEDIT", edit, TRUE);
        second = g_environ_setenv(second, "W5_RECORD", record, TRUE);
        CHECK(wait_for(launch(NULL, recover, second, NULL), EDITOR, deadline(15), SIGKILL));
        g_autofree char *again = only_record();
        CHECK(!g_strcmp0(record, again));
        CHECK(check_books(expected, NULL));
        g_free(text);
        text = g_steal_pointer(&edit);
        env = g_environ_setenv(env, "W5_TEXT", text, TRUE);
    }
    if (c->save) {
        env = g_environ_setenv(env, "W5_SAVE_AS", COPY, TRUE);
        g_hash_table_insert(expected, g_strdup(COPY), c->named ? notebook(twice ? "xyz" : "xy") : NULL);
    }
    CHECK(run_command(NULL, recover, env, 15));
    g_autoptr(GDir) drafts = g_dir_open(DRAFTS, 0, NULL);
    CHECK(drafts && !g_dir_read_name(drafts));
    CHECK(check_books(expected, text));
    return TRUE;
}

static int duration(const char *s)
{
    return g_str_equal(s, "5") ? 5 : g_str_equal(s, "20") ? 20 : g_str_equal(s, "75") ? 75 : 0;
}

static int inside(char **argv)
{
    g_autofree char *self = g_file_read_link("/proc/self/exe", NULL);
    Case c = { .seconds = duration(argv[2]), .named = g_str_equal(argv[3], "named"),
               .save = g_str_equal(argv[4], "save"), .mode = argv[5] };
    if (g_strcmp0(self, RUNNER) || getuid() || g_strcmp0(g_getenv("XDG_RUNTIME_DIR"), RUNTIME) ||
        !c.seconds || (!c.named && !g_str_equal(argv[3], "untitled")) ||
        (!c.save && !g_str_equal(argv[4], "discard")) ||
        !(g_str_equal(c.mode, "once") || g_str_equal(c.mode, "twice") || (c.named && cutting(&c))))
        return 2;
    const char *args[] = { "gtk4-broadwayd", "--unixsocket", "/tmp/web.socket", ":42", NULL };
    GPid display = launch(NULL, args, NULL, NULL);
    gboolean ok = wait_socket(&display, RUNTIME "/broadway43.socket", deadline(5)) && check_case(&c);
    return stop_session(&display) && ok && !interrupted ? 0 : 1;
}

static void sandbox(Case *c, const char *self, const char *editor, const char *library)
{
    g_autofree char *seconds = g_strdup_printf("%d", c->seconds);
    /* Only our uid maps to root. Production validates the owners of /run
     * and /run/user; never substitute the login's runtime or draft tree. */
    const char *args[] = {
        "/usr/bin/bwrap", "--unshare-user", "--uid", "0", "--gid", "0", "--unshare-net", "--unshare-pid",
        "--unshare-ipc", "--new-session", "--die-with-parent", "--dev", "/dev", "--proc", "/proc",
        "--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc",
        "--ro-bind", "/var/cache/fontconfig", "/var/cache/fontconfig",
        "--symlink", "usr/bin", "/bin", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64",
        "--tmpfs", "/usr/share/jupyter/kernels", "--tmpfs", "/tmp", "--tmpfs", "/run", "--dir", "/run/user",
        "--perms", "0700", "--dir", RUNTIME, "--perms", "0700", "--dir", "/tmp/home",
        "--ro-bind", library, "/app/libcyllene.so.0", "--ro-bind", editor, EDITOR, "--ro-bind", self, RUNNER,
        "--chdir", "/tmp", RUNNER, "--case", seconds, c->named ? "named" : "untitled",
        c->save ? "save" : "discard", c->mode, NULL
    };
    char *env[] = {
        "PATH=/usr/bin", "LANG=C.UTF-8", "HOME=/tmp/home", "TMPDIR=/tmp", "LD_LIBRARY_PATH=/app",
        "XDG_RUNTIME_DIR=" RUNTIME, "DBUS_SESSION_BUS_ADDRESS=disabled:", "GSETTINGS_BACKEND=memory",
        "GDK_BACKEND=broadway", "BROADWAY_DISPLAY=:42", "GTK_A11Y=none", "GTK_IM_MODULE=gtk-im-context-simple",
        "GIO_USE_VFS=local", "G_DEBUG=fatal-criticals", NULL
    };
    c->until = deadline(c->seconds + (g_str_equal(c->mode, "twice") ? 55 : 40));
    c->pid = launch(NULL, args, env, NULL);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    catch_interrupts();
    if (argc == 6 && g_str_equal(argv[1], "--case"))
        return inside(argv);
    g_autofree char *build = NULL, *seconds = NULL;
    gboolean recrash = FALSE, interrupt_save = FALSE;
    GOptionEntry entries[] = {
        { "seconds", 0, 0, G_OPTION_ARG_STRING, &seconds, "Delay (default: 20 and 75 in parallel)", "5|20|75" },
        { "build", 0, 0, G_OPTION_ARG_FILENAME, &build, "Editor directory (default: beside this runner)", "DIR" },
        { "recrash", 0, 0, G_OPTION_ARG_NONE, &recrash, "Edit and kill the recovered copy before final recovery", NULL },
        { "interrupt-save", 0, 0, G_OPTION_ARG_NONE, &interrupt_save, "Kill named editors before/after rename", NULL },
        { 0 }
    };
    g_autoptr(GOptionContext) options = g_option_context_new("- offline crash/recovery tests");
    g_autoptr(GError) error = NULL;
    if (!parse_options(options, entries, &argc, &argv, &error) || argc != 1 || (build && !*build) ||
        (seconds && !duration(seconds)) || (recrash && interrupt_save)) {
        g_printerr("%s\n", error ? error->message : "Expected [--build DIR] [--seconds 5|20|75] [--recrash | --interrupt-save]");
        return 2;
    }
    if (setrlimit(RLIMIT_CORE, &(struct rlimit){ 0, 0 })) {
        g_printerr("Cannot disable core dumps: %s\n", g_strerror(errno));
        return 1;
    }
    g_autofree char *self = test_tool("w5-run");
    g_autofree char *editor = program_path(build, "test-w5-recovery");
    if (!executable(self) || !executable(editor))
        return 1;
    g_autofree char *dir = cyllene_libdir();
    if (!dir)
        return 1;
    g_autofree char *path = g_build_filename(dir, "libcyllene.so.0", NULL);
    g_autofree char *library = realpath(path, NULL);
    if (!library) {
        g_printerr("%s: %s\n", path, g_strerror(errno));
        return 1;
    }

    /* Launch the whole matrix before waiting. Absolute deadlines are in
     * launch order, with the shorter cases first. */
    Case cases[8];
    guint n = 0;
    const int delays[] = { seconds ? duration(seconds) : 20, 75 };
    for (int i = 0; i < (seconds ? 1 : 2); i++) {
        for (int variant = 0; variant < 2; variant++) {
            const char *mode = recrash ? "twice" : "once";
            if (interrupt_save)
                mode = variant ? "after" : "before";
            for (int discard = 0; discard < 2; discard++) {
                Case *c = &cases[n++];
                *c = (Case){ .seconds = delays[i], .named = interrupt_save || !variant,
                             .save = !discard, .mode = mode };
                sandbox(c, self, editor, library);
            }
        }
    }
    gboolean passed = TRUE;
    for (guint i = 0; i < n; i++) {
        Case *c = &cases[i];
        gboolean ok = wait_for(c->pid, "W5 sandbox", c->until, 0);
        g_print("%ds %s → crash %s%s → %s: %s\n", c->seconds, c->named ? "named" : "untitled",
                c->mode, cutting(c) ? " rename" : "", c->save ? "save" : "discard", ok ? "PASS" : "FAIL");
        passed &= ok;
    }
    return passed && !interrupted ? 0 : 1;
}
