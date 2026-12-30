#include "displays.h"

#include <glib/gstdio.h>
#include <string.h>

typedef struct {
    IocNotebook *book;
    GPtrArray *rows;
    IocDisplays *displays;
} Session;

static void setup(Session *s, gconstpointer data)
{
    (void)data;
    s->book = ioc_notebook_new();
    s->rows = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < 4; i++) {
        if (i)
            g_assert_nonnull(ioc_notebook_insert(s->book, i, "code"));
        g_ptr_array_add(s->rows, g_object_new(G_TYPE_OBJECT, NULL));
    }
    s->displays = ioc_displays_new();
}

static void teardown(Session *s, gconstpointer data)
{
    (void)data;
    g_ptr_array_unref(s->rows);
    ioc_notebook_free(s->book);
    ioc_displays_free(s->displays);
}

static void changed(GObject *card, IocCell *cell, const GArray *ordinals)
{
    g_assert_nonnull(cell);
    g_assert_cmpuint(ordinals->len, >, 0);
    g_object_set_data_full(card, "changed", g_bytes_new(ordinals->data, ordinals->len * sizeof(guint)),
                           (GDestroyNotify)g_bytes_unref);
}

static IocOutput *begin(Session *s, guint index)
{
    return ioc_displays_begin(s->displays, s->rows, g_ptr_array_index(s->rows, index));
}

static void push(IocOutput *out, const char *type, const char *json)
{
    g_assert_true(ioc_output_push(out, type, json, NULL));
}

static void commit(Session *s, guint index, IocOutput *out)
{
    g_autofree char *json = ioc_output_json(out);
    guint64 count;
    IocCell *cell = ioc_notebook_cell(s->book, index);
    g_assert_true(ioc_cell_set_execution(cell, ioc_output_count(out, &count) ? &count : NULL, json, NULL));
    ioc_displays_commit(s->displays, s->book, s->rows, g_ptr_array_index(s->rows, index), out, json, changed);
}

#define ID "\"transient\":{\"display_id\":\"x\\u0000β\"}"
static const char initial[] = "{" ID ",\"data\":{\"text/plain\":\"initial\"},\"metadata\":{\"old\":true}}";
static const char final[] = "{" ID ",\"data\":{\"text/plain\":\"done\",\"text/markdown\":[\"**done**\"],"
                            "\"application/json\":[1e400,123456789012345678901234567890]},\"metadata\":{\"step\":2}}";

static void publish(Session *s, guint index)
{
    g_autoptr(IocOutput) out = begin(s, index);
    push(out, "display_data", initial);
    commit(s, index, out);
}

static void update(Session *s, guint index, const char *content)
{
    g_autoptr(IocOutput) out = begin(s, index);
    push(out, "update_display_data", content);
    commit(s, index, out);
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(s->book, index)), ==, 0);
}

static void check_text(IocCell *cell, guint index, const char *expected)
{
    yyjson_val *item = yyjson_arr_get(ioc_cell_outputs(cell), index);
    yyjson_val *text = yyjson_obj_get(yyjson_obj_get(item, "data"), "text/plain");
    g_assert_true(yyjson_equals_str(text, expected));
    g_assert_null(yyjson_obj_get(item, "transient"));
}

static void timeline(Session *s, gconstpointer data)
{
    (void)data;
    IocCell *a = ioc_notebook_cell(s->book, 0), *b = ioc_notebook_cell(s->book, 1);
    g_autoptr(IocOutput) out = begin(s, 0);
    push(out, "stream", "{\"text\":\"one\"}");
    push(out, "stream", "{\"name\":\"stderr\",\"text\":\"two\"}");
    push(out, "display_data", initial);
    push(out, "display_data", "{\"data\":{\"text/plain\":\"keep\"},\"transient\":{\"display_id\":\"x\"}}");
    push(out, "execute_result", "{" ID ",\"execution_count\":77,\"data\":{\"image/png\":\"old\"}}");
    push(out, "update_display_data", "{" ID ",\"data\":{\"text/plain\":\"local\"},\"metadata\":{\"step\":1}}");
    push(out, "execute_reply", "{\"status\":\"ok\",\"execution_count\":9}");
    commit(s, 0, out);
    g_clear_pointer(&out, ioc_output_free);
    publish(s, 1);
    check_text(a, 2, "local");
    check_text(a, 4, "local");
    check_text(b, 0, "initial");
    out = begin(s, 2);
    push(out, "update_display_data", initial);
    push(out, "update_display_data", final);
    check_text(a, 2, "local");
    check_text(b, 0, "initial");
    guint64 before = ioc_notebook_revision(s->book);
    commit(s, 2, out);
    g_assert_cmpuint(ioc_notebook_revision(s->book), ==, before + 2);
    check_text(a, 2, "done");
    check_text(a, 3, "keep");
    check_text(a, 4, "done");
    check_text(b, 0, "done");
    guint64 count;
    g_assert_true(ioc_cell_execution_count(a, &count));
    g_assert_cmpuint(count, ==, 9);
    g_assert_false(ioc_cell_execution_count(b, &count));
    g_autofree char *json = ioc_cell_outputs_json(a);
    g_assert_nonnull(strstr(json, "\"output_type\":\"execute_result\",\"execution_count\":77"));
    g_assert_nonnull(strstr(json, "[1e400,123456789012345678901234567890]"));
    g_assert_nonnull(strstr(json, "\"metadata\":{\"step\":2}"));
    g_assert_null(strstr(json, "\"step\":1"));
    g_assert_cmpuint(ioc_cell_output_count(ioc_notebook_cell(s->book, 2)), ==, 0);
    GBytes *slots = g_object_get_data(g_ptr_array_index(s->rows, 0), "changed");
    const guint expected[] = { 2, 4 };
    g_assert_nonnull(slots);
    g_assert_cmpmem(g_bytes_get_data(slots, NULL), g_bytes_get_size(slots), expected, sizeof expected);
    update(s, 2, final);
    g_assert_cmpuint(ioc_notebook_revision(s->book), ==, before + 2);
    update(s, 2, "{" ID ",\"data\":{\"text/plain\":\"again\"}}");
    g_autofree char *again = ioc_cell_outputs_json(b);
    g_assert_cmpstr(again, ==, "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"again\"},\"metadata\":{}}]");
}

static void ordering(Session *s, gconstpointer data)
{
    (void)data;
    publish(s, 0);
    g_autoptr(IocOutput) out = begin(s, 1);
    push(out, "update_display_data", final);
    push(out, "display_data", initial);
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "update_display_data", "{\"data\":{},\"transient\":{\"display_id\":\"unknown\"}}");
    commit(s, 1, out);
    check_text(ioc_notebook_cell(s->book, 0), 0, "done");
    check_text(ioc_notebook_cell(s->book, 1), 0, "initial");
    g_clear_pointer(&out, ioc_output_free);
    out = begin(s, 2);
    push(out, "display_data", initial);
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "update_display_data", initial);
    push(out, "stream", "{\"text\":\"replacement\"}");
    push(out, "clear_output", "{}");
    push(out, "execute_reply", "{\"status\":\"error\",\"ename\":\"Oops\"}");
    commit(s, 2, out);
    check_text(ioc_notebook_cell(s->book, 0), 0, "initial");
    update(s, 3, final);
    check_text(ioc_notebook_cell(s->book, 1), 0, "done");
    g_autofree char *json = ioc_cell_outputs_json(ioc_notebook_cell(s->book, 2));
    g_assert_nonnull(strstr(json, "Oops"));
    g_assert_null(strstr(json, "done"));
}

static void move_save(Session *s, gconstpointer data)
{
    (void)data;
    g_autofree char *dir = g_dir_make_tmp("iocaste-displays-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    publish(s, 0);
    IocCell *target = ioc_notebook_cell(s->book, 0);
    g_autoptr(IocOutput) out = begin(s, 3);
    push(out, "update_display_data", final);
    g_assert_true(ioc_notebook_move(s->book, 0, 2));
    gpointer card = g_ptr_array_steal_index(s->rows, 0);
    g_ptr_array_insert(s->rows, 2, card);
    g_assert_true(ioc_notebook_save_as(s->book, path, NULL));
    g_assert_false(ioc_notebook_is_dirty(s->book));
    g_assert_true(ioc_cell_set_source(target, "pending edit", -1, NULL));
    g_autoptr(IocNotebook) cut = ioc_notebook_snapshot(s->book);
    commit(s, 3, out);
    g_assert_true(ioc_notebook_save(cut, NULL));
    g_assert_true(ioc_notebook_rebase(s->book, cut));
    g_assert_true(ioc_notebook_is_dirty(s->book));
    g_autoptr(IocNotebook) published = ioc_notebook_open(path, NULL);
    IocCell *prior = ioc_notebook_cell(published, 2);
    g_assert_cmpstr(ioc_cell_source(prior)->str, ==, "pending edit");
    check_text(prior, 0, "initial");
    check_text(target, 0, "done");
    g_assert_true(ioc_notebook_save(s->book, NULL));
    g_autoptr(IocNotebook) reopened = ioc_notebook_open(path, NULL);
    check_text(ioc_notebook_cell(reopened, 2), 0, "done");
    update(s, 3, initial);
    check_text(target, 0, "initial");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void retired(Session *s, gconstpointer data)
{
    (void)data;
    publish(s, 0);
    publish(s, 1);
    publish(s, 2);
    g_autoptr(IocOutput) out = begin(s, 3);
    push(out, "update_display_data", final);
    IocCell *cleared = ioc_notebook_cell(s->book, 0), *replaced = ioc_notebook_cell(s->book, 1);
    ioc_displays_forget(s->displays, g_ptr_array_index(s->rows, 0));
    g_assert_true(ioc_cell_set_execution(cleared, NULL, "[]", NULL));
    g_assert_true(ioc_cell_set_execution(replaced, NULL,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"different\"},\"metadata\":{}}]", NULL));
    g_autoptr(GObject) held = g_ptr_array_steal_index(s->rows, 2);
    g_assert_true(ioc_notebook_remove(s->book, 2));
    commit(s, 2, out);
    g_assert_cmpuint(ioc_cell_output_count(cleared), ==, 0);
    check_text(replaced, 0, "different");
    g_assert_null(g_object_get_data(held, "changed"));
    publish(s, 0);
    g_autoptr(IocOutput) rerun = begin(s, 0);
    push(rerun, "display_data", "{\"data\":{\"text/plain\":\"initial\"},\"metadata\":{\"old\":true}}");
    commit(s, 0, rerun);
    update(s, 2, final);
    check_text(cleared, 0, "initial");
}

static void detached(Session *s, gconstpointer data)
{
    (void)data;
    publish(s, 0);
    g_autoptr(IocOutput) failed = begin(s, 1);
    push(failed, "update_display_data", final);
    g_clear_pointer(&failed, ioc_output_free);
    IocCell *target = ioc_notebook_cell(s->book, 0);
    check_text(target, 0, "initial");
    g_autoptr(IocOutput) late = begin(s, 1);
    push(late, "update_display_data", final);
    g_clear_pointer(&s->displays, ioc_displays_free);
    s->displays = ioc_displays_new();
    update(s, 2, final);
    check_text(target, 0, "initial");
    publish(s, 0);
    g_autoptr(IocOutput) current = begin(s, 2);
    ioc_displays_commit(s->displays, s->book, s->rows, g_ptr_array_index(s->rows, 1), late, "[]", changed);
    commit(s, 2, current);
    check_text(target, 0, "initial");
    Session other = { 0 };
    setup(&other, NULL);
    publish(&other, 0);
    update(s, 2, final);
    check_text(target, 0, "done");
    check_text(ioc_notebook_cell(other.book, 0), 0, "initial");
    teardown(&other, NULL);
}

static void same_execution(Session *s, gconstpointer data)
{
    (void)data;
    IocCell *cell = ioc_notebook_cell(s->book, 0);
    /* The model may keep a semantically equal baseline with a different key
     * order. Register the observed ID, but validate against the accepted cell. */
    g_assert_true(ioc_cell_set_execution(cell, NULL,
        "[{\"output_type\":\"display_data\",\"metadata\":{\"old\":true},\"data\":{\"text/plain\":\"initial\"}}]", NULL));
    publish(s, 0);
    update(s, 1, final);
    check_text(cell, 0, "done");
}

static void rebase_identity(Session *s, gconstpointer data)
{
    (void)data;
    const char ab[] = "{" ID ",\"data\":{\"text/plain\":\"pair\"},\"metadata\":{\"a\":1,\"b\":2}}";
    const char ba[] = "{" ID ",\"data\":{\"text/plain\":\"pair\"},\"metadata\":{\"b\":2,\"a\":1}}";
    IocCell *cell = ioc_notebook_cell(s->book, 0);
    publish(s, 0);
    g_autofree char *original = ioc_cell_outputs_json(cell);
    /* A revision change alone is not proof that the registered output differs. */
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, original, NULL));
    update(s, 1, ab);
    check_text(cell, 0, "pair");
    g_autoptr(IocNotebook) cut = ioc_notebook_snapshot(s->book);
    update(s, 1, final);
    update(s, 1, ba);
    g_autofree char *registered = ioc_cell_outputs_json(cell);
    g_assert_nonnull(strstr(registered, "\"b\":2,\"a\":1"));

    /* The older save installs equal values with different compact bytes. */
    g_autofree char *dir = g_dir_make_tmp("iocaste-displays-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    guint64 revision = ioc_notebook_revision(s->book);
    g_assert_true(ioc_notebook_save_as(cut, path, NULL));
    g_assert_true(ioc_notebook_rebase(s->book, cut));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_autofree char *saved = ioc_cell_outputs_json(cell);
    g_assert_nonnull(strstr(saved, "\"a\":1,\"b\":2"));
    update(s, 1, final);
    check_text(cell, 0, "pair");
    g_assert_cmpuint(ioc_notebook_revision(s->book), ==, revision);
    g_assert_false(ioc_notebook_is_dirty(s->book));
}

static void limits(Session *s, gconstpointer data)
{
    (void)data;
    g_autoptr(IocOutput) out = begin(s, 0);
    for (guint i = 0; i < 128; i++)
        push(out, "display_data", initial);
    commit(s, 0, out);
    g_autofree char *large = g_strnfill(256 * 1024, 'x');
    g_autofree char *event = g_strdup_printf("{" ID ",\"data\":{\"text/plain\":\"%s\"}}", large);
    update(s, 3, event);
    IocCell *target = ioc_notebook_cell(s->book, 0);
    check_text(target, 0, "initial");
    check_text(target, 127, "initial");
    update(s, 3, final);
    check_text(target, 127, "done");
    g_clear_pointer(&out, ioc_output_free);
    out = begin(s, 1);
    for (guint i = 0; i < 129; i++)
        push(out, "display_data", initial);
    push(out, "update_display_data", final);
    commit(s, 1, out);
    check_text(ioc_notebook_cell(s->book, 1), 0, "initial");
    update(s, 3, initial);
    check_text(target, 0, "done");
    g_autoptr(IocOutput) clear = begin(s, 1);
    commit(s, 1, clear);
    update(s, 3, initial);
    check_text(target, 0, "initial");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add("/displays/timeline", Session, NULL, setup, timeline, teardown);
    g_test_add("/displays/ordering", Session, NULL, setup, ordering, teardown);
    g_test_add("/displays/move-save", Session, NULL, setup, move_save, teardown);
    g_test_add("/displays/retired", Session, NULL, setup, retired, teardown);
    g_test_add("/displays/detached", Session, NULL, setup, detached, teardown);
    g_test_add("/displays/same-execution", Session, NULL, setup, same_execution, teardown);
    g_test_add("/displays/rebase-identity", Session, NULL, setup, rebase_identity, teardown);
    g_test_add("/displays/limits", Session, NULL, setup, limits, teardown);
    return g_test_run();
}
