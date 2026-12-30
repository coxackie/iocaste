/* Exercise the public edit command without linking any notebook code. */
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <yyjson.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_doc, yyjson_doc_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_mut_doc, yyjson_mut_doc_free)

static const char *lines[] = {"λ = \"quoted\"\r\n", "edit 0\n"};

static yyjson_doc *expected_edit(char *input, gsize length, const char *text, size_t *index, GError **error)
{
    /* Compare numeric tokens, including their spelling, never doubles or
     * machine-sized integers. The reader does not modify the input bytes. */
    yyjson_read_err detail;
    g_autoptr(yyjson_doc) original = yyjson_read_opts(input, length, YYJSON_READ_NUMBER_AS_RAW, NULL, &detail);
    if (!original) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "JSON at byte %zu: %s", detail.pos, detail.msg);
        return NULL;
    }
    g_autoptr(yyjson_mut_doc) doc = yyjson_doc_mut_copy(original, NULL);
    g_assert_nonnull(doc);
    g_clear_pointer(&original, yyjson_doc_free);
    yyjson_mut_val *cells = yyjson_mut_obj_get(yyjson_mut_doc_get_root(doc), "cells");
    yyjson_mut_val *cell;
    size_t i, n;
    yyjson_mut_arr_foreach(cells, i, n, cell) {
        yyjson_mut_val *type = yyjson_mut_obj_get(cell, "cell_type");
        if (!yyjson_mut_equals_str(type, "code") && !yyjson_mut_equals_str(type, "markdown") &&
            !yyjson_mut_equals_str(type, "raw"))
            continue;
        *index = i;
        yyjson_mut_val *source = yyjson_mut_obj_get(cell, "source");
        yyjson_mut_val *replacement = yyjson_mut_is_arr(source)
            ? yyjson_mut_arr_with_str(doc, lines, G_N_ELEMENTS(lines)) : yyjson_mut_str(doc, text);
        if (!yyjson_mut_obj_replace(cell, yyjson_mut_str(doc, "source"), replacement)) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "missing source at cell %zu", i);
            return NULL;
        }
        yyjson_doc *expected = yyjson_mut_doc_imut_copy(doc, NULL);
        g_assert_nonnull(expected);
        return expected;
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "no editable cell");
    return NULL;
}

static gboolean check(const char *editor, const char *path, const char *target, GError **error)
{
    g_autofree char *original = NULL;
    gsize length;
    if (!g_file_get_contents(path, &original, &length, error))
        return FALSE;
    size_t index;
    g_autofree char *text = g_strconcat(lines[0], lines[1], NULL);
    g_autoptr(yyjson_doc) expected = expected_edit(original, length, text, &index, error);
    if (!expected)
        return FALSE;
    g_autofree char *number = g_strdup_printf("%zu", index);
    g_autoptr(GSubprocess) edit = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, error,
        editor, "edit", path, number, text, target, NULL);
    if (!edit || !g_subprocess_wait_check(edit, NULL, error))
        return FALSE;

    g_autofree char *after = NULL;
    gsize size;
    if (!g_file_get_contents(path, &after, &size, error))
        return FALSE;
    if (length != size || memcmp(original, after, size)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "editor modified the input bytes");
        return FALSE;
    }
    g_clear_pointer(&original, g_free);
    g_clear_pointer(&after, g_free);
    yyjson_read_err detail;
    g_autoptr(yyjson_doc) actual = yyjson_read_file(target, YYJSON_READ_NUMBER_AS_RAW, NULL, &detail);
    if (!actual) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "output at byte %zu: %s", detail.pos, detail.msg);
        return FALSE;
    }
    if (!yyjson_equals(yyjson_doc_get_root(expected), yyjson_doc_get_root(actual))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "unexpected notebook after editing cell %zu", index);
        return FALSE;
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc < 2 || g_str_has_prefix(argv[1], "--")) {
        g_printerr("Usage: roundtrip IOCASTE [EXTRA.ipynb ...]\n");
        return argc == 2 && g_str_equal(argv[1], "--help") ? 0 : 2;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GDir) fixtures = g_dir_open("tests/fixtures", 0, &error);
    g_assert_no_error(error);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    const char *name;
    while ((name = g_dir_read_name(fixtures))) {
        if (g_str_has_suffix(name, ".ipynb"))
            g_ptr_array_add(paths, g_build_filename("tests/fixtures", name, NULL));
    }
    g_ptr_array_sort_values(paths, (GCompareFunc)g_strcmp0);
    for (int i = 2; i < argc; i++)
        g_ptr_array_add(paths, g_strdup(argv[i]));

    g_autofree char *dir = g_dir_make_tmp("iocaste-roundtrip-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *target = g_build_filename(dir, "0.ipynb", NULL);
    for (guint i = 0; i < paths->len; i++) {
        const char *path = g_ptr_array_index(paths, i);
        if (!check(argv[1], path, target, &error)) {
            g_printerr("%s: %s: %s\n", argv[1], path, error->message);
            g_unlink(target);
            g_rmdir(dir);
            return 1;
        }
        g_assert_cmpint(g_unlink(target), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_autofree char *label = g_path_get_basename(argv[1]);
    g_print("%s: %u notebooks passed\n", label, paths->len);
    return 0;
}
