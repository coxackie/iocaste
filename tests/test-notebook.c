#include "notebook.h"
#include "storage.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <signal.h>
#include <stdarg.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#define V4(cells) "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":[" cells "]}"
#define CODE "\"cell_type\":\"code\",\"metadata\":{},\"source\":[],\"outputs\":[]"

static IocNotebook *parse(const char *text)
{
    g_autoptr(GError) error = NULL;
    IocNotebook *book = ioc_notebook_parse(text, strlen(text), &error);
    g_assert_no_error(error);
    g_assert_nonnull(book);
    return book;
}

static IocNotebook *open_book(const char *path)
{
    g_autoptr(GError) error = NULL;
    IocNotebook *book = ioc_notebook_open(path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(book);
    return book;
}

static char *read_file(const char *path)
{
    char *text;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    return text;
}

static void blank(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_null(ioc_notebook_path(book));
    g_assert_null(ioc_notebook_kernel(book));
    g_assert_cmpuint(ioc_notebook_minor(book), ==, 5);
    g_assert_false(ioc_notebook_save(book, NULL));
    g_assert_cmpuint(ioc_notebook_count(book), ==, 1);
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_cmpstr(ioc_cell_kind(cell), ==, "code");
    g_assert_true(g_uuid_string_is_valid(ioc_cell_id(cell)));
    g_assert_cmpuint(ioc_cell_source(cell)->len, ==, 0);
    g_assert_true(ioc_notebook_remove(book, 0));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) reopened = parse(json);
    g_assert_cmpuint(ioc_notebook_count(reopened), ==, 0);
    g_assert_null(ioc_notebook_cell(reopened, 0));
}

static void unchanged(gconstpointer data)
{
    const char *path = data;
    g_autofree char *original = read_file(path);
    g_autoptr(IocNotebook) book = open_book(path);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, original);
}

static void mixed(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/mixed.ipynb");
    g_assert_cmpstr(ioc_notebook_kernel(book), ==, "python3");
    g_assert_cmpuint(ioc_notebook_count(book), ==, 4);
    IocCell *intro = ioc_notebook_cell(book, 0);
    g_assert_cmpstr(ioc_cell_source(intro)->str, ==, "# Δοκιμή\n![dot](attachment:dot.png)");
    IocCell *code = ioc_notebook_cell(book, 1);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(code, &count));
    g_assert_cmpuint(count, ==, 27);
    g_assert_cmpuint(ioc_cell_output_count(code), ==, 5);
    g_assert_false(ioc_cell_execution_count(ioc_notebook_cell(book, 3), &count));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(book, 2))->str, ==, "\\alpha\r\n\\beta");
    g_assert_true(ioc_cell_set_source(code, "π = 3.14", -1, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(json, "123456789012345678901234567890"));
    g_assert_nonnull(strstr(json, "application/vnd.example+json"));
    g_assert_nonnull(strstr(json, "dot.png"));
    g_autoptr(IocNotebook) reloaded = parse(json);
    IocCell *saved = ioc_notebook_cell(reloaded, 1);
    g_assert_cmpstr(ioc_cell_source(saved)->str, ==, "π = 3.14");
    g_assert_cmpuint(ioc_cell_output_count(saved), ==, 5);
    g_assert_true(ioc_cell_set_source(code, "6 * 7", -1, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autofree char *before = read_file(ioc_notebook_path(book));
    g_autofree char *reverted = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(before, ==, reverted);
}

static void extensions(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/extensions.ipynb");
    g_assert_cmpuint(ioc_notebook_minor(book), ==, 6);
    IocCell *diagram = ioc_notebook_cell(book, 1);
    g_assert_null(ioc_cell_source(diagram));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_cell_set_source(diagram, "bad", -1, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_move(book, 1, 0));
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 1), "one\r\ntwo\n", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(json, "1.2345678901234567890e-7"));
    g_assert_nonnull(strstr(json, "future_output"));
    g_assert_nonnull(strstr(json, "nodes"));
    g_autoptr(IocNotebook) copy = parse(json);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(copy, 0)), ==, "diagram");
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy, 1))->str, ==, "one\r\ntwo\n");
}

static void opaque_output(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/opaque-output.ipynb");
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_true(ioc_cell_set_source(cell, "changed", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(json, "1e400"));
    g_autoptr(IocNotebook) reloaded = parse(json);
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(reloaded, 0)), ==, 3);
}

static void kernel(void)
{
    const char *input = "{\"nbformat\":4,\"nbformat_minor\":5,\"cells\":[],\"metadata\":{"
                        "\"kernelspec\":{\"name\":\"py\",\"display_name\":\"Original\",\"language\":\"\","
                        "\"name\\u0000extra\":1.2345678901234567890e-7},"
                        "\"language_info\":{\"name\":\"python\",\"version\":\"3.14\"}}}\n";
    g_autoptr(IocNotebook) book = parse(input);
    g_assert_cmpstr(ioc_notebook_language(book), ==, "python");
    g_assert_true(ioc_notebook_set_kernel(book, "julia-1.12", "Julia λ", "julia", NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_cmpstr(ioc_notebook_kernel(book), ==, "julia-1.12");
    g_assert_cmpstr(ioc_notebook_language(book), ==, "julia");
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, "{\"nbformat\":4,\"nbformat_minor\":5,\"cells\":[],\"metadata\":{"
                    "\"kernelspec\":{\"name\":\"julia-1.12\",\"display_name\":\"Julia λ\",\"language\":\"julia\","
                    "\"name\\u0000extra\":1.2345678901234567890e-7},"
                    "\"language_info\":{\"name\":\"python\",\"version\":\"3.14\"}}}\n");
    g_autoptr(IocNotebook) copy = parse(json);
    g_assert_cmpstr(ioc_notebook_kernel(copy), ==, "julia-1.12");
    g_assert_cmpstr(ioc_notebook_language(copy), ==, "julia");

    g_assert_true(ioc_notebook_set_kernel(book, "py", "Changed", "other", NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_cmpstr(ioc_notebook_language(book), ==, "python");
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    g_assert_cmpstr(ioc_notebook_kernel(book), ==, "py");
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autofree char *reverted = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(reverted, ==, input);
}

static void malformed_kernel(void)
{
    const char *bad[] = {
        "\"kernelspec\":[],\"other\":true",
        "\"kernelspec\":{},\"kernel\\u0073pec\":{}",
        "\"kernelspec\":{\"name\":\"a\",\"n\\u0061me\":\"b\"}",
        "\"kernelspec\":{\"display_name\":42}",
        "\"kernelspec\":{\"language\":\"a\\u0000b\"}",
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *input = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":5,"
                                                 "\"cells\":[],\"metadata\":{%s}}", bad[i]);
        g_autoptr(IocNotebook) book = parse(input);
        g_autoptr(GError) error = NULL;
        g_assert_false(ioc_notebook_set_kernel(book, "r", "R", "R", &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
        g_assert_false(ioc_notebook_is_dirty(book));
    }

    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_set_kernel(book, "py", "Python", "python", NULL));
    g_assert_false(ioc_notebook_set_kernel(book, "", "R", "R", NULL));
    g_assert_false(ioc_notebook_set_kernel(book, "bad/id", "R", "R", NULL));
    g_assert_false(ioc_notebook_set_kernel(book, "r", "\xff", "R", NULL));
    g_assert_false(ioc_notebook_set_kernel(book, "r", "R", NULL, NULL));
    g_assert_cmpstr(ioc_notebook_kernel(book), ==, "py");
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    g_assert_null(ioc_notebook_kernel(book));
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void execution(void)
{
    const char *input = V4("{\"cell_type\":\"code\",\"source\":[\"a\",\"b\"],\"metadata\":{},"
                           "\"execution_count\":0,\"outputs\":[ {\"text\":\"a\\u0000b\", \"n\":1e400} ]}");
    g_autoptr(IocNotebook) book = parse(input);
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_autofree char *original = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(original, ==, "[{\"text\":\"a\\u0000b\",\"n\":1e400}]");
    guint64 zero = 0, count;
    g_assert_true(ioc_cell_set_execution(cell, &zero, "[{\"text\":\"a\\u0000b\",\"n\":1e401}]", NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_cell_set_execution(cell, NULL, original, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, 1);
    g_autofree char *count_only = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(count_only, ==, V4("{\"cell_type\":\"code\",\"source\":[\"a\",\"b\"],\"metadata\":{},"
                                      "\"execution_count\":null,\"outputs\":[ {\"text\":\"a\\u0000b\", \"n\":1e400} ]}"));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, 0);
    g_autofree char *empty = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(empty, ==, "[]");
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, V4("{\"cell_type\":\"code\",\"source\":[\"a\",\"b\"],\"metadata\":{},"
                                "\"execution_count\":null,\"outputs\":[]}"));

    g_assert_true(ioc_cell_set_execution(cell, &zero, original, NULL));
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 0);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autofree char *reverted = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(reverted, ==, input);
}

static void malformed_execution(void)
{
    g_autoptr(IocNotebook) book = parse(V4("{" CODE "}"));
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    guint64 number = 7, count;
    g_assert_true(ioc_cell_set_execution(cell, &number, "[{}]", NULL));
    const char *bad[] = { NULL, "", "[", "null", "{}", "[] true", "[{},null]", "[1]", "[[]]",
                          "[{\"text\":\"\xff\"}]", "[{\"x\":1,\"\\u0078\":2}]" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GError) error = NULL;
        g_assert_false(ioc_cell_set_execution(cell, NULL, bad[i], &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    }
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, number);
    g_autofree char *outputs = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(outputs, ==, "[{}]");
    IocCell *md = ioc_notebook_insert(book, 0, "markdown");
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_cell_set_execution(md, &number, "[]", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}

static void text(void)
{
    const char *input = V4("{\"cell_type\":\"markdown\",\"metadata\":{\"x\":\"a\\u0000b\"},"
                           "\"sour\\u0063e\":[\"a\\u0000\",\"b\"]}");
    g_autoptr(IocNotebook) book = parse(input);
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_cmpmem(ioc_cell_source(cell)->str, ioc_cell_source(cell)->len, "a\0b", 3);
    const char edit[] = "λ\0\"\r\n\n\\\tβ";
    g_assert_true(ioc_cell_set_source(cell, edit, sizeof edit - 1, NULL));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_cell_set_source(cell, "ok\0\xff", 4, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(json, "a\\u0000b"));
    g_autoptr(IocNotebook) copy = parse(json);
    const GString *saved = ioc_cell_source(ioc_notebook_cell(copy, 0));
    g_assert_cmpmem(saved->str, saved->len, edit, sizeof edit - 1);
}

static void structure(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *code = ioc_notebook_cell(book, 0);
    g_assert_null(ioc_notebook_insert(book, 2, "raw"));
    g_assert_null(ioc_notebook_insert(book, 0, "unknown"));
    g_assert_false(ioc_notebook_move(book, 1, 0));
    g_assert_false(ioc_notebook_remove(book, 4));
    IocCell *md = ioc_notebook_insert(book, 0, "markdown");
    g_assert_cmpstr(ioc_cell_id(md), !=, ioc_cell_id(code));
    g_assert_true(ioc_notebook_move(book, 0, 1));
    g_assert_true(ioc_notebook_cell(book, 0) == code);
    g_assert_true(ioc_notebook_remove(book, 1));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_nonnull(ioc_notebook_insert(book, 1, "raw"));
    g_assert_true(ioc_notebook_remove(book, 0));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) copy = parse(json);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(copy, 0)), ==, "raw");
}

static void permissions(void)
{
    const char *json = V4("{\"cell_type\":\"code\",\"metadata\":{\"editable\":false,\"deletable\":false,"
                          "\"jupyter\":{\"outputs_hidden\":true,\"source_hidden\":true}},\"source\":\"x\",\"outputs\":[]},"
                          "{\"cell_type\":\"raw\",\"metadata\":{\"editable\":0,\"deletable\":\"false\","
                          "\"jupyter\":{\"outputs_hidden\":1,\"source_hidden\":\"true\"}},\"source\":[]}");
    g_autoptr(IocNotebook) book = parse(json);
    IocCell *locked = ioc_notebook_cell(book, 0);
    IocCell *other = ioc_notebook_cell(book, 1);
    g_assert_false(ioc_cell_editable(locked));
    g_assert_false(ioc_cell_deletable(locked));
    g_assert_true(ioc_cell_outputs_hidden(locked));
    g_assert_true(ioc_cell_source_hidden(locked));
    g_assert_true(ioc_cell_editable(other));
    g_assert_true(ioc_cell_deletable(other));
    g_assert_false(ioc_cell_outputs_hidden(other));
    g_assert_false(ioc_cell_source_hidden(other));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_cell_set_source(locked, "bad", -1, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_false(ioc_notebook_remove(book, 0));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autoptr(IocCells) swap = NULL;
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &swap, NULL));
    g_assert_true(ioc_notebook_cell(book, 0) == other);
    g_assert_true(ioc_notebook_exchange(book, 0, 0, &swap, NULL));
    g_assert_null(swap);
    g_assert_true(ioc_notebook_cell(book, 0) == locked);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_cell_set_execution(locked, NULL, "[{}]", NULL));
    g_assert_true(ioc_notebook_remove(book, 1));
}

static void exchange(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/mixed.ipynb");
    g_autofree char *original = read_file(ioc_notebook_path(book));
    IocCell *handles[4];
    for (guint i = 0; i < 4; i++)
        handles[i] = ioc_notebook_cell(book, i);
    g_autoptr(IocCells) swap = NULL;
    g_assert_cmpuint(ioc_cells_count(NULL), ==, 0);
    g_assert_cmpuint(ioc_cells_size(NULL), ==, 0);
    ioc_cells_free(NULL);
    g_assert_true(ioc_notebook_exchange(book, 4, 0, &swap, NULL));
    g_assert_false(ioc_notebook_exchange(book, 0, 1, NULL, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_assert_true(ioc_notebook_exchange(book, 1, 2, &swap, NULL));
    g_assert_cmpuint(ioc_cells_count(swap), ==, 2);
    g_assert_cmpuint(ioc_cells_size(swap), >=, strlen(original));
    g_assert_cmpuint(ioc_notebook_count(book), ==, 2);
    g_assert_true(ioc_notebook_cell(book, 0) == handles[0]);
    g_assert_true(ioc_notebook_cell(book, 1) == handles[3]);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_cell_set_execution(handles[1], NULL, "[]", NULL));
    g_assert_false(ioc_cell_set_source(handles[2], "no", -1, NULL));
    IocCells *saved = swap;
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_notebook_exchange(book, 1, G_MAXUINT, &swap, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(ioc_notebook_exchange(book, G_MAXUINT, 0, &swap, NULL));
    g_autoptr(IocNotebook) frozen = ioc_notebook_snapshot(book);
    g_assert_false(ioc_notebook_exchange(frozen, 0, 1, &swap, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_READ_ONLY);
    g_clear_error(&error);
    g_autoptr(IocNotebook) conflict = parse(V4("{" CODE ",\"id\":\"raw\"}"));
    g_assert_false(ioc_notebook_exchange(conflict, 1, 0, &swap, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_false(ioc_notebook_is_dirty(conflict));
    g_assert_true(saved == swap);
    g_assert_cmpuint(ioc_cells_count(swap), ==, 2);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 1);
    g_assert_true(ioc_notebook_exchange(book, 1, 0, &swap, NULL));
    g_assert_null(swap);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 2);
    g_assert_false(ioc_notebook_is_dirty(book));
    for (guint i = 0; i < 4; i++)
        g_assert_true(ioc_notebook_cell(book, i) == handles[i]);
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, original);
}

static void check_splice(guint first, guint remove, guint insert, gpointer data)
{
    IocNotebook *book = data;
    g_assert_true(first == 1 || first == 5);
    g_assert_cmpuint(remove + insert, ==, first == 1 ? 2 : 1);
    g_assert_cmpuint(ioc_notebook_count(book), ==, (first == 1 ? 3 : 5) + insert);
}

static void sparse_exchange(void)
{
    const char *original = V4("{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"gap\"},\n"
        "{\"cell_type\":\"markdown\",\"metadata\":{\"x\":-0},\"source\":\"md\",\"attachments\":{\"a\":{}}},\t"
        "{" CODE ",\"id\":\"result\"},\r\n"
        "{\"cell_type\":\"raw\",\"metadata\":{\"deletable\":false},\"source\":\"gap\"}, "
        "{" CODE ",\"id\":\"gap\"},  {\"cell_type\":\"diagram\",\"metadata\":{},\"opaque\":1.200e400}");
    g_autoptr(IocNotebook) book = parse(original);
    IocCell *handles[6];
    for (guint i = 0; i < G_N_ELEMENTS(handles); i++)
        handles[i] = ioc_notebook_cell(book, i);
    const guint indices[] = { 1, 2, 5 };
    g_assert_true(ioc_cell_set_execution(handles[2], NULL, "[{\"new\":true}]", NULL));
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    g_autofree char *copy = ioc_notebook_copy_indices(book, indices, 3, NULL);
    g_assert_nonnull(strstr(copy, "\"x\":-0"));
    g_assert_nonnull(strstr(copy, "\"attachments\""));
    g_assert_nonnull(strstr(copy, "\"new\":true"));
    g_assert_nonnull(strstr(copy, "1.200e400"));
    g_assert_null(strstr(copy, "gap"));
    g_autoptr(IocCells) swap = NULL;
    guint64 revision = ioc_notebook_revision(book);
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 3, &swap, check_splice, book, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision + 1);
    g_assert_cmpuint(ioc_cells_count(swap), ==, 3);
    g_assert_cmpuint(ioc_notebook_count(book), ==, 3);
    g_assert_true(ioc_notebook_cell(book, 0) == handles[0]);
    g_assert_true(ioc_notebook_cell(book, 1) == handles[3]);
    g_assert_true(ioc_notebook_cell(book, 2) == handles[4]);
    g_assert_false(ioc_cell_set_execution(handles[2], NULL, "[]", NULL));
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "sparse.ipynb", NULL);
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 3, &swap, check_splice, book, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision + 2);
    g_assert_null(swap);
    for (guint i = 0; i < G_N_ELEMENTS(handles); i++)
        g_assert_true(ioc_notebook_cell(book, i) == handles[i]);
    g_autofree char *restored = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(restored, ==, before);
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 3, &swap, NULL, NULL, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void invalid_indices(void)
{
    g_autoptr(IocNotebook) book = parse(V4("{" CODE "},{" CODE "},{" CODE ",\"id\":\"last\"}"));
    g_autoptr(IocCells) swap = NULL;
    const guint bad[][2] = { { 0, 0 }, { 2, 1 }, { 0, 3 }, { 1, G_MAXUINT } };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_notebook_copy_indices(book, bad[i], 2, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_clear_error(&error);
        g_assert_false(ioc_notebook_exchange_indices(book, bad[i], 2, &swap, NULL, NULL, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_assert_null(swap);
    }
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    const guint indices[] = { 0, 2 };
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 2, &swap, NULL, NULL, NULL));
    IocCells *saved = swap;
    g_autoptr(IocNotebook) conflict = parse(V4("{" CODE ",\"id\":\"last\"}"));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_notebook_exchange_indices(conflict, indices, 2, &swap, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_false(ioc_notebook_is_dirty(conflict));
    g_assert_false(ioc_notebook_exchange_indices(book, indices, 1, &swap, NULL, NULL, NULL));
    g_assert_false(ioc_notebook_exchange_indices(book, bad[2], 2, &swap, NULL, NULL, NULL));
    g_assert_true(swap == saved);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 1);
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 2, &swap, NULL, NULL, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void exchange_saves(void)
{
    const char *original = " \r\n" V4("\n  {\"cell_type\":\"diagram\",\"metadata\":{},\"x\":-0} ,\t"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":[\"\\u03bb\"],\"outputs\":[ {\"n\":1.00e400} ]},\r\n"
        "  {\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"a\",\"attachments\":{\"a\":{}}}\n") "\t";
    g_autoptr(IocNotebook) book = parse(original);
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "undo.ipynb", NULL);
    IocCell *code = ioc_notebook_cell(book, 1);
    g_autoptr(IocCells) swap = NULL;
    g_assert_true(ioc_notebook_exchange(book, 0, 3, &swap, NULL));
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *empty = read_file(path);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_exchange(book, 0, 0, &swap, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_cell(book, 1) == code);
    g_assert_nonnull(ioc_cell_attachments(ioc_notebook_cell(book, 2)));
    g_assert_false(ioc_notebook_snapshot_fits(book, strlen(original) - 1));
    g_autofree char *restored = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(restored, ==, original);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_assert_true(ioc_notebook_exchange(book, 0, 3, &swap, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autofree char *redone = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(redone, ==, empty);
    g_assert_true(ioc_notebook_save(snapshot, NULL));
    g_assert_false(ioc_notebook_rebase(book, snapshot));
    g_autofree char *disk = read_file(path);
    g_assert_cmpstr(disk, ==, original);
    g_clear_pointer(&book, ioc_notebook_free);
    g_clear_pointer(&snapshot, ioc_notebook_free);
    book = parse(V4(""));
    g_assert_true(ioc_notebook_exchange(book, 0, 0, &swap, NULL));
    g_assert_true(ioc_notebook_cell(book, 1) == code);
    g_assert_cmpuint(ioc_cell_output_count(code), ==, 1);
    g_assert_true(ioc_cell_set_source(code, "changed", -1, NULL));
    g_autofree char *changed = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(changed, "[ {\"n\":1.00e400} ]"));
    g_assert_nonnull(strstr(changed, "[\"changed\"]"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void clipboard(void)
{
    g_autoptr(IocNotebook) src = open_book("tests/fixtures/extensions.ipynb");
    IocCell *code = ioc_notebook_cell(src, 0);
    guint64 number = G_MAXUINT64, count;
    const char *result = "[{\"opaque\":1.234e400,\"text\":\"a\\u0000b\"}]";
    g_assert_true(ioc_cell_set_execution(code, &number, result, NULL));
    g_assert_true(ioc_cell_set_source(code, "λ\0b", 4, NULL));
    IocCell *extra = ioc_notebook_insert(src, 3, "markdown");
    g_assert_true(ioc_cell_set_source(extra, "# inserted", -1, NULL));
    g_assert_true(ioc_cell_set_slide_type(extra, "fragment", NULL, NULL));
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(src);
    g_assert_true(ioc_cell_set_slide_type(extra, "notes", NULL, NULL));
    g_autofree char *json = ioc_notebook_copy_cells(snapshot, 0, 4, NULL);
    g_assert_nonnull(strstr(json, "\"source\":{\"nodes\":[1,2]},\"custom_cell\":true"));
    g_assert_nonnull(strstr(json, result));
    g_assert_nonnull(strstr(json, "\"custom_cell\":false"));
    g_assert_nonnull(strstr(json, "# inserted"));
    g_assert_nonnull(strstr(json, "AA=="));
    g_assert_null(ioc_cells_paste(snapshot, json, NULL));
    g_autoptr(IocNotebook) book = parse(V4("{" CODE ",\"id\":\"a\"}"));
    IocCell *original = ioc_notebook_cell(book, 0);
    g_autoptr(IocCells) swap = ioc_cells_paste(book, json, NULL);
    g_assert_cmpuint(ioc_cells_count(swap), ==, 4);
    g_assert_cmpuint(ioc_cells_size(swap), >, strlen(json));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_assert_true(ioc_notebook_exchange(book, 0, 0, &swap, NULL));
    g_assert_true(ioc_notebook_cell(book, 4) == original);
    for (guint i = 0; i < 4; i++) {
        IocCell *pasted = ioc_notebook_cell(book, i);
        g_assert_true(g_uuid_string_is_valid(ioc_cell_id(pasted)));
        g_assert_cmpstr(ioc_cell_id(pasted), !=, ioc_cell_id(ioc_notebook_cell(src, i)));
    }
    g_clear_pointer(&src, ioc_notebook_free);
    g_clear_pointer(&snapshot, ioc_notebook_free);
    g_clear_pointer(&json, g_free);
    code = ioc_notebook_cell(book, 0);
    g_assert_cmpmem(ioc_cell_source(code)->str, ioc_cell_source(code)->len, "λ\0b", 4);
    g_assert_true(ioc_cell_execution_count(code, &count));
    g_assert_cmpuint(count, ==, number);
    g_assert_null(ioc_cell_source(ioc_notebook_cell(book, 1)));
    g_assert_nonnull(ioc_cell_attachments(ioc_notebook_cell(book, 2)));
    g_autofree char *again = ioc_notebook_copy_cells(book, 0, 4, NULL);
    g_assert_nonnull(strstr(again, ioc_cell_id(code)));
    g_assert_nonnull(strstr(again, result));
    g_assert_nonnull(strstr(again, "\"source\":{\"nodes\":[1,2]},\"custom_cell\":true"));
    g_autoptr(IocCells) more = ioc_cells_paste(book, again, NULL);
    g_assert_true(ioc_notebook_exchange(book, 5, 0, &more, NULL));
    g_autofree char *saved = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) check = parse(saved);
    g_assert_cmpuint(ioc_notebook_count(check), ==, 9);
    g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(check, 3)), ==, "fragment");
    g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(check, 8)), ==, "fragment");
    g_assert_null(ioc_notebook_kernel(check));
    g_assert_cmpstr(ioc_cell_id(ioc_notebook_cell(check, 0)), ==, ioc_cell_id(code));
    g_assert_cmpstr(ioc_cell_id(ioc_notebook_cell(check, 5)), !=, ioc_cell_id(code));
    g_assert_true(ioc_notebook_exchange(book, 5, 4, &more, NULL));
    g_assert_true(ioc_notebook_exchange(book, 0, 4, &swap, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_cell(book, 0) == original);
}

static void invalid_clipboard(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    const char *bad[] = {
        NULL, "", "[", "null", "{}", "[]", "[1]", "[{}]", "[{" CODE "},null]", "[{" CODE "}] []",
        "[{" CODE ",\"id\":\"bad id\"}]", "[{" CODE ",\"id\":\"a\"},{" CODE ",\"id\":\"a\"}]",
        "[{" CODE ",\"sour\\u0063e\":[]}]", "[{" CODE ",\"x\":\"\xff\"}]",
        "[{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"bad\"}]",
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_cells_paste(book, bad[i], &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    }
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_cells_paste(book, "[{" CODE ",\"attachments\":{\"blob\":{}}}]", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "attachments"));
    g_clear_error(&error);
    g_assert_null(ioc_notebook_copy_cells(book, 1, G_MAXUINT, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void convert_cells(void)
{
    const char *before = V4("{ \"outp\\u0075ts\":[{\"old\":true}], \"execution_count\":3,"
        " \"cell_type\" : \"code\",\"id\":\"a\",\"metadata\":{ \"x\" : 1.200e400 },"
        "\"sour\\u0063e\":[\"\\u03bb\", \"b\"],\"future\": [ -0, \"\\u0000\" ] },"
        "{\"cell_type\":\"markdown\",\"id\":\"b\",\"attachments\":{},\"metadata\":{},\"source\":\"x\"}");
    g_autoptr(IocNotebook) book = parse(before);
    IocCell *a = ioc_notebook_cell(book, 0);
    IocCell *b = ioc_notebook_cell(book, 1);
    g_assert_true(ioc_cell_set_source(b, "x\0y", 3, NULL));
    g_assert_true(ioc_cell_set_execution(a, NULL, "[{\"later\":true}]", NULL));
    guint64 rev = ioc_notebook_revision(book);
    g_autoptr(IocCells) swap = ioc_cells_transform(book, 0, 2, "raw", 0, NULL);
    g_assert_cmpuint(ioc_cells_count(swap), ==, 2);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev);
    g_assert_true(ioc_notebook_cell(book, 0) == a);
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &swap, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 1);
    g_autofree char *converted = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(converted, ==, V4("{ \"cell_type\" : \"raw\",\"id\":\"a\",\"metadata\":{ \"x\" : 1.200e400 },"
        "\"sour\\u0063e\":[\"\\u03bb\", \"b\"],\"future\": [ -0, \"\\u0000\" ] },"
        "{\"cell_type\":\"raw\",\"id\":\"b\",\"attachments\":{},\"metadata\":{},\"source\":\"x\\u0000y\"}"));
    g_autoptr(IocCells) to_code = ioc_cells_transform(book, 0, 2, "code", 0, NULL);
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &to_code, NULL));
    g_autofree char *as_code = ioc_notebook_serialize(book, NULL);
    g_assert_null(strstr(as_code, "attachments"));
    g_assert_nonnull(strstr(as_code, "\"execution_count\":null,\"outputs\":[]"));
    g_autoptr(IocNotebook) reloaded = parse(as_code);
    g_assert_cmpstr(ioc_cell_kind(ioc_notebook_cell(reloaded, 1)), ==, "code");
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &swap, NULL));
    g_assert_true(ioc_notebook_cell(book, 0) == a);
    g_assert_true(ioc_notebook_cell(book, 1) == b);
    g_autoptr(IocCells) mixed = ioc_cells_transform(book, 0, 2, "code", 0, NULL);
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &mixed, NULL));
    g_autofree char *results = ioc_cell_outputs_json(ioc_notebook_cell(book, 0));
    g_assert_cmpstr(results, ==, "[{\"later\":true}]");
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &mixed, NULL));
    guint64 three = 3;
    g_assert_true(ioc_cell_set_execution(a, &three, "[{\"old\":true}]", NULL));
    g_assert_true(ioc_cell_set_source(b, "x", -1, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void split_merge(void)
{
    const char *before = V4("{\"cell_type\":\"code\",\"id\":\"keep\",\"metadata\":{\"x\":true},"
        "\"source\":\"λ\\u0000β\",\"future\":[1e400],\"outputs\":[{}],\"execution_count\":0},{" CODE "}");
    g_autoptr(IocNotebook) book = parse(before);
    IocCell *original = ioc_notebook_cell(book, 0);
    IocCell *after = ioc_notebook_cell(book, 1);
    g_autoptr(IocCells) split = ioc_cells_transform(book, 0, 1, "split", 3, NULL);
    g_assert_cmpuint(ioc_cells_count(split), ==, 2);
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &split, NULL));
    IocCell *left = ioc_notebook_cell(book, 0);
    IocCell *right = ioc_notebook_cell(book, 1);
    g_assert_true(ioc_notebook_cell(book, 2) == after);
    g_assert_cmpstr(ioc_cell_id(left), ==, "keep");
    g_assert_true(g_uuid_string_is_valid(ioc_cell_id(right)));
    g_assert_cmpmem(ioc_cell_source(left)->str, ioc_cell_source(left)->len, "λ\0", 3);
    g_assert_cmpstr(ioc_cell_source(right)->str, ==, "β");
    guint64 count;
    g_assert_false(ioc_cell_execution_count(left, &count));
    g_assert_false(ioc_cell_execution_count(right, &count));
    g_assert_cmpuint(ioc_cell_output_count(left), ==, 0);
    g_assert_cmpuint(ioc_cell_output_count(right), ==, 0);
    g_assert_true(ioc_cell_set_source(right, "β\r\n", -1, NULL));
    g_assert_true(ioc_cell_set_execution(right, NULL, "[{\"lost\":true}]", NULL));
    g_autoptr(IocCells) merge = ioc_cells_transform(book, 0, 3, "merge", 0, NULL);
    g_assert_cmpuint(ioc_cells_count(merge), ==, 1);
    g_assert_true(ioc_notebook_exchange(book, 0, 3, &merge, NULL));
    g_autofree char *joined = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(joined, ==, V4("{\"cell_type\":\"code\",\"id\":\"keep\",\"metadata\":{\"x\":true},"
        "\"source\":\"λ\\u0000\\nβ\\r\\n\\n\",\"future\":[1e400],\"outputs\":[],\"execution_count\":null}"));
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &merge, NULL));
    g_assert_true(ioc_notebook_cell(book, 1) == right);
    g_assert_cmpuint(ioc_cell_output_count(right), ==, 1);
    g_assert_true(ioc_notebook_exchange(book, 0, 2, &split, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_cell(book, 0) == original);
    g_autofree char *restored = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(restored, ==, before);
}

#define ROLE(type) "\"slideshow\":{\"slide_type\":\"" type "\"}"
#define HIDDEN "\"jupyter\":{\"source_hidden\":true,\"outputs_hidden\":true}"
#define LATEX "\"raw_mimetype\":\"text/latex\""
#define FORMAT(type) "\"format\":\"" type "\""

static void slide_markers(void)
{
    const struct { const char *meta, *role; } cases[] = {
        { "", "-" }, { "\"slideshow\":{\"owner\":42}", "-" }, { ROLE(""), "-" }, { ROLE("-"), "-" },
        { ROLE("slide"), "slide" }, { ROLE("subslide"), "subslide" }, { ROLE("fragment"), "fragment" },
        { ROLE("n\\u006ftes"), "notes" }, { ROLE("skip"), "skip" },
        { ROLE("Notes"), NULL }, { ROLE(" skip "), NULL }, { ROLE("future"), NULL },
        { ROLE("notes\\u0000"), NULL }, { "\"slideshow\":[]", NULL }, { "\"slideshow\":false", NULL },
        { "\"slideshow\":{\"slide_type\":null}", NULL }, { "\"slideshow\":{\"slide_type\":[\"skip\"]}", NULL },
        { "\"slideshow\":{\"slide_type\":\"\",\"slide_\\u0074ype\":\"notes\"}", NULL },
        { "\"slides\\u0068ow\":{}," ROLE("skip"), NULL },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *json = g_strdup_printf(V4("{\"cell_type\":\"markdown\",\"metadata\":{%s},\"source\":[]}"), cases[i].meta);
        g_autoptr(IocNotebook) book = parse(json);
        IocCell *cell = ioc_notebook_cell(book, 0);
        g_assert_cmpstr(ioc_cell_slide_type(cell), ==, cases[i].role);
        g_assert_false(ioc_cell_raw_plain(cell));
        g_autoptr(IocSlideEdit) edit = NULL;
        g_autoptr(GError) error = NULL;
        if (cases[i].role) {
            g_assert_true(ioc_cell_set_slide_type(cell, cases[i].role, &edit, &error));
            if (g_str_equal(cases[i].role, "-"))
                g_assert_true(ioc_cell_set_slide_type(cell, "", &edit, &error));
            g_assert_no_error(error);
        } else {
            g_assert_false(ioc_cell_set_slide_type(cell, "slide", &edit, &error));
            g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
            g_clear_error(&error);
            g_assert_null(ioc_cells_transform(book, 0, 1, "split", 0, &error));
            g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
        }
        g_assert_null(edit);
        g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
        g_autofree char *after = ioc_notebook_serialize(book, NULL);
        g_assert_cmpstr(after, ==, json);
    }
}

static void raw_targets(void)
{
    const struct { const char *meta; gboolean plain, splittable; } cases[] = {
        { "", TRUE, TRUE }, { "\"raw_mimetype\":\"\"", TRUE, TRUE },
        { "\"raw_mimetype\":\"text/plain\"", TRUE, TRUE }, { LATEX, FALSE, TRUE },
        { "\"raw_mimetype\":\"text/html\"", FALSE, TRUE },
        { "\"raw_mimetype\":\"text/plain\\u0000\"", FALSE, FALSE },
        { "\"raw_mimetype\":null", FALSE, FALSE },
        { "\"raw_mime\\u0074ype\":\"\"," LATEX, FALSE, FALSE },
        { FORMAT("text/html"), FALSE, TRUE }, { FORMAT("text/plain"), TRUE, TRUE },
        { FORMAT(""), TRUE, TRUE }, { FORMAT("text/plain\\u0000"), FALSE, FALSE },
        { "\"format\":null", FALSE, FALSE }, { "\"for\\u006dat\":\"\"," FORMAT(""), FALSE, FALSE },
        { FORMAT("text/plain") ",\"raw_mimetype\":\"\"", TRUE, TRUE },
        { FORMAT("text/plain") "," LATEX, FALSE, TRUE },
        { FORMAT("text/html") ",\"raw_mimetype\":\"text/plain\"", FALSE, TRUE },
        { "\"jupyter\":{\"source_hidden\":false,\"source_hidden\":true}", TRUE, FALSE },
        { "\"jupyter\":{\"outputs_hidden\":1}", TRUE, FALSE },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *json = g_strdup_printf(V4("{\"cell_type\":\"raw\",\"metadata\":{%s},\"source\":\"ab\"}"), cases[i].meta);
        g_autoptr(IocNotebook) book = parse(json);
        g_assert_cmpint(ioc_cell_raw_plain(ioc_notebook_cell(book, 0)), ==, cases[i].plain);
        g_autoptr(GError) error = NULL;
        g_autoptr(IocCells) split = ioc_cells_transform(book, 0, 1, "split", 1, &error);
        if (!cases[i].splittable) {
            g_assert_null(split);
            g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
            g_assert_false(ioc_notebook_is_dirty(book));
            continue;
        }
        g_assert_no_error(error);
        g_assert_cmpuint(ioc_cells_count(split), ==, 2);
        g_assert_true(ioc_notebook_exchange(book, 0, 1, &split, NULL));
        g_assert_cmpint(ioc_cell_raw_plain(ioc_notebook_cell(book, 1)), ==, cases[i].plain);
        g_autoptr(IocCells) merge = ioc_cells_transform(book, 0, 2, "merge", 0, &error);
        g_assert_no_error(error);
        g_assert_true(ioc_notebook_exchange(book, 0, 2, &merge, NULL));
        g_autofree char *after = ioc_notebook_copy_cells(book, 0, 1, NULL);
        g_autofree char *metadata = g_strdup_printf("\"metadata\":{%s}", cases[i].meta);
        g_assert_nonnull(strstr(after, metadata));
    }
}

static void slide_split(void)
{
    const char *roles[] = { "notes", "skip", "slide", "subslide", "fragment", "-", "" };
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        g_autofree char *before = g_strdup_printf(V4("{\"cell_type\":\"raw\",\"id\":\"keep\",\"source\":\"ab\","
            "\"metadata\":{" LATEX "," FORMAT("text/html") "," HIDDEN ","
            "\"slideshow\":{\"owner\":1.200e400,\"slide_type\":\"%s\"},\"extra\":1}}"), roles[i]);
        g_autoptr(IocNotebook) book = parse(before);
        IocCell *original = ioc_notebook_cell(book, 0);
        g_autoptr(IocCells) split = ioc_cells_transform(book, 0, 1, "split", 1, NULL);
        g_assert_cmpuint(ioc_cells_count(split), ==, 2);
        g_assert_true(ioc_notebook_exchange(book, 0, 1, &split, NULL));
        g_autofree char *json = ioc_notebook_serialize(book, NULL);
        g_autoptr(IocNotebook) copy = parse(json);
        IocCell *a = ioc_notebook_cell(copy, 0), *b = ioc_notebook_cell(copy, 1);
        g_assert_cmpstr(ioc_cell_id(a), ==, "keep");
        g_assert_true(g_uuid_string_is_valid(ioc_cell_id(b)));
        g_assert_cmpstr(ioc_cell_slide_type(a), ==, ioc_cell_slide_type(original));
        g_assert_cmpstr(ioc_cell_slide_type(b), ==, i < 2 ? roles[i] : "-");
        g_assert_true(ioc_cell_source_hidden(a) && ioc_cell_source_hidden(b));
        g_assert_true(ioc_cell_outputs_hidden(a) && ioc_cell_outputs_hidden(b));
        g_autofree char *tail = ioc_notebook_copy_cells(copy, 1, 1, NULL);
        g_assert_nonnull(strstr(tail, LATEX));
        g_assert_nonnull(strstr(tail, FORMAT("text/html")));
        g_assert_null(strstr(tail, "owner"));
        g_assert_null(strstr(tail, "extra"));
        g_autoptr(IocCells) merge = ioc_cells_transform(copy, 0, 2, "merge", 0, NULL);
        g_assert_cmpuint(ioc_cells_count(merge), ==, 1);
        g_assert_true(ioc_notebook_exchange(copy, 0, 2, &merge, NULL));
        IocCell *joined = ioc_notebook_cell(copy, 0);
        g_assert_cmpstr(ioc_cell_source(joined)->str, ==, "a\nb");
        g_assert_cmpstr(ioc_cell_slide_type(joined), ==, ioc_cell_slide_type(original));
        g_autofree char *after = ioc_notebook_serialize(copy, NULL);
        g_assert_nonnull(strstr(after, "\"owner\":1.200e400"));
        g_assert_true(ioc_notebook_exchange(book, 0, 2, &split, NULL));
        g_assert_true(ioc_notebook_cell(book, 0) == original);
        g_assert_false(ioc_notebook_is_dirty(book));
    }
}

static void slide_merge(void)
{
    const struct { const char *a, *b, *problem; } pairs[] = {
        { ROLE("slide"), ROLE(""), NULL }, { ROLE("fragment"), ROLE("-"), NULL },
        { ROLE("subslide"), "", NULL }, { ROLE("notes"), ROLE("notes"), NULL },
        { ROLE("skip"), ROLE("skip"), NULL }, { HIDDEN, HIDDEN, NULL },
        { "\"deletable\":false", "", NULL },
        { "", ROLE("slide"), "slide" }, { "", ROLE("subslide"), "subslide" },
        { ROLE("fragment"), ROLE("fragment"), "fragment" },
        { "", ROLE("skip"), "skip" }, { ROLE("skip"), "", "skip" },
        { ROLE("notes"), ROLE("skip"), "notes" }, { ROLE("skip"), ROLE("notes"), "notes" },
        { ROLE("notes"), ROLE("-"), "notes" }, { ROLE("-"), ROLE("notes"), "notes" },
        { HIDDEN, "", "visibility" }, { "", HIDDEN, "visibility" },
        { "\"jupyter\":{\"outputs_hidden\":true}", "", "visibility" },
        { "", "\"jupyter\":{\"source_hidden\":true}", "visibility" },
        { "", "\"jupyter\":{\"source_hidden\":false}", "visibility" },
        { "", "\"jupyter\":{\"outputs_hidden\":false}", "visibility" },
        { "\"jupyter\":{\"source_hidden\":false}", "\"jupyter\":{\"source_hidden\":false}", NULL },
        { LATEX, "", "raw" }, { "", LATEX, "raw" },
        { LATEX, "\"raw_mimetype\":\"text/html\"", "raw" },
        { FORMAT(""), "", "raw" }, { "", FORMAT(""), "raw" },
        { FORMAT("text/latex"), LATEX, "raw" },
        { FORMAT("text/plain"), FORMAT("text/plain") ",\"raw_mimetype\":\"\"", "raw" },
        { LATEX "," FORMAT(""), LATEX "," FORMAT("text/plain"), "raw" },
        { FORMAT("text/html"), FORMAT("text/html") ",\"extra\":1", "metadata" },
        { "", "\"slideshow\":{\"slide_type\":\"\",\"owner\":42}", "metadata" },
        { "", "\"jupyter\":{\"other\":null}", "metadata" },
        { "", ROLE("-") ",\"tags\":[]", "metadata" },
        { ROLE("future"), "", "slide" }, { "", "\"slideshow\":null", "slide" },
        { "\"editable\":false", "", "editable" }, { "", "\"editable\":false", "editable" },
        { "", "\"deletable\":false", "delet" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(pairs); i++) {
        g_autofree char *input = g_strdup_printf(V4("{\"cell_type\":\"raw\",\"metadata\":{%s},\"source\":\"a\"},"
            "{\"cell_type\":\"raw\",\"metadata\":{%s},\"source\":\"b\"}"), pairs[i].a, pairs[i].b);
        g_autoptr(IocNotebook) book = parse(input);
        g_autoptr(GError) error = NULL;
        g_autoptr(IocCells) merge = ioc_cells_transform(book, 0, 2, "merge", 0, &error);
        if (pairs[i].problem) {
            g_assert_null(merge);
            g_assert_nonnull(error);
            g_assert_nonnull(strstr(error->message, pairs[i].problem));
        } else {
            g_assert_no_error(error);
            g_assert_cmpuint(ioc_cells_count(merge), ==, 1);
        }
        g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
        g_assert_false(ioc_notebook_is_dirty(book));
    }
}

static void attachments(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/mixed.ipynb");
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_cells_transform(book, 0, 2, "code", 0, &error));
    g_assert_nonnull(strstr(error->message, "attachments"));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autoptr(IocCells) swap = ioc_cells_transform(book, 0, 1, "raw", 0, NULL);
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &swap, NULL));
    g_assert_nonnull(ioc_cell_attachments(ioc_notebook_cell(book, 0)));
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &swap, NULL));
    const GString *source = ioc_cell_source(ioc_notebook_cell(book, 0));
    const gsize offsets[] = { 0, strlen("# Δοκιμή\n"), source->len };
    for (guint i = 0; i < G_N_ELEMENTS(offsets); i++) {
        g_autoptr(IocCells) parts = ioc_cells_transform(book, 0, 1, "split", offsets[i], NULL);
        g_assert_true(ioc_notebook_exchange(book, 0, 1, &parts, NULL));
        IocCell *first = ioc_notebook_cell(book, 0);
        IocCell *second = ioc_notebook_cell(book, 1);
        g_assert_cmpuint(ioc_cell_source(first)->len, ==, offsets[i]);
        g_assert_cmpuint(ioc_cell_source(second)->len, ==, source->len - offsets[i]);
        g_assert_nonnull(yyjson_obj_get(ioc_cell_attachments(first), "dot.png"));
        g_assert_nonnull(yyjson_obj_get(ioc_cell_attachments(second), "dot.png"));
        g_assert_true(ioc_notebook_exchange(book, 0, 2, &parts, NULL));
        g_assert_false(ioc_notebook_is_dirty(book));
    }
}

static void legacy_ranges(void)
{
    g_autoptr(IocNotebook) book = parse("{\"nbformat\":4,\"nbformat_minor\":2,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":[ \"a\", \"\\u0062\" ]}]}");
    g_assert_true(ioc_cell_set_slide_type(ioc_notebook_cell(book, 0), "notes", NULL, NULL));
    g_autoptr(IocCells) split = ioc_cells_transform(book, 0, 1, "split", 2, NULL);
    g_assert_cmpuint(ioc_cells_count(split), ==, 2);
    g_assert_true(ioc_notebook_exchange(book, 0, 1, &split, NULL));
    g_autofree char *copy = ioc_notebook_copy_cells(book, 0, 2, NULL);
    g_assert_nonnull(strstr(copy, "[ \"a\", \"\\u0062\" ]"));
    g_assert_null(strstr(copy, "\"id\""));
    g_autoptr(IocCells) paste = ioc_cells_paste(book, copy, NULL);
    g_assert_cmpuint(ioc_cells_count(paste), ==, 2);
    g_assert_true(ioc_notebook_exchange(book, 2, 0, &paste, NULL));
    g_assert_null(ioc_cell_id(ioc_notebook_cell(book, 2)));
    g_assert_null(ioc_cell_id(ioc_notebook_cell(book, 3)));
    for (guint i = 0; i < 4; i++)
        g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(book, i)), ==, "notes");
    g_autoptr(IocNotebook) modern = ioc_notebook_new();
    paste = ioc_cells_paste(modern, copy, NULL);
    g_assert_true(ioc_notebook_exchange(modern, 1, 0, &paste, NULL));
    g_assert_true(g_uuid_string_is_valid(ioc_cell_id(ioc_notebook_cell(modern, 1))));
    g_assert_true(g_uuid_string_is_valid(ioc_cell_id(ioc_notebook_cell(modern, 2))));
    g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(modern, 2)), ==, "notes");
    IocCell *added = ioc_notebook_insert(modern, 0, "markdown");
    g_assert_true(ioc_cell_set_source(added, "first\nsecond", -1, NULL));
    g_autoptr(IocCells) code = ioc_cells_transform(modern, 0, 1, "code", 0, NULL);
    g_assert_cmpuint(ioc_cells_count(code), ==, 1);
    g_assert_true(ioc_notebook_exchange(modern, 0, 1, &code, NULL));
    IocCell *converted = ioc_notebook_cell(modern, 0);
    g_assert_cmpstr(ioc_cell_id(converted), ==, ioc_cell_id(added));
    g_assert_cmpstr(ioc_cell_source(converted)->str, ==, "first\nsecond");
    g_assert_true(yyjson_is_arr(ioc_cell_outputs(converted)));
    g_autofree char *json = ioc_notebook_serialize(modern, NULL);
    g_autoptr(IocNotebook) reloaded = parse(json);
    g_assert_cmpuint(ioc_notebook_count(reloaded), ==, 4);
}

static void invalid_transform(void)
{
    g_autoptr(IocNotebook) book = parse(V4("{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"λ\"},"
        "{" CODE "},{\"cell_type\":\"future\",\"metadata\":{}}"));
    const struct { guint first, n; const char *op; gsize offset; } bad[] = {
        { 0, 1, "split", 1 }, { 0, 1, "split", G_MAXSIZE }, { 0, 2, "split", 0 },
        { 0, 0, "code", 0 }, { 0, 1, "merge", 0 }, { 0, 2, "merge", 0 },
        { 0, 1, NULL, 0 }, { 0, 1, "other", 0 }, { 1, G_MAXUINT, "markdown", 0 },
        { 2, 1, "split", 0 }, { 0, 3, "raw", 0 }, { 2, 1, "code", 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_cells_transform(book, bad[i].first, bad[i].n, bad[i].op, bad[i].offset, &error));
        g_assert_nonnull(error);
    }
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_assert_null(ioc_cells_transform(snapshot, 0, 1, "code", 0, NULL));
    const struct { const char *fields, *problem; } later[] = {
        { "\"metadata\":{\"a\":null}", "metadata" },
        { "\"metadata\":{},\"attachments\":{\"x\":{}}", "attachments" },
        { "\"metadata\":{},\"attachments\":null", "attachments" },
        { "\"metadata\":{},\"x\":false", "extra field" },
        { "\"metadata\":{},\"outputs\":[{}]", "outputs" },
        { "\"metadata\":{},\"execution_count\":0", "execution count" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(later); i++) {
        g_autofree char *input = g_strdup_printf(V4("{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":[]},"
            "{\"cell_type\":\"markdown\",\"source\":\"y\",%s}"), later[i].fields);
        g_autoptr(IocNotebook) pair = parse(input);
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_cells_transform(pair, 0, 2, "merge", 0, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
        g_assert_nonnull(strstr(error->message, later[i].problem));
        g_assert_false(ioc_notebook_is_dirty(pair));
    }
}

static void legacy(void)
{
    g_autoptr(IocNotebook) book = parse("{\"nbformat\":4,\"nbformat_minor\":2,"
                                        "\"metadata\":{\"kernelspec\":null},\"cells\":[]}");
    g_assert_null(ioc_notebook_kernel(book));
    IocCell *code = ioc_notebook_insert(book, 0, "code");
    g_assert_null(ioc_cell_id(code));
    g_assert_true(ioc_cell_set_source(code, "a\nb", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) copy = parse(json);
    g_assert_null(ioc_cell_id(ioc_notebook_cell(copy, 0)));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy, 0))->str, ==, "a\nb");
    g_assert_nonnull(strstr(json, "\"execution_count\":null"));
}

static void source_bytes(void)
{
    const char *before = " \r\n{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{\"source\":\"old\"},\r\n"
                         "\t\"ce\\u006cls\" : [ {\"cell_type\":\"raw\", \"metadata\":{\"x\":[\"\\\"},]\\\\\",false,null]},"
                         "\r\n\t\t\"sour\\u0063e\" : [\r\n\t\t\t\"\\u03bb\\n\" ,\r\n\t\t\t";
    const char *after = "\r\n\t\t], \"extension\":{\"source\":\"old\",\"n\":-1.00E+400}} ]\r\n}\r\n\t";
    g_autofree char *input = g_strconcat(before, "\"old\"", after, NULL);
    g_autoptr(IocNotebook) book = parse(input);
    IocCell *cell = ioc_notebook_cell(book, 0);
    const char edit[] = "λ\nnew\0!";
    g_assert_true(ioc_cell_set_source(cell, edit, sizeof edit - 1, NULL));
    g_autofree char *expected = g_strconcat(before, "\"new\\u0000!\"", after, NULL);
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, expected);
    g_assert_true(ioc_cell_set_source(cell, "", 0, NULL));
    g_autofree char *cleared = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) copy = parse(cleared);
    g_assert_cmpuint(ioc_cell_source(ioc_notebook_cell(copy, 0))->len, ==, 0);
}

static void single_line(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/m3-formats.ipynb");
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_autofree char *original = read_file(ioc_notebook_path(book));
    g_autoptr(GString) expected = g_string_new(original);
    g_assert_cmpuint(g_string_replace(expected, ioc_cell_source(cell)->str, "6 * 7", 0), ==, 1);
    g_assert_true(ioc_cell_set_source(cell, "6 * 7", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, expected->str);
}

static void nested_bytes(void)
{
    g_autoptr(GString) input = g_string_new("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{\"deep\":");
    for (guint i = 0; i < 50000; i++)
        g_string_append_c(input, '[');
    g_string_append(input, "\"old\"");
    for (guint i = 0; i < 50000; i++)
        g_string_append_c(input, ']');
    g_string_append(input, "},\"cells\":[{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"");
    gsize at = input->len;
    g_string_append(input, "old\"}]}");
    g_autoptr(IocNotebook) book = parse(input->str);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "new", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    memcpy(input->str + at, "new", 3);
    g_assert_cmpstr(json, ==, input->str);
}

static void kernel_bytes(void)
{
    const char *prefix = "{\"cells\":[ ],\"nbformat_minor\":4,\"nbformat\":4,\"met\\u0061data\":{\n"
                         "  \"custom\" : [1.23000e+200, \"\\u1234\"]";
    const char *suffix = "\n}}\n";
    const char *spec = ",\"kernel\\u0073pec\":{ \"n\\u0061me\" : \"old\",\"language\":\"\\u0052\",\"x\":-0 }";
    g_autofree char *input = g_strconcat(prefix, spec, suffix, NULL);
    g_autoptr(IocNotebook) book = parse(input);
    g_assert_true(ioc_notebook_set_kernel(book, "ir", "R \"test\"", "R", NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_autofree char *expected = g_strconcat(prefix, ",\"kernel\\u0073pec\":{ \"n\\u0061me\" : \"ir\","
                                           "\"language\":\"\\u0052\",\"x\":-0,\"display_name\":\"R \\\"test\\\"\" }", suffix, NULL);
    g_assert_cmpstr(json, ==, expected);

    g_autofree char *bare = g_strconcat(prefix, suffix, NULL);
    g_autoptr(IocNotebook) missing = parse(bare);
    g_assert_true(ioc_notebook_set_kernel(missing, "ir", "R", "R", NULL));
    g_autofree char *added = ioc_notebook_serialize(missing, NULL);
    g_autofree char *with_spec = g_strconcat(prefix, ",\"kernelspec\":{\"name\":\"ir\",\"display_name\":\"R\","
                                            "\"language\":\"R\"}", suffix, NULL);
    g_assert_cmpstr(added, ==, with_spec);
}

static void kernel_saved_outputs(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/three-results.ipynb");
    g_autofree char *original = read_file(ioc_notebook_path(book));
    g_autoptr(GString) expected = g_string_new(original);
    g_assert_cmpuint(g_string_replace(expected, "\"Python 3\"", "\"Wolfram Language (Lysithea)\"", 0), ==, 1);
    g_assert_cmpuint(g_string_replace(expected, "\"python\"", "\"Wolfram Language\"", 0), ==, 1);
    g_assert_cmpuint(g_string_replace(expected, "\"python3\"", "\"lysithea\"", 0), ==, 1);
    g_assert_true(ioc_notebook_set_kernel(book, "lysithea", "Wolfram Language (Lysithea)", "Wolfram Language", NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(json, ==, expected->str);
}

static void structural_bytes(void)
{
    const char *prefix = "{\"nbformat\":4,\"nbformat_minor\":2,\"metadata\":{},\"cells\":[\n  ";
    const char *opaque = "{ \"cell_type\":\"diagram\",\"metadata\":{ }, \"nodes\":[-0,1.0e40,\"\\u00e9\"] }";
    const char *code = "{\"outputs\":[ ],\"source\" : \"x\", \"metadata\":{},\"cell_type\":\"code\" }";
    const char *gap = " ,\n  ";
    const char *suffix = "\n]}\n";
    g_autofree char *input = g_strconcat(prefix, code, gap, "{" CODE "}", gap, opaque, suffix, NULL);
    g_autoptr(IocNotebook) book = parse(input);
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_true(ioc_notebook_remove(book, 1));
    g_assert_true(ioc_notebook_move(book, 1, 0));
    guint64 number = 17;
    g_assert_true(ioc_cell_set_source(cell, "x + 1", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, &number, "[]", NULL));
    IocCell *md = ioc_notebook_insert(book, 1, "markdown");
    g_assert_true(ioc_cell_set_source(md, "# title\nhello", -1, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_autofree char *expected = g_strconcat(prefix, opaque, gap,
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":[\"# title\\n\",\"hello\"]}", gap,
        "{\"outputs\":[ ],\"source\" : \"x + 1\", \"metadata\":{},\"cell_type\":\"code\",\"execution_count\":17 }",
        suffix, NULL);
    g_assert_cmpstr(json, ==, expected);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_clear_pointer(&book, ioc_notebook_free);
    g_autofree char *frozen = ioc_notebook_serialize(snapshot, NULL);
    g_assert_cmpstr(frozen, ==, expected);
    g_assert_null(ioc_cell_id(ioc_notebook_cell(snapshot, 1)));
}

static void malformed(void)
{
    const char *bad[] = {
        "", "not JSON", "null", "[]", "{}", V4("") "true", V4("null"),
        "{\"nbformat\":3,\"nbformat_minor\":0,\"metadata\":{},\"cells\":[]}",
        "{\"nbformat\":4,\"nbformat_minor\":0,\"metadata\":null,\"cells\":[]}",
        "{\"nbformat\":4,\"nbformat_minor\":0,\"metadata\":{},\"cells\":[],\"cells\":[]}",
        V4("{" CODE ",\"id\":\"same\"},{" CODE ",\"id\":\"same\"}"),
        V4("{" CODE ",\"id\":\"bad id\"}"), V4("{" CODE ",\"id\":\"a\\u0000b\"}"),
        V4("{" CODE ",\"sour\\u0063e\":\"b\"}"),
        V4("{" CODE ",\"execution_count\":-1}"), V4("{" CODE ",\"execution_count\":1.5}"),
        V4("{" CODE ",\"execution_count\":18446744073709551616}"),
        V4("{\"cell_type\":\"code\",\"metadata\":{},\"source\":[],\"outputs\":{}}"),
        V4("{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":[\"a\",null]}"),
        V4("{\"cell_type\":\"raw\",\"metadata\":{}}"),
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_notebook_parse(bad[i], strlen(bad[i]), &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    }
}

static void revisions(void)
{
    g_autoptr(IocNotebook) book = parse(V4("{" CODE "}"));
    IocCell *cell = ioc_notebook_cell(book, 0);
    guint64 rev = ioc_notebook_revision(book);
    g_assert_true(ioc_cell_set_source(cell, "", -1, NULL));
    g_assert_false(ioc_cell_set_source(cell, "\xff", -1, NULL));
    g_assert_true(ioc_notebook_move(book, 0, 0));
    g_assert_false(ioc_notebook_remove(book, 1));
    g_assert_null(ioc_notebook_insert(book, 0, "unknown"));
    g_assert_false(ioc_cell_set_execution(cell, NULL, "[0]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[ ]", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    g_assert_false(ioc_notebook_set_kernel(book, "!", "R", "R", NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autoptr(IocNotebook) pristine = ioc_notebook_snapshot(book);

    g_assert_true(ioc_cell_set_source(cell, "a\0b", 3, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_notebook_is_dirty(pristine));
    g_assert_true(ioc_cell_set_source(cell, "a\0b", 3, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 1);
    g_assert_true(ioc_cell_set_source(cell, "a\0c", 3, NULL));
    g_assert_true(ioc_cell_set_source(cell, "", -1, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 3);
    g_assert_false(ioc_notebook_is_dirty(book));
    IocCell *extra = ioc_notebook_insert(book, 1, "code");
    g_assert_true(ioc_cell_set_execution(extra, NULL, "[]", NULL));
    g_assert_true(ioc_notebook_move(book, 1, 0));
    g_assert_true(ioc_notebook_move(book, 0, 1));
    g_assert_true(ioc_notebook_remove(book, 1));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 7);
    g_assert_false(ioc_notebook_is_dirty(book));

    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R2", "R", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R2", "other", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 11);
    g_assert_false(ioc_notebook_is_dirty(book));
    guint64 zero = 0;
    g_assert_true(ioc_cell_set_execution(cell, &zero, "[]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, &zero, "[{}]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, &zero, "[ {} ]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[{}]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_cmpuint(ioc_notebook_revision(book), ==, rev + 15);
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void snapshot_bytes(void)
{
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/mixed.ipynb");
    IocCell *md = ioc_notebook_cell(book, 0);
    IocCell *added = ioc_notebook_insert(book, 2, "code");
    const char *result = "[{\"x\":1.2300e400,\"text\":\"x\\u0000y\"}]";
    g_assert_true(ioc_cell_set_source(md, "a\0b\n", 4, NULL));
    g_assert_true(ioc_cell_set_source(added, "x\0y", 3, NULL));
    g_assert_true(ioc_cell_set_execution(added, NULL, result, NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_autofree char *expected = ioc_notebook_serialize(book, NULL);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    guint64 rev = ioc_notebook_revision(book);
    IocCell *frozen = ioc_notebook_cell(snapshot, 2);
    g_assert_true(frozen != added);
    g_assert_true(ioc_cell_outputs(frozen) == ioc_cell_outputs(added));
    g_assert_true(ioc_cell_attachments(ioc_notebook_cell(snapshot, 0)) == ioc_cell_attachments(md));
    g_assert_false(ioc_cell_set_execution(frozen, NULL, "[]", NULL));
    g_assert_false(ioc_cell_set_source(frozen, "other", -1, NULL));
    g_assert_false(ioc_notebook_set_kernel(snapshot, NULL, NULL, NULL, NULL));
    g_assert_null(ioc_notebook_insert(snapshot, 0, "raw"));
    g_assert_false(ioc_notebook_move(snapshot, 0, 1));
    g_assert_false(ioc_notebook_remove(snapshot, 0));
    g_assert_true(ioc_cell_set_execution(added, NULL, "[]", NULL));
    g_assert_true(ioc_cell_set_source(md, "later", -1, NULL));
    g_assert_true(ioc_notebook_remove(book, 2));
    g_assert_true(ioc_notebook_set_kernel(book, NULL, NULL, NULL, NULL));
    g_clear_pointer(&book, ioc_notebook_free);
    g_assert_cmpuint(ioc_notebook_revision(snapshot), ==, rev);
    g_assert_cmpmem(ioc_cell_source(frozen)->str, ioc_cell_source(frozen)->len, "x\0y", 3);
    g_autofree char *json = ioc_notebook_serialize(snapshot, NULL);
    g_assert_cmpstr(json, ==, expected);
    g_assert_nonnull(strstr(json, "dot.png"));
    g_assert_nonnull(strstr(json, "application/vnd.example+json"));
    g_assert_nonnull(strstr(json, result));
}

static void snapshot_limit(void)
{
    g_autofree char *pad = g_strnfill(256, ' ');
    g_autofree char *input = g_strdup_printf(V4("{\"cell_type\":\"code\",\"metadata\":{},"
                                                 "\"source\":[%s\"x\"],\"outputs\":[]}"), pad);
    g_autoptr(IocNotebook) book = parse(input);
    g_assert_true(ioc_notebook_snapshot_fits(book, strlen(input)));
    g_assert_false(ioc_notebook_snapshot_fits(book, strlen(input) - 1));
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_autofree char *lines = g_strnfill(1000, '\n');
    g_assert_true(ioc_cell_set_source(cell, lines, -1, NULL));
    IocCell *added = ioc_notebook_insert(book, 0, "raw");
    g_assert_true(ioc_cell_set_source(added, "\0\0\n\0", 4, NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "py", "\001\002", "py", NULL));
    guint64 count = G_MAXUINT64;
    g_assert_true(ioc_cell_set_execution(cell, &count, "[{\"n\":1e400}]", NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_cmpuint(strlen(json), >, 256000);
    g_assert_false(ioc_notebook_snapshot_fits(book, strlen(json) - 1));
    g_assert_true(ioc_notebook_snapshot_fits(book, 1024 * 1024));
    g_assert_true(ioc_notebook_snapshot_fits(book, G_MAXSIZE));
    g_autofree char *large = g_strnfill(1024 * 1024, 'z');
    g_autofree char *outputs = g_strdup_printf("[{\"large\":\"%s\"}]", large);
    g_assert_true(ioc_cell_set_execution(cell, NULL, outputs, NULL));
    g_assert_false(ioc_notebook_snapshot_fits(book, 1024 * 1024));
}

typedef struct {
    IocNotebook *snapshot;
    const char *path;
} SaveJob;

static gpointer save_worker(gpointer data)
{
    SaveJob *job = data;
    g_autoptr(GError) error = NULL;
    gboolean ok = ioc_notebook_save_as(job->snapshot, job->path, &error);
    g_assert_no_error(error);
    g_assert_true(ok);
    return NULL;
}

static void slide_saves(void)
{
    const char *before = V4(
        "{\"cell_type\":\"code\",\"id\":\"a\",\"metadata\":{  },\"source\":[\"\\u03bb\"],\"outputs\":[{\"n\":1e400}]},"
        "{\"cell_type\":\"markdown\",\"metadata\":{\"slideshow\":{  },\"tags\":[1]},\"source\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{\"slideshow\":{ \"owner\" : 1.200e400 }},\"source\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{" ROLE("\\u002d") "},\"source\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{" ROLE("") "},\"source\":[]},"
        "{\"cell_type\":\"markdown\",\"metadata\":{\"slides\\u0068ow\":{\"slide_\\u0074ype\" : "
        "\"\\u0066\\u0072\\u0061\\u0067\\u006d\\u0065\\u006e\\u0074\",\"future\":[ -0 ]}},\"source\":[]}");
    const char *roles[] = { "slide", "subslide", "fragment", "notes", "skip", "-" };
    IocSlideEdit *edits[G_N_ELEMENTS(roles)] = {0};
    g_autoptr(IocNotebook) book = parse(before);
    IocCell *code = ioc_notebook_cell(book, 0);
    const GString *source = ioc_cell_source(code);
    yyjson_val *outputs = ioc_cell_outputs(code);
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        g_assert_true(ioc_cell_set_slide_type(cell, roles[i], &edits[i], NULL));
        g_assert_nonnull(edits[i]);
        g_assert_cmpstr(ioc_cell_slide_type(cell), ==, roles[i]);
        g_assert_cmpuint(ioc_cell_revision(cell), ==, 0);
        g_assert_cmpuint(ioc_notebook_revision(book), ==, i + 1);
    }
    g_assert_true(ioc_cell_source(code) == source && ioc_cell_outputs(code) == outputs);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(after, "\"source\":[\"\\u03bb\"],\"outputs\":[{\"n\":1e400}]"));
    g_assert_nonnull(strstr(after, "\"owner\" : 1.200e400,\"slide_type\":\"fragment\""));
    g_assert_nonnull(strstr(after, "\"slide_\\u0074ype\" : \"\",\"future\":[ -0 ]"));
    g_assert_false(ioc_notebook_snapshot_fits(book, strlen(after) - 1));
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "roles.ipynb", NULL);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_assert_false(ioc_cell_set_slide_type(ioc_notebook_cell(snapshot, 0), "notes", NULL, NULL));
    SaveJob job = { snapshot, path };
    g_thread_join(g_thread_new("save", save_worker, &job));
    g_assert_true(ioc_notebook_rebase(book, snapshot));
    g_clear_pointer(&snapshot, ioc_notebook_free);
    g_assert_false(ioc_notebook_is_dirty(book));
    g_autoptr(IocNotebook) reopened = open_book(path);
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        g_assert_cmpstr(ioc_cell_slide_type(ioc_notebook_cell(reopened, i)), ==, roles[i]);
        g_assert_true(ioc_cell_swap_slide_type(ioc_notebook_cell(book, i), edits[i], NULL));
    }
    g_autofree char *undo = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(undo, ==, before);
    g_assert_true(ioc_notebook_save(book, NULL));
    g_autofree char *saved = read_file(path);
    g_assert_cmpstr(saved, ==, before);
    for (guint i = 0; i < G_N_ELEMENTS(roles); i++) {
        g_assert_true(ioc_cell_swap_slide_type(ioc_notebook_cell(book, i), edits[i], NULL));
        g_free(edits[i]);
    }
    g_autofree char *redo = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(redo, ==, after);
    g_assert_true(ioc_notebook_cell(book, 0) == code && ioc_cell_source(code) == source);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void slide_history(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_autoptr(IocSlideEdit) mark = NULL, reset = NULL;
    g_assert_true(ioc_cell_set_slide_type(cell, "slide", &mark, NULL));
    g_assert_true(ioc_cell_swap_slide_type(cell, mark, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_cell_swap_slide_type(cell, mark, NULL));
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_assert_true(ioc_cell_set_slide_type(cell, "", &reset, NULL));
    g_assert_false(ioc_cell_swap_slide_type(cell, mark, NULL));
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(strstr(json, ROLE("")));
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "stale.ipynb", NULL);
    g_assert_true(ioc_notebook_save_as(snapshot, path, NULL));
    g_assert_false(ioc_notebook_rebase(book, snapshot));
    g_assert_false(ioc_notebook_save_as(book, path, NULL));
    g_assert_null(ioc_notebook_path(book));
    g_assert_true(ioc_cell_swap_slide_type(cell, reset, NULL));
    g_clear_pointer(&snapshot, ioc_notebook_free);
    snapshot = ioc_notebook_snapshot(book);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[{\"new\":true}]", NULL));
    yyjson_val *outputs = ioc_cell_outputs(cell);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_true(ioc_notebook_save_as(snapshot, path, NULL));
    g_assert_true(ioc_notebook_rebase(book, snapshot));
    g_assert_true(ioc_cell_set_source(cell, "new", -1, NULL));
    const GString *source = ioc_cell_source(cell);
    guint64 rev = ioc_cell_revision(cell);
    g_assert_true(ioc_cell_swap_slide_type(cell, mark, NULL));
    g_assert_cmpstr(ioc_cell_slide_type(cell), ==, "-");
    g_assert_true(ioc_cell_source(cell) == source && ioc_cell_outputs(cell) == outputs);
    g_assert_cmpuint(ioc_cell_revision(cell), ==, rev);
    g_assert_true(ioc_cell_swap_slide_type(cell, mark, NULL));
    g_assert_true(ioc_cell_source(cell) == source && ioc_cell_outputs(cell) == outputs);
    g_autofree char *copy = ioc_notebook_copy_cells(book, 0, 1, NULL);
    g_autoptr(IocCells) paste = ioc_cells_paste(book, copy, NULL);
    g_assert_true(ioc_notebook_exchange(book, 1, 0, &paste, NULL));
    IocCell *other = ioc_notebook_cell(book, 1);
    g_assert_cmpstr(ioc_cell_id(other), !=, ioc_cell_id(cell));
    g_assert_cmpstr(ioc_cell_slide_type(other), ==, "slide");
    g_assert_false(ioc_cell_swap_slide_type(other, mark, NULL));
    g_assert_true(ioc_notebook_move(book, 0, 1));
    g_assert_true(ioc_notebook_cell(book, 1) == cell);
    g_assert_null(ioc_cells_transform(book, 0, 2, "merge", 0, NULL));
    g_assert_true(ioc_cell_swap_slide_type(cell, reset, NULL));
    g_autoptr(IocCells) merged = ioc_cells_transform(book, 0, 2, "merge", 0, NULL);
    g_assert_cmpuint(ioc_cells_count(merged), ==, 1);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void slide_protection(void)
{
    g_autoptr(IocNotebook) book = parse(V4("{\"cell_type\":\"markdown\",\"metadata\":{\"editable\":false},\"source\":[]},"
        "{\"cell_type\":\"unknown\",\"metadata\":{}},{" CODE "}"));
    g_autoptr(IocSlideEdit) edit = NULL;
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_cell_set_slide_type(ioc_notebook_cell(book, 0), "skip", &edit, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_null(ioc_cells_transform(book, 0, 1, "split", 0, NULL));
    g_assert_null(ioc_cells_transform(book, 0, 1, "code", 0, NULL));
    g_assert_false(ioc_cell_set_slide_type(ioc_notebook_cell(book, 1), "skip", &edit, NULL));
    IocCell *cell = ioc_notebook_cell(book, 2);
    g_assert_false(ioc_cell_set_slide_type(cell, "future", &edit, NULL));
    g_assert_false(ioc_cell_set_slide_type(cell, NULL, &edit, NULL));
    g_assert_null(edit);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, 0);
    g_autoptr(IocCells) detached = NULL;
    g_assert_true(ioc_notebook_exchange(book, 2, 1, &detached, NULL));
    g_assert_false(ioc_cell_set_slide_type(cell, "skip", &edit, NULL));
    g_assert_true(ioc_notebook_exchange(book, 2, 0, &detached, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));

    g_autoptr(IocNotebook) group = parse(V4("{" CODE "},{" CODE "},"
        "{\"cell_type\":\"code\",\"metadata\":{\"deletable\":false},\"source\":[],\"outputs\":[]}"));
    g_assert_true(ioc_cell_set_slide_type(ioc_notebook_cell(group, 0), "fragment", NULL, NULL));
    g_clear_error(&error);
    g_assert_null(ioc_cells_transform(group, 0, 3, "merge", 0, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpuint(ioc_notebook_count(group), ==, 3);
    g_assert_cmpuint(ioc_notebook_revision(group), ==, 1);
}

static void exchange_rebase(void)
{
    const char *before = V4("{\"cell_type\":\"code\",\"id\":\"same\",\"metadata\":{\"jupyter\":{\"source_hidden\":true}},"
        "\"outputs\":[{\"n\":1.2300e400}],\"execution_count\":1,\"source\":[\"\\u03bb\", \"!\"],\"x\":-0},\r\n{" CODE "}");
    g_autoptr(IocNotebook) live = parse(before);
    IocCell *original = ioc_notebook_cell(live, 0);
    IocCell *other = ioc_notebook_cell(live, 1);
    g_autoptr(IocCells) swap = ioc_cells_transform(live, 0, 1, "markdown", 0, NULL);
    g_assert_true(ioc_notebook_exchange(live, 0, 1, &swap, NULL));
    IocCell *converted = ioc_notebook_cell(live, 0);
    g_autofree char *after = ioc_notebook_serialize(live, NULL);
    g_assert_null(strstr(after, "execution_count"));
    g_assert_true(ioc_cell_source_hidden(converted));
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "rebase.ipynb", NULL);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(live);
    SaveJob job = { snapshot, path };
    g_thread_join(g_thread_new("save", save_worker, &job));
    g_assert_true(ioc_notebook_rebase(live, snapshot));
    g_clear_pointer(&snapshot, ioc_notebook_free);
    g_assert_false(ioc_notebook_is_dirty(live));
    g_assert_true(ioc_notebook_exchange(live, 0, 1, &swap, NULL));
    g_assert_true(ioc_notebook_cell(live, 0) == original);
    g_assert_true(ioc_notebook_is_dirty(live));
    g_autofree char *undo = ioc_notebook_serialize(live, NULL);
    g_assert_cmpstr(undo, ==, before);
    g_assert_true(ioc_notebook_exchange(live, 0, 1, &swap, NULL));
    g_assert_true(ioc_notebook_cell(live, 0) == converted);
    g_assert_false(ioc_notebook_is_dirty(live));
    g_assert_true(ioc_notebook_exchange(live, 0, 1, &swap, NULL));

    /* A post-cut execution undo now borrows from neither the saved snapshot
     * nor the live notebook baseline, but from the restored cell's backing. */
    guint64 one = 1, two = 2, count;
    g_assert_true(ioc_cell_set_execution(original, &two, "[{\"new\":true}]", NULL));
    snapshot = ioc_notebook_snapshot(live);
    g_assert_true(ioc_cell_set_execution(original, &one, "[{\"n\":1.2300e400}]", NULL));
    g_assert_true(ioc_notebook_save(snapshot, NULL));
    g_assert_true(ioc_notebook_rebase(live, snapshot));
    g_clear_pointer(&snapshot, ioc_notebook_free);
    g_assert_true(ioc_notebook_is_dirty(live));
    g_assert_true(ioc_cell_execution_count(original, &count));
    g_assert_cmpuint(count, ==, one);
    g_autofree char *outputs = ioc_cell_outputs_json(original);
    g_assert_cmpstr(outputs, ==, "[{\"n\":1.2300e400}]");
    g_assert_true(ioc_notebook_save(live, NULL));
    g_autofree char *saved = read_file(path);
    g_assert_cmpstr(saved, ==, before);
    g_assert_true(ioc_notebook_exchange(live, 0, 1, &swap, NULL));
    g_assert_true(ioc_notebook_save(live, NULL));
    g_autofree char *redone = read_file(path);
    g_assert_cmpstr(redone, ==, after);
    g_assert_true(ioc_notebook_cell(live, 0) == converted);
    g_assert_true(ioc_notebook_cell(live, 1) == other);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void range_budget(void)
{
    g_autofree char *large = g_strnfill(256 * 1024, 'a');
    g_autofree char *input = g_strdup_printf(V4("{" CODE ",\"opaque\":\"%s\"},{" CODE "},{" CODE "}"), large);
    g_autoptr(IocNotebook) book = parse(input);
    g_autoptr(IocCells) swap = NULL;
    g_assert_true(ioc_notebook_exchange(book, 1, 1, &swap, NULL));
    gsize one = ioc_cells_size(swap);
    g_assert_cmpuint(one, >=, strlen(large));
    g_assert_true(ioc_notebook_exchange(book, 1, 0, &swap, NULL));
    const guint indices[] = { 0, 2 };
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 2, &swap, NULL, NULL, NULL));
    g_assert_cmpuint(ioc_cells_size(swap), >, one);
    g_assert_cmpuint(ioc_cells_size(swap), <, one + strlen(large));
    g_assert_true(ioc_notebook_exchange_indices(book, indices, 2, &swap, NULL, NULL, NULL));
    g_assert_true(ioc_notebook_exchange(book, 0, 3, &swap, NULL));
    g_assert_cmpuint(ioc_cells_size(swap), >, one);
    g_assert_cmpuint(ioc_cells_size(swap), <, one + strlen(large));
    g_clear_pointer(&book, ioc_notebook_free);
    book = parse(V4(""));
    g_assert_true(ioc_notebook_exchange(book, 0, 0, &swap, NULL));
    g_assert_false(ioc_notebook_snapshot_fits(book, strlen(large)));
    g_assert_true(ioc_notebook_snapshot_fits(book, 2 * strlen(large)));
    g_autofree char *result = g_strdup_printf("[{\"text\":\"%s\"}]", large);
    IocCell *cell = ioc_notebook_cell(book, 1);
    g_assert_true(ioc_cell_set_execution(cell, NULL, result, NULL));
    g_assert_true(ioc_cell_set_source(cell, large, -1, NULL));
    g_assert_true(ioc_notebook_exchange(book, 1, 1, &swap, NULL));
    g_assert_cmpuint(ioc_cells_size(swap), >=, one + 2 * strlen(large));
    g_assert_true(ioc_notebook_exchange(book, 1, 0, &swap, NULL));
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_clear_pointer(&book, ioc_notebook_free);
    g_autofree char *json = ioc_notebook_serialize(snapshot, NULL);
    g_assert_nonnull(strstr(json, result));
    g_assert_false(ioc_notebook_snapshot_fits(snapshot, strlen(json) - 1));
    g_assert_true(ioc_notebook_snapshot_fits(snapshot, G_MAXSIZE));
}

static void snapshot_rebase(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "cut.ipynb", NULL);
    const char *old = "[{\"x\":1.2300e400}]";
    g_autoptr(IocNotebook) live = parse(V4("{\"cell_type\":\"code\",\"metadata\":{},\"source\":[],"
                                          "\"outputs\":[ {\"x\":1.2300e400} ],\"execution_count\":1},{" CODE "}"));
    IocCell *first = ioc_notebook_cell(live, 0);
    IocCell *second = ioc_notebook_cell(live, 1);
    IocCell *added = ioc_notebook_insert(live, 1, "code");
    g_assert_true(ioc_notebook_move(live, 2, 0));
    g_assert_true(ioc_notebook_set_kernel(live, "py", "Python", "python", NULL));
    g_assert_true(ioc_cell_set_source(first, "x\0y", 3, NULL));
    guint64 one = 1, two = 2, three = 3, count;
    g_assert_true(ioc_cell_set_execution(first, &two, "[{}]", NULL));
    g_assert_true(ioc_cell_set_execution(added, &two, "[{}]", NULL));
    g_autofree char *cut = ioc_notebook_serialize(live, NULL);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(live);
    guint64 rev = ioc_notebook_revision(live);
    g_assert_false(ioc_notebook_rebase(live, snapshot));
    SaveJob job = { snapshot, path };
    GThread *thread = g_thread_new("save", save_worker, &job);
    g_assert_true(ioc_cell_set_execution(first, &one, old, NULL));
    g_assert_true(ioc_cell_set_execution(added, NULL, "[]", NULL));
    g_assert_true(ioc_cell_set_execution(second, &two, "[{}]", NULL));
    g_assert_true(ioc_cell_set_execution(second, &three, "[{\"latest\":true}]", NULL));
    g_thread_join(thread);
    g_assert_null(ioc_notebook_path(live));
    g_assert_cmpuint(ioc_notebook_revision(snapshot), ==, rev);
    g_autofree char *disk = read_file(path);
    g_assert_cmpstr(disk, ==, cut);
    g_autoptr(IocNotebook) other = open_book(path);
    g_assert_false(ioc_notebook_rebase(other, snapshot));
    g_assert_true(ioc_notebook_rebase(live, snapshot));
    g_assert_false(ioc_notebook_rebase(live, snapshot));
    g_clear_pointer(&snapshot, ioc_notebook_free);
    g_assert_cmpuint(ioc_notebook_revision(live), ==, rev + 4);
    g_assert_cmpstr(ioc_notebook_path(live), ==, path);
    g_assert_cmpstr(ioc_notebook_kernel(live), ==, "py");
    g_assert_true(ioc_notebook_is_dirty(live));
    g_assert_true(ioc_notebook_cell(live, 0) == second);
    g_assert_true(ioc_notebook_cell(live, 1) == first);
    g_assert_true(ioc_notebook_cell(live, 2) == added);
    g_assert_true(ioc_cell_execution_count(first, &count));
    g_assert_cmpuint(count, ==, one);
    g_autofree char *restored = ioc_cell_outputs_json(first);
    g_assert_cmpstr(restored, ==, old);
    g_assert_false(ioc_cell_execution_count(added, &count));
    g_assert_cmpuint(ioc_cell_output_count(added), ==, 0);
    g_assert_true(ioc_cell_execution_count(second, &count));
    g_assert_cmpuint(count, ==, three);
    g_autofree char *latest = ioc_cell_outputs_json(second);
    g_assert_cmpstr(latest, ==, "[{\"latest\":true}]");

    g_assert_true(ioc_cell_set_source(second, "late paste", -1, NULL));
    g_autofree char *next = ioc_notebook_serialize(live, NULL);
    snapshot = ioc_notebook_snapshot(live);
    g_assert_true(ioc_cell_set_execution(first, &two, "[{}]", NULL));
    g_assert_true(ioc_cell_set_execution(first, &one, old, NULL));
    g_assert_true(ioc_notebook_save(snapshot, NULL));
    g_assert_true(ioc_notebook_rebase(live, snapshot));
    g_assert_false(ioc_notebook_is_dirty(live));
    g_assert_cmpuint(ioc_notebook_revision(live), ==, rev + 7);
    g_autofree char *after = read_file(path);
    g_assert_cmpstr(after, ==, next);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static gboolean anonymous_staging(const char *dir)
{
    g_autofd int fd = open(dir, O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600);
    return fd >= 0;
}

static void repeated_saves(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "δοκιμή.ipynb", NULL);
    g_autoptr(IocNotebook) book = open_book("tests/fixtures/mixed.ipynb");
    g_autofree char *input = read_file(ioc_notebook_path(book));
    IocCell *code = ioc_notebook_cell(book, 1);
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *saved = read_file(path);
    g_assert_cmpstr(input, ==, saved);
    mode_t mode = anonymous_staging(dir) ? 0640 : 0600;
    g_assert_cmpint(chmod(path, mode), ==, 0);
    struct stat original, current;
    g_assert_cmpint(stat(path, &original), ==, 0);
    g_assert_true(ioc_notebook_save(book, NULL));
    g_assert_cmpint(stat(path, &current), ==, 0);
    g_assert_cmpuint(current.st_ino, ==, original.st_ino);
    g_assert_true(ioc_notebook_move(book, 1, 3));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_move(book, 3, 1));
    g_assert_false(ioc_notebook_is_dirty(book));
    IocCell *inserted = ioc_notebook_insert(book, 0, "markdown");
    g_assert_true(ioc_cell_set_source(inserted, "heading", -1, NULL));
    g_assert_true(ioc_cell_set_source(code, "longer source", -1, NULL));
    g_assert_true(ioc_notebook_save(book, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_cell(book, 2) == code);
    g_assert_true(ioc_notebook_cell(book, 0) == inserted);
    g_assert_cmpint(stat(path, &current), ==, 0);
    g_assert_cmpuint(current.st_ino, !=, original.st_ino);
    g_assert_cmpuint(current.st_mode & 0777, ==, mode);
    g_autofree char *first = read_file(path);
    g_assert_true(ioc_cell_set_source(code, "6 * 7", -1, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_save(book, NULL));
    g_autofree char *second = read_file(path);
    g_autoptr(GString) expected = g_string_new(first);
    g_assert_cmpuint(g_string_replace(expected, "longer source", "6 * 7", 0), ==, 1);
    g_assert_cmpstr(second, ==, expected->str);
    g_assert_true(ioc_notebook_move(book, 2, 0));
    g_assert_true(ioc_notebook_save(book, NULL));
    g_autoptr(IocNotebook) copy = open_book(path);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy, 0))->str, ==, "6 * 7");
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(copy, 0)), ==, 5);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(copy, 1))->str, ==, "heading");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void execution_saves(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "run.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 1, "code");
    g_autofree char *id = g_strdup(ioc_cell_id(cell));
    const char *outputs = "[{\"output_type\":\"stream\",\"text\":\"x\\u0000y\"},{\"output_type\":\"future\","
                          "\"data\":{\"exact\":[1e400,123456789012345678901234567890,1.2300]}}]";
    guint64 number = G_MAXUINT64, count;
    g_assert_true(ioc_notebook_set_kernel(book, "py", "Python", "python", NULL));
    g_assert_true(ioc_cell_set_source(cell, "run()", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, &number, outputs, NULL));
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_notebook_cell(book, 1) == cell);
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, 2);
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, number);
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "py", NULL, NULL, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_true(ioc_cell_set_execution(cell, &number, outputs, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));

    g_assert_true(ioc_notebook_move(book, 1, 0));
    g_assert_true(ioc_notebook_save(book, NULL));
    g_assert_true(ioc_notebook_cell(book, 0) == cell);
    g_autoptr(IocNotebook) copy = open_book(path);
    g_assert_cmpstr(ioc_notebook_kernel(copy), ==, "py");
    IocCell *saved = ioc_notebook_cell(copy, 0);
    g_assert_cmpstr(ioc_cell_id(saved), ==, id);
    g_assert_cmpstr(ioc_cell_source(saved)->str, ==, "run()");
    g_autofree char *json = ioc_cell_outputs_json(saved);
    g_assert_cmpstr(json, ==, outputs);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_true(ioc_notebook_save(book, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(ioc_cell_output_count(cell), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void conflict(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autofree char *recovery = g_build_filename(dir, "recovery.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *external = read_file(path);
    char *id = strstr(external, ioc_cell_id(ioc_notebook_cell(book, 0)));
    if (!id)
        g_error("Saved notebook does not contain the expected cell ID");
    *id = *id == 'b' ? 'a' : 'b';
    g_assert_true(g_file_set_contents(path, external, -1, NULL));
    IocCell *cell = ioc_notebook_cell(book, 0);
    g_assert_true(ioc_cell_set_source(cell, "unsaved", -1, NULL));
    g_assert_true(ioc_notebook_set_kernel(book, "r", "R", "R", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[{\"text\":\"unsaved\"}]", NULL));
    g_autofree char *pending = ioc_notebook_serialize(book, NULL);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_notebook_save(book, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_assert_false(ioc_notebook_save_as(book, path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_assert_cmpstr(ioc_notebook_path(book), ==, path);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *after = read_file(path);
    g_assert_cmpstr(external, ==, after);
    g_assert_true(ioc_notebook_save_as(book, recovery, NULL));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_cmpstr(ioc_notebook_path(book), ==, recovery);
    g_autofree char *recovered = read_file(recovery);
    g_assert_cmpstr(recovered, ==, pending);
    g_autoptr(IocNotebook) copy = open_book(recovery);
    g_assert_cmpstr(ioc_notebook_kernel(copy), ==, "r");
    IocCell *saved = ioc_notebook_cell(copy, 0);
    g_assert_cmpstr(ioc_cell_source(saved)->str, ==, "unsaved");
    g_autofree char *outputs = ioc_cell_outputs_json(saved);
    g_assert_cmpstr(outputs, ==, "[{\"text\":\"unsaved\"}]");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(recovery), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void read_notebook(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-read-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "large.ipynb", NULL);
    g_autofree char *text = g_strnfill(2 * 1024 * 1024, 'a');
    g_autofree char *json = g_strdup_printf(V4("{" CODE ",\"opaque\":\"%s\"}"), text);
    g_assert_true(g_file_set_contents(path, json, -1, NULL));
    unchanged(path);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_notebook_open(path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_clear_error(&error);
    g_assert_null(ioc_notebook_open(dir, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_IS_DIRECTORY);
    g_assert_cmpint(g_rmdir(dir), ==, 0);

    /* A pipe reports no size. Make the payload cross the first buffer. */
    int ends[2];
    g_assert_cmpint(pipe(ends), ==, 0);
    pid_t child = fork();
    g_assert_cmpint(child, >=, 0);
    if (!child) {
        close(ends[0]);
        gsize length = strlen(json);
        _exit(write(ends[1], json, length) == (ssize_t)length ? 0 : 1);
    }
    close(ends[1]);
    g_autofree char *stream = g_strdup_printf("/proc/self/fd/%d", ends[0]);
    g_autoptr(IocNotebook) book = open_book(stream);
    close(ends[0]);
    int status;
    g_assert_cmpint(waitpid(child, &status, 0), ==, child);
    g_assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    g_autofree char *saved = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(saved, ==, json);
}

static void clean_save(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "original.ipynb", NULL);
    g_autofree char *copy = g_build_filename(dir, "copy.ipynb", NULL);
    const char *original = V4("{" CODE "}") "\n";
    const char *external = V4("{" CODE "}") " ";
    g_assert_true(g_file_set_contents(path, original, -1, NULL));
    g_autoptr(IocNotebook) book = open_book(path);
    g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
    g_autoptr(GError) error = NULL;
    g_autofd int watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    g_assert_cmpint(inotify_add_watch(watch, path, IN_CLOSE), >=, 0);
    g_assert_true(ioc_notebook_save(snapshot, &error));
    g_assert_true(ioc_notebook_rebase(book, snapshot));
    struct inotify_event event;
    g_assert_cmpint(read(watch, &event, sizeof event), ==, sizeof event);
    g_assert_cmpuint(event.mask, ==, IN_CLOSE_NOWRITE);

    /* Reuse a previously successful snapshot: failure must revoke rebase. */
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_false(ioc_notebook_save(snapshot, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_assert_nonnull(strstr(error->message, "Save As"));
    g_clear_error(&error);
    g_assert_false(ioc_notebook_rebase(book, snapshot));
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));

    g_assert_true(g_file_set_contents(path, external, -1, NULL));
    g_assert_false(ioc_notebook_save(snapshot, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_assert_false(ioc_notebook_rebase(book, snapshot));
    g_assert_false(ioc_notebook_uncertain(snapshot));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_cmpstr(ioc_notebook_path(book), ==, path);
    g_assert_true(ioc_notebook_save_as(book, copy, &error));
    g_autofree char *saved = read_file(copy);
    g_autofree char *untouched = read_file(path);
    g_assert_cmpstr(saved, ==, original);
    g_assert_cmpstr(untouched, ==, external);
    g_assert_cmpint(g_unlink(copy), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void refused_original(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-original-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autofree char *alias = g_build_filename(dir, "alias.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *original = read_file(path);
    const char *external = V4("{" CODE "}");
    for (guint dirty = 0; dirty < 2; dirty++) {
        if (dirty)
            g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
        for (guint linked = 0; linked < 2; linked++) {
            for (guint changed = 0; changed < 2; changed++) {
                const char *bytes = changed ? external : original;
                g_assert_true(g_file_set_contents(path, bytes, -1, NULL));
                if (linked)
                    g_assert_cmpint(link(path, alias), ==, 0);
                else
                    g_assert_cmpint(chmod(path, 0400), ==, 0);
                g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
                g_autoptr(GError) error = NULL;
                g_assert_false(ioc_notebook_save(snapshot, &error));
                int code = changed ? G_IO_ERROR_WRONG_ETAG : G_IO_ERROR_PERMISSION_DENIED;
                g_assert_error(error, G_IO_ERROR, code);
                g_assert_false(ioc_notebook_rebase(book, snapshot));
                g_assert_cmpint(ioc_notebook_is_dirty(book), ==, dirty);
                g_autofree char *after = read_file(path);
                g_assert_cmpstr(after, ==, bytes);
                if (linked)
                    g_assert_cmpint(g_unlink(alias), ==, 0);
                g_assert_cmpint(g_unlink(path), ==, 0);
            }
        }
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void lock_contention(void)
{
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 5 * G_TIME_SPAN_SECOND, 0);
        g_test_trap_assert_passed();
        return;
    }
    g_autofree char *dir = g_dir_make_tmp("iocaste-lock-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autofree char *copy = g_build_filename(dir, "copy.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *original = read_file(path);
    g_autofd int lock = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (guint dirty = 0; dirty < 2; dirty++) {
        if (dirty)
            g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
        g_assert_cmpint(flock(lock, dirty ? LOCK_SH : LOCK_EX), ==, 0);
        g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
        g_autoptr(GError) error = NULL;
        g_assert_false(ioc_notebook_save(snapshot, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY);
        g_assert_false(ioc_notebook_uncertain(snapshot));
        g_assert_false(ioc_notebook_rebase(book, snapshot));
        g_assert_cmpint(ioc_notebook_is_dirty(book), ==, dirty);
    }
    /* Replacement was already refused before the secondary shared lock. */
    g_assert_cmpint(flock(lock, LOCK_EX), ==, 0);
    g_assert_cmpint(chmod(path, 0400), ==, 0);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_notebook_save(book, &error));
    g_assert_error(error, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED);
    g_assert_nonnull(strstr(error->message, "busy"));
    g_assert_true(ioc_notebook_save_as(book, copy, NULL));
    g_assert_cmpint(flock(lock, LOCK_UN), ==, 0);
    g_autofree char *after = read_file(path);
    g_assert_cmpstr(after, ==, original);
    g_assert_cmpint(g_unlink(copy), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static gboolean set_other_group(const char *path, gid_t current)
{
    int n = getgroups(0, NULL);
    if (n < 0)
        g_error("Could not count groups: %s", g_strerror(errno));
    g_autofree gid_t *groups = g_new(gid_t, n);
    g_assert_cmpint(getgroups(n, groups), ==, n);
    for (int i = 0; i < n; i++) {
        if (groups[i] == current)
            continue;
        /* A user namespace can report unmapped groups as the overflow GID. */
        if (chown(path, -1, groups[i]) == 0)
            return TRUE;
        if (errno != EINVAL && errno != EPERM)
            g_error("Could not set supplementary group: %s", g_strerror(errno));
    }
    return FALSE;
}

static void shared_file(gconstpointer data)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "shared.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    struct stat before, after;
    g_assert_cmpint(stat(path, &before), ==, 0);
    if (GPOINTER_TO_INT(data) && !set_other_group(path, before.st_gid)) {
        g_test_skip("No usable alternate supplementary group");
        g_assert_cmpint(g_unlink(path), ==, 0);
        g_assert_cmpint(g_rmdir(dir), ==, 0);
        return;
    }
    g_assert_cmpint(chmod(path, GPOINTER_TO_INT(data) ? 0640 : 0660), ==, 0);
    g_assert_cmpint(stat(path, &before), ==, 0);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "shared", -1, NULL));
    gboolean anonymous = anonymous_staging(dir);
    g_autoptr(GError) error = NULL;
    g_assert_cmpint(ioc_notebook_save(book, &error), ==, anonymous);
    if (!anonymous)
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint(stat(path, &after), ==, 0);
    g_assert_cmpint(after.st_ino != before.st_ino, ==, anonymous);
    g_assert_cmpuint(after.st_uid, ==, before.st_uid);
    g_assert_cmpuint(after.st_gid, ==, before.st_gid);
    g_assert_cmpuint(after.st_mode, ==, before.st_mode);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void access_acl(gconstpointer data)
{
    gboolean inherited = GPOINTER_TO_INT(data);
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "access.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_assert_cmpint(chmod(path, 0660), ==, 0);
    /* Group bits are a mask, not the owning group's rights. A default ACL
     * gives a staged 0600 file a masked entry that chmod could activate. */
    struct {
        struct posix_acl_xattr_header header;
        struct posix_acl_xattr_entry entries[5];
    } acl = { { GUINT32_TO_LE(POSIX_ACL_XATTR_VERSION) }, {
        { GUINT16_TO_LE(ACL_USER_OBJ), GUINT16_TO_LE(6), ACL_UNDEFINED_ID },
        { GUINT16_TO_LE(ACL_USER), GUINT16_TO_LE(6), GUINT32_TO_LE(geteuid() ? 0 : 1) },
        { GUINT16_TO_LE(ACL_GROUP_OBJ), 0, ACL_UNDEFINED_ID },
        { GUINT16_TO_LE(ACL_MASK), GUINT16_TO_LE(6), ACL_UNDEFINED_ID },
        { GUINT16_TO_LE(ACL_OTHER), 0, ACL_UNDEFINED_ID },
    } };
    const char *target = inherited ? dir : path;
    const char *name = inherited ? "system.posix_acl_default" : "system.posix_acl_access";
    int result = setxattr(target, name, &acl, sizeof acl, 0);
    if (result < 0 && errno == EINVAL) {
        /* A single-UID namespace still supports an extended ACL for its owner. */
        acl.entries[1].e_id = GUINT32_TO_LE(geteuid());
        result = setxattr(target, name, &acl, sizeof acl, 0);
    }
    if (result < 0 && errno == EOPNOTSUPP) {
        g_test_skip("Filesystem lacks POSIX ACL support");
    } else {
        g_assert_cmpint(result, ==, 0);
        struct stat before, after;
        g_assert_cmpint(stat(path, &before), ==, 0);
        g_autofree char *original = read_file(path);
        g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
        g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
        g_autoptr(GError) error = NULL;
        g_assert_false(ioc_notebook_save(snapshot, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
        g_assert_false(ioc_notebook_rebase(book, snapshot));
        g_assert_true(ioc_notebook_is_dirty(book));
        g_assert_cmpint(stat(path, &after), ==, 0);
        g_assert_cmpuint(after.st_ino, ==, before.st_ino);
        g_assert_cmpuint(after.st_mode, ==, before.st_mode);
        g_assert_cmpint(getxattr(target, name, NULL, 0), ==, sizeof acl);
        g_autofree char *unchanged = read_file(path);
        g_assert_cmpstr(unchanged, ==, original);
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void protected_files(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autofree char *alias = g_build_filename(dir, "alias.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *original = read_file(path);
    g_assert_cmpint(symlink(path, alias), ==, 0);
    g_autoptr(IocNotebook) via_link = open_book(alias);
    g_assert_false(ioc_notebook_save(via_link, NULL));
    g_assert_true(ioc_notebook_remove(via_link, 0));
    g_assert_false(ioc_notebook_save(via_link, NULL));
    g_assert_true(g_file_test(alias, G_FILE_TEST_IS_SYMLINK));
    g_assert_cmpint(g_unlink(alias), ==, 0);
    g_assert_cmpint(link(path, alias), ==, 0);
    g_assert_false(ioc_notebook_save(book, NULL));
    g_assert_true(ioc_notebook_remove(book, 0));
    g_assert_false(ioc_notebook_save(book, NULL));
    g_assert_cmpint(g_unlink(alias), ==, 0);
    g_assert_cmpint(chmod(path, 02660), ==, 0);
    g_assert_false(ioc_notebook_save(book, NULL));
    g_assert_cmpint(chmod(path, 0444), ==, 0);
    g_assert_false(ioc_notebook_save(book, NULL));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_autofree char *after = read_file(path);
    g_assert_cmpstr(after, ==, original);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Exercise the fallback even on filesystems that support anonymous staging. */
static gboolean force_named, fail_original_open;

int openat(int dir, const char *name, int flags, ...)
{
    gboolean anonymous = (flags & O_TMPFILE) == O_TMPFILE;
    if (fail_original_open && g_str_equal(name, "unreadable.ipynb")) {
        errno = EIO;
        return -1;
    }
    if (anonymous && force_named) {
        errno = EOPNOTSUPP;
        return -1;
    }
    mode_t mode = 0;
    if (anonymous || (flags & O_CREAT)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return syscall(SYS_openat, dir, name, flags, mode);
}

static void unverifiable_original(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-unreadable-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "unreadable.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *original = read_file(path);
    for (guint dirty = 0; dirty < 2; dirty++) {
        if (dirty)
            g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
        g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
        g_autoptr(GError) error = NULL;
        fail_original_open = TRUE;
        g_assert_false(ioc_notebook_save(snapshot, &error));
        fail_original_open = FALSE;
        g_assert_error(error, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED);
        g_assert_nonnull(strstr(error->message, "Save As"));
        g_assert_false(ioc_notebook_rebase(book, snapshot));
        g_autofree char *after = read_file(path);
        g_assert_cmpstr(after, ==, original);
    }
    g_assert_true(ioc_notebook_save(book, NULL));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Interpose only in this test executable. File and directory syncs bracket rename. */
static enum {
    NORMAL, FAIL_FILE, FAIL_DIRECTORY, BARRIER, KILL_BEFORE, KILL_AFTER, MOVE_PARENT,
    MOVE_AT_RENAME, REPLACE_AFTER_RENAME, ARRIVE_AT_RENAME,
    PRIVATE_NAMED, WIDEN_MODE, FAIL_MODE_SYNC, SWAP_DESTINATION, SWAP_DURING_MODE, SWAPPED,
} sync_action;
static int ready_fd, release_fd;
static const char *from_path, *to_path;

int renameat2(int src, const char *old, int dest, const char *name, unsigned flags)
{
    if (sync_action == MOVE_AT_RENAME || sync_action == ARRIVE_AT_RENAME) {
        g_assert_cmpint(g_rename(from_path, to_path), ==, 0);
        if (sync_action == MOVE_AT_RENAME)
            g_assert_cmpint(g_mkdir(from_path, 0700), ==, 0);
        sync_action = NORMAL;
    }
    int result = syscall(SYS_renameat2, src, old, dest, name, flags);
    if (!result && sync_action == REPLACE_AFTER_RENAME) {
        sync_action = NORMAL;
        g_assert_cmpint(g_rename(from_path, to_path), ==, 0);
    }
    return result;
}

int fsync(int fd)
{
    if (sync_action != NORMAL) {
        struct stat info;
        if (fstat(fd, &info) < 0)
            return -1;
        gboolean directory = S_ISDIR(info.st_mode);
        if (sync_action == (directory ? FAIL_DIRECTORY : FAIL_FILE)) {
            errno = EIO;
            return -1;
        }
        if (sync_action == (directory ? KILL_AFTER : KILL_BEFORE))
            raise(SIGKILL);
        if (sync_action == PRIVATE_NAMED && !directory) {
            g_assert_cmpuint(info.st_nlink, ==, 1);
            g_assert_cmpuint(info.st_mode & 0077, ==, 0);
            sync_action = NORMAL;
        }
        if (sync_action == SWAPPED)
            g_error("Unexpected sync after destination replacement");
        if (!directory && (sync_action == SWAP_DESTINATION ||
                           (sync_action == SWAP_DURING_MODE && (info.st_mode & 0077)))) {
            g_assert_cmpint((info.st_mode & 0077) != 0, ==, sync_action == SWAP_DURING_MODE);
            g_assert_cmpint(g_rename(from_path, to_path), ==, 0);
            sync_action = SWAPPED;
        }
        if (!directory && (info.st_mode & 0077)) {
            if (sync_action == FAIL_MODE_SYNC) {
                sync_action = NORMAL;
                errno = EIO;
                return -1;
            }
            if (sync_action == WIDEN_MODE) {
                sync_action = NORMAL;
                g_assert_cmpint(fchmod(fd, 0666), ==, 0);
            }
        }
        if (sync_action == MOVE_PARENT && !directory) {
            sync_action = NORMAL;
            g_assert_cmpint(g_rename(from_path, to_path), ==, 0);
            g_assert_cmpint(g_mkdir(from_path, 0700), ==, 0);
        }
        if (sync_action == BARRIER && !directory) {
            sync_action = NORMAL; /* Only the private data sync precedes the lock. */
            char byte;
            if (write(ready_fd, "r", 1) != 1 || read(release_fd, &byte, 1) != 1)
                _exit(3);
        }
    }
    return syscall(SYS_fsync, fd);
}

static void publication_failure(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autoptr(IocNotebook) live = ioc_notebook_new();
    IocCell *cell = ioc_notebook_cell(live, 0);
    g_assert_true(ioc_cell_set_source(cell, "saved", -1, NULL));
    g_autoptr(IocNotebook) copy = ioc_notebook_snapshot(live);
    g_autoptr(GError) error = NULL;
    const gint io_code = g_io_error_from_errno(EIO);
    sync_action = FAIL_FILE;
    g_assert_false(ioc_notebook_save_as(copy, path, &error));
    sync_action = NORMAL;
    g_assert_error(error, G_IO_ERROR, io_code);
    g_clear_error(&error);
    g_assert_false(ioc_notebook_uncertain(copy));
    g_assert_false(ioc_notebook_rebase(live, copy));
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    g_assert_null(ioc_notebook_path(live));
    g_assert_true(ioc_notebook_is_dirty(live));

    sync_action = FAIL_DIRECTORY;
    g_assert_false(ioc_notebook_save_as(copy, path, &error));
    sync_action = NORMAL;
    g_assert_error(error, G_IO_ERROR, io_code);
    g_clear_error(&error);
    g_assert_true(ioc_notebook_uncertain(copy));
    g_assert_true(ioc_notebook_rebase(live, copy));
    g_assert_true(ioc_notebook_uncertain(live));
    g_assert_false(ioc_notebook_is_dirty(live));
    g_assert_cmpstr(ioc_notebook_path(live), ==, path);
    g_autofree char *published = read_file(path);
    g_autofree char *baseline = ioc_notebook_serialize(live, NULL);
    g_assert_cmpstr(published, ==, baseline);

    g_autoptr(IocNotebook) retry = ioc_notebook_snapshot(live);
    g_assert_false(ioc_notebook_save_as(retry, path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    g_assert_false(ioc_notebook_uncertain(retry));
    g_assert_false(ioc_notebook_rebase(live, retry));
    g_assert_true(ioc_notebook_uncertain(live));
    sync_action = FAIL_FILE;
    g_assert_false(ioc_notebook_save(retry, NULL)); /* Clean but not yet durable. */
    sync_action = NORMAL;
    g_assert_true(ioc_notebook_save(retry, NULL));
    g_assert_true(ioc_notebook_rebase(live, retry));
    g_assert_false(ioc_notebook_uncertain(live));

    g_assert_true(ioc_cell_set_source(cell, "in-place", -1, NULL));
    g_autoptr(IocNotebook) in_place = ioc_notebook_snapshot(live);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[{}]", NULL));
    sync_action = FAIL_DIRECTORY;
    g_assert_false(ioc_notebook_save(in_place, NULL));
    sync_action = NORMAL;
    g_assert_true(ioc_notebook_uncertain(in_place));
    g_assert_true(ioc_notebook_rebase(live, in_place));
    g_assert_true(ioc_notebook_is_dirty(live));
    g_assert_true(ioc_notebook_save(live, NULL));
    g_assert_false(ioc_notebook_uncertain(live));
    g_autoptr(IocNotebook) reopened = open_book(path);
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(reopened, 0)), ==, 1);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void named_staging(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *original = read_file(path);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "private edit", -1, NULL));
    g_assert_true(g_file_set_contents(path, "external", -1, NULL));
    g_assert_cmpint(chmod(path, 0644), ==, 0);
    g_autoptr(GError) error = NULL;
    force_named = TRUE;
    sync_action = PRIVATE_NAMED;
    g_assert_false(ioc_notebook_save(book, &error));
    g_assert_cmpint(sync_action, ==, NORMAL);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_autofree char *untouched = read_file(path);
    g_assert_cmpstr(untouched, ==, "external");

    g_assert_true(g_file_set_contents(path, original, -1, NULL));
    g_assert_cmpint(chmod(path, 0644), ==, 0);
    g_assert_false(ioc_notebook_save(book, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_cmpint(chmod(path, 0600), ==, 0);
    g_assert_true(ioc_notebook_save(book, &error));
    force_named = FALSE;
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void staged_access(gconstpointer data)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    if (!anonymous_staging(dir)) {
        g_test_skip("Filesystem lacks O_TMPFILE");
        g_assert_cmpint(g_rmdir(dir), ==, 0);
        return;
    }
    g_autofree char *path = g_build_filename(dir, "shared.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_assert_cmpint(chmod(path, 0660), ==, 0);
    g_autofree char *original = read_file(path);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
    g_autoptr(GError) error = NULL;
    g_autofree char *other = g_build_filename(dir, "swap.ipynb", NULL);
    int action = GPOINTER_TO_INT(data);
    int code = G_IO_ERROR_PERMISSION_DENIED;
    gboolean swap = action == SWAP_DESTINATION || action == SWAP_DURING_MODE;
    if (swap) {
        g_assert_true(g_file_set_contents(other, original, -1, NULL));
        g_assert_cmpint(chmod(other, 0660), ==, 0);
        from_path = other;
        to_path = path;
        code = G_IO_ERROR_WRONG_ETAG;
    } else if (action == FAIL_MODE_SYNC) {
        code = g_io_error_from_errno(EIO);
    }
    /* Even a link that is promptly removed exposes the staged edits. */
    g_autofd int watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    g_assert_cmpint(inotify_add_watch(watch, dir, IN_CREATE), >=, 0);
    sync_action = action;
    g_assert_false(ioc_notebook_save(book, &error));
    from_path = to_path = NULL;
    g_assert_cmpint(sync_action, ==, swap ? SWAPPED : NORMAL);
    sync_action = NORMAL;
    g_assert_error(error, G_IO_ERROR, code);
    char events[4096];
    g_assert_cmpint(read(watch, events, sizeof events), ==, -1);
    g_assert_cmpint(errno, ==, EAGAIN);
    g_assert_true(ioc_notebook_is_dirty(book));
    struct stat after;
    g_assert_cmpint(stat(path, &after), ==, 0);
    g_assert_cmpuint(after.st_mode & 0777, ==, 0660);
    g_autofree char *untouched = read_file(path);
    g_assert_cmpstr(untouched, ==, original);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void moved_parent(gconstpointer data)
{
    gboolean create = GPOINTER_TO_INT(data);
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *parent = g_build_filename(dir, "current", NULL);
    g_autofree char *moved = g_build_filename(dir, "moved", NULL);
    g_autofree char *path = g_build_filename(parent, "book.ipynb", NULL);
    g_autofree char *other = g_build_filename(moved, "book.ipynb", NULL);
    g_assert_cmpint(g_mkdir(parent, 0700), ==, 0);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    if (!create)
        g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *before = create ? NULL : read_file(path);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
    g_autoptr(GError) error = NULL;
    from_path = parent;
    to_path = moved;
    sync_action = MOVE_PARENT;
    gboolean saved = create ? ioc_notebook_save_as(book, path, &error) : ioc_notebook_save(book, &error);
    from_path = to_path = NULL;
    g_assert_cmpint(sync_action, ==, NORMAL);
    g_assert_false(saved);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_notebook_uncertain(book));
    g_assert_cmpstr(ioc_notebook_path(book), ==, create ? NULL : path);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    if (!create) {
        g_autofree char *after = read_file(other);
        g_assert_cmpstr(after, ==, before);
        g_assert_cmpint(g_unlink(other), ==, 0);
    }
    g_assert_cmpint(g_rmdir(moved), ==, 0);
    g_assert_cmpint(g_rmdir(parent), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void rename_boundary(gconstpointer data)
{
    int action = GPOINTER_TO_INT(data);
    g_autofree char *dir = g_dir_make_tmp("iocaste-rename-XXXXXX", NULL);
    g_autofree char *parent = g_build_filename(dir, "current", NULL);
    g_autofree char *moved = g_build_filename(dir, "moved", NULL);
    g_autofree char *path = g_build_filename(parent, "book.ipynb", NULL);
    g_autofree char *other = g_build_filename(moved, "book.ipynb", NULL);
    g_autofree char *outside = g_build_filename(dir, "outside.ipynb", NULL);
    g_assert_cmpint(g_mkdir(parent, 0700), ==, 0);
    for (guint create = action == ARRIVE_AT_RENAME; create < 2; create++) {
        g_autoptr(IocNotebook) book = ioc_notebook_new();
        if (!create)
            g_assert_true(ioc_notebook_save_as(book, path, NULL));
        g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
        g_autofree char *pending = ioc_notebook_serialize(book, NULL);
        g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
        if (action != MOVE_AT_RENAME)
            g_assert_true(g_file_set_contents(outside, V4(""), -1, NULL));
        from_path = action == MOVE_AT_RENAME ? parent : outside;
        to_path = action == MOVE_AT_RENAME ? moved : path;
        sync_action = action;
        g_autoptr(GError) error = NULL;
        gboolean saved = create ? ioc_notebook_save_as(snapshot, path, &error) : ioc_notebook_save(snapshot, &error);
        from_path = to_path = NULL;
        g_assert_cmpint(sync_action, ==, NORMAL);
        g_assert_false(saved);
        gboolean renamed = action != ARRIVE_AT_RENAME;
        int code = renamed ? G_IO_ERROR_WRONG_ETAG : G_IO_ERROR_EXISTS;
        g_assert_error(error, G_IO_ERROR, code);
        g_assert_cmpint(ioc_notebook_uncertain(snapshot), ==, renamed);
        g_assert_cmpint(ioc_notebook_rebase(book, snapshot), ==, renamed);
        g_assert_cmpint(ioc_notebook_uncertain(book), ==, renamed);
        g_assert_cmpint(ioc_notebook_is_dirty(book), ==, !renamed);
        g_assert_cmpstr(ioc_notebook_path(book), ==, renamed ? path : NULL);
        if (action == MOVE_AT_RENAME) {
            g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
            g_autofree char *published = read_file(other);
            g_assert_cmpstr(published, ==, pending);
            g_assert_cmpint(g_unlink(other), ==, 0);
            g_assert_cmpint(g_rmdir(moved), ==, 0);
        } else {
            g_autofree char *actual = read_file(path);
            g_assert_cmpstr(actual, ==, V4(""));
            g_assert_cmpint(g_unlink(path), ==, 0);
        }
    }
    g_assert_cmpint(g_rmdir(parent), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void competing_saves(gconstpointer data)
{
    gboolean create = GPOINTER_TO_INT(data);
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "race.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    if (!create) {
        g_assert_true(ioc_notebook_save_as(book, path, NULL));
        if (anonymous_staging(dir))
            g_assert_cmpint(chmod(path, 0660), ==, 0);
    }
    int ready[2], release[2];
    g_assert_cmpint(pipe(ready), ==, 0);
    g_assert_cmpint(pipe(release), ==, 0);
    pid_t children[2];
    const char *edits[] = { "one", "two" };
    for (guint i = 0; i < 2; i++) {
        children[i] = fork();
        g_assert_cmpint(children[i], >=, 0);
        if (!children[i]) {
            close(ready[0]);
            close(release[1]);
            ready_fd = ready[1];
            release_fd = release[0];
            sync_action = BARRIER;
            alarm(10);
            g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), edits[i], -1, NULL));
            GError *error = NULL;
            if (create ? ioc_notebook_save_as(book, path, &error) : ioc_notebook_save(book, &error))
                _exit(0);
            if (!ioc_notebook_is_dirty(book) || ioc_notebook_uncertain(book))
                _exit(2);
            _exit(g_error_matches(error, G_IO_ERROR, create ? G_IO_ERROR_EXISTS : G_IO_ERROR_WRONG_ETAG) ? 1 : 2);
        }
    }
    close(ready[1]);
    close(release[0]);
    char byte;
    for (guint i = 0; i < 2; i++)
        g_assert_cmpint(read(ready[0], &byte, 1), ==, 1);
    close(ready[0]);
    g_assert_cmpint(write(release[1], "go", 2), ==, 2);
    close(release[1]);
    int results[2];
    for (guint i = 0; i < 2; i++) {
        int status;
        g_assert_cmpint(waitpid(children[i], &status, 0), ==, children[i]);
        g_assert_true(WIFEXITED(status));
        results[i] = WEXITSTATUS(status);
    }
    g_assert_cmpint(results[0] + results[1], ==, 1);
    g_autoptr(IocNotebook) winner = open_book(path);
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(winner, 0))->str, ==, edits[results[0]]);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void interrupted_saves(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-test-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "cut.ipynb", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autofree char *before = read_file(path);
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "new", -1, NULL));
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    for (guint i = 0; i < 3; i++) {
        pid_t child = fork();
        g_assert_cmpint(child, >=, 0);
        if (!child) {
            if (i == 0) {
                struct rlimit limit = { 1, 1 };
                signal(SIGXFSZ, SIG_IGN);
                g_assert_cmpint(setrlimit(RLIMIT_FSIZE, &limit), ==, 0);
                _exit(ioc_notebook_save(book, NULL) || ioc_notebook_uncertain(book));
            }
            sync_action = i == 1 ? KILL_BEFORE : KILL_AFTER;
            ioc_notebook_save(book, NULL);
            _exit(2);
        }
        int status;
        g_assert_cmpint(waitpid(child, &status, 0), ==, child);
        if (i == 0) {
            g_assert_true(WIFEXITED(status));
            g_assert_cmpint(WEXITSTATUS(status), ==, 0);
        } else {
            g_assert_true(WIFSIGNALED(status));
            g_assert_cmpint(WTERMSIG(status), ==, SIGKILL);
        }
        g_autofree char *actual = read_file(path);
        g_assert_cmpstr(actual, ==, i == 2 ? after : before);
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
    /* A filesystem without anonymous staging may retain the killed child's temp. */
    g_autoptr(GDir) entries = g_dir_open(dir, 0, NULL);
    const char *name;
    while ((name = g_dir_read_name(entries))) {
        g_assert_true(g_str_has_prefix(name, ".iocaste-"));
        g_autofree char *tmp = g_build_filename(dir, name, NULL);
        g_assert_cmpint(g_unlink(tmp), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/notebook/blank", blank);
    g_test_add_func("/notebook/mixed", mixed);
    g_test_add_func("/notebook/extensions", extensions);
    g_test_add_func("/notebook/opaque-output", opaque_output);
    g_test_add_func("/notebook/kernel", kernel);
    g_test_add_func("/notebook/malformed-kernel", malformed_kernel);
    g_test_add_func("/notebook/execution", execution);
    g_test_add_func("/notebook/malformed-execution", malformed_execution);
    g_test_add_func("/notebook/text", text);
    g_test_add_func("/notebook/structure", structure);
    g_test_add_func("/cells/permissions", permissions);
    g_test_add_func("/cells/exchange", exchange);
    g_test_add_func("/cells/sparse-exchange", sparse_exchange);
    g_test_add_func("/cells/invalid-indices", invalid_indices);
    g_test_add_func("/cells/exchange-saves", exchange_saves);
    g_test_add_func("/cells/exchange-rebase", exchange_rebase);
    g_test_add_func("/cells/range-budget", range_budget);
    g_test_add_func("/cells/clipboard", clipboard);
    g_test_add_func("/cells/invalid-clipboard", invalid_clipboard);
    g_test_add_func("/cells/convert", convert_cells);
    g_test_add_func("/cells/split-merge", split_merge);
    g_test_add_func("/cells/slide-markers", slide_markers);
    g_test_add_func("/cells/slide-saves", slide_saves);
    g_test_add_func("/cells/slide-history", slide_history);
    g_test_add_func("/cells/slide-protection", slide_protection);
    g_test_add_func("/cells/raw-targets", raw_targets);
    g_test_add_func("/cells/slide-split", slide_split);
    g_test_add_func("/cells/slide-merge", slide_merge);
    g_test_add_func("/cells/attachments", attachments);
    g_test_add_func("/cells/invalid-transform", invalid_transform);
    g_test_add_func("/cells/legacy-ranges", legacy_ranges);
    g_test_add_func("/notebook/legacy", legacy);
    g_test_add_func("/notebook/malformed", malformed);
    g_test_add_func("/notebook/revisions", revisions);
    g_test_add_func("/snapshot/bytes", snapshot_bytes);
    g_test_add_func("/snapshot/limit", snapshot_limit);
    g_test_add_func("/snapshot/rebase", snapshot_rebase);
    g_test_add_func("/bytes/source", source_bytes);
    g_test_add_func("/bytes/single-line", single_line);
    g_test_add_func("/bytes/nested", nested_bytes);
    g_test_add_func("/bytes/kernel", kernel_bytes);
    g_test_add_func("/bytes/kernel-saved-outputs", kernel_saved_outputs);
    g_test_add_func("/bytes/structure", structural_bytes);
    g_test_add_func("/storage/read-notebook", read_notebook);
    g_test_add_func("/storage/repeated", repeated_saves);
    g_test_add_func("/storage/execution", execution_saves);
    g_test_add_func("/storage/conflict", conflict);
    g_test_add_func("/storage/clean-save", clean_save);
    g_test_add_func("/storage/refused-original", refused_original);
    g_test_add_func("/storage/unverifiable-original", unverifiable_original);
    g_test_add_func("/storage/lock-contention", lock_contention);
    g_test_add_data_func("/storage/group-writable", GINT_TO_POINTER(FALSE), shared_file);
    g_test_add_data_func("/storage/other-group", GINT_TO_POINTER(TRUE), shared_file);
    g_test_add_data_func("/storage/access-acl", GINT_TO_POINTER(FALSE), access_acl);
    g_test_add_data_func("/storage/inherited-acl", GINT_TO_POINTER(TRUE), access_acl);
    g_test_add_func("/storage/protected", protected_files);
    g_test_add_func("/storage/publication-failure", publication_failure);
    g_test_add_func("/storage/named-staging", named_staging);
    g_test_add_data_func("/storage/staged-access", GINT_TO_POINTER(WIDEN_MODE), staged_access);
    g_test_add_data_func("/storage/mode-sync", GINT_TO_POINTER(FAIL_MODE_SYNC), staged_access);
    g_test_add_data_func("/storage/swap-destination", GINT_TO_POINTER(SWAP_DESTINATION), staged_access);
    g_test_add_data_func("/storage/swap-during-mode", GINT_TO_POINTER(SWAP_DURING_MODE), staged_access);
    g_test_add_data_func("/storage/moved-parent", GINT_TO_POINTER(FALSE), moved_parent);
    g_test_add_data_func("/storage/moved-parent-create", GINT_TO_POINTER(TRUE), moved_parent);
    g_test_add_data_func("/storage/move-at-rename", GINT_TO_POINTER(MOVE_AT_RENAME), rename_boundary);
    g_test_add_data_func("/storage/replace-after-rename", GINT_TO_POINTER(REPLACE_AFTER_RENAME), rename_boundary);
    g_test_add_data_func("/storage/arrive-at-rename", GINT_TO_POINTER(ARRIVE_AT_RENAME), rename_boundary);
    g_test_add_data_func("/storage/competing", GINT_TO_POINTER(FALSE), competing_saves);
    g_test_add_data_func("/storage/competing-create", GINT_TO_POINTER(TRUE), competing_saves);
    g_test_add_func("/storage/interrupted", interrupted_saves);
    const char *names[] = { "mixed", "math", "display-math", "extensions", "opaque-output", "three-results" };
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autofree char *test = g_strdup_printf("/unchanged/%s", names[i]);
        g_test_add_data_func_full(test, g_strdup_printf("tests/fixtures/%s.ipynb", names[i]),
                                  unchanged, g_free);
    }
    return g_test_run();
}
