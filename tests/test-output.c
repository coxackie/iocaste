#include "output.h"

#include <string.h>
#include <yyjson.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_doc, yyjson_doc_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(yyjson_mut_doc, yyjson_mut_doc_free)

static void push(IocOutput *out, const char *type, const char *content)
{
    g_autoptr(GError) error = NULL;
    gboolean ok = ioc_output_push(out, type, content, &error);
    g_assert_no_error(error);
    g_assert_true(ok);
}

static char *join_blocks(GPtrArray *blocks)
{
    GString *text = g_string_new(NULL);
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = g_ptr_array_index(blocks, i);
        if (text->len && *block->text && text->str[text->len - 1] != '\n')
            g_string_append_c(text, '\n');
        g_string_append(text, block->text);
    }
    return g_string_free(text, FALSE);
}

static char *live_preview(IocOutput *out)
{
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(out, FALSE);
    return join_blocks(blocks);
}

static char *saved_preview(const char *json)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(yyjson_doc_get_root(doc));
    return join_blocks(blocks);
}

static void check_preview(IocOutput *out, const char *expected)
{
    g_autofree char *live = live_preview(out);
    g_autofree char *json = ioc_output_json(out);
    g_autofree char *saved = saved_preview(json);
    g_assert_cmpstr(live, ==, expected);
    g_assert_cmpstr(saved, ==, expected);
}

static IocOutput *replacement(IocOutput *old, const char *json, gsize limit)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(doc);
    gsize used = 0;
    IocOutput *next = ioc_output_replacement(old, yyjson_doc_get_root(doc), limit, &used);
    g_assert_cmpuint(used, <=, limit);
    if (!next)
        g_assert_cmpuint(used, ==, 0);
    return next;
}

static void table_snapshots(void)
{
    const char *csv = "[{\"output_type\":\"display_data\",\"data\":{\"text/csv\":\"one,two\"}}]";
    IocOutput *first = replacement(NULL, csv, 1024);
    g_autoptr(GPtrArray) a = ioc_output_blocks(first, TRUE);
    IocBlock *block = a->pdata[0];
    g_assert_cmpint(ioc_block_table_kind(block), ==, IOC_TABLE_CSV);
    IocPayload *held = ioc_payload_ref(block->payload);
    IocOutput *same = replacement(first, csv, 1024);
    g_autoptr(GPtrArray) b = ioc_output_blocks(same, TRUE);
    IocBlock *shared = b->pdata[0];
    g_assert_true(shared->payload == held);
    g_assert_cmpint(ioc_block_table_kind(shared), ==, IOC_TABLE_CSV);
    g_autoptr(IocOutput) changed = replacement(same,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/csv\":\"a,b\\nc\"}}]", 1024);
    ioc_output_free(first);
    ioc_output_free(same);
    g_autoptr(GPtrArray) c = ioc_output_blocks(changed, TRUE);
    g_assert_cmpint(ioc_block_table_kind(c->pdata[0]), ==, IOC_TABLE_NONE);
    g_autoptr(IocTable) table = ioc_payload_table(held);
    ioc_payload_unref(held);
    g_assert_nonnull(table);
    g_assert_cmpstr(ioc_table_cell(table, 0, 1)->text, ==, "two");
}

static void direct_outputs(void)
{
    const char *first = "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"A\"}},"
                        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"abc\"},\"metadata\":{\"n\":1}}]";
    const char *second = "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"B\"}},"
                         "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"abc\"},\"metadata\":{\"n\":1}}]";
    g_autoptr(IocOutput) a = replacement(NULL, first, 1024);
    g_assert_nonnull(a);
    g_autofree char *before = ioc_output_json(a);
    g_assert_null(replacement(a, second, 60));
    g_assert_null(replacement(a, "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"partial\"},"
                                 "{\"output_type\":\"display_data\",\"data\":3}]", 1024));
    g_assert_null(replacement(a, "[{\"output_type\":\"clear_output\"}]", 1024));
    g_assert_null(replacement(a, "[{\"output_type\":\"error\",\"ename\":42}]", 1024));
    g_assert_null(replacement(a, "{}", 1024));
    g_autofree char *after = ioc_output_json(a);
    g_assert_cmpstr(before, ==, after);
    g_autoptr(IocOutput) b = replacement(a, second, 1024);
    g_assert_nonnull(b);
    g_autoptr(GPtrArray) old = ioc_output_blocks(a, TRUE);
    g_autoptr(GPtrArray) next = ioc_output_blocks(b, TRUE);
    g_assert_cmpuint(((IocBlock *)old->pdata[0])->revision, !=, ((IocBlock *)next->pdata[0])->revision);
    g_assert_cmpuint(((IocBlock *)old->pdata[1])->revision, ==, ((IocBlock *)next->pdata[1])->revision);
    g_autoptr(IocOutput) meta = replacement(b,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"B\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"abc\"},\"metadata\":{\"n\":2}}]", 1024);
    g_autoptr(GPtrArray) changed = ioc_output_blocks(meta, TRUE);
    g_assert_cmpuint(((IocBlock *)next->pdata[1])->revision, !=, ((IocBlock *)changed->pdata[1])->revision);
    g_autoptr(GString) many = g_string_new("[");
    for (guint i = 0; i < 256; i++)
        g_string_append(many, "{\"output_type\":\"stream\",\"text\":\"x\"},");
    g_string_append(many, "{\"output_type\":\"stream\",\"text\":\"x\"}]");
    g_assert_null(replacement(b, many->str, many->len));
    g_autoptr(IocOutput) empty = replacement(b, "[]", 0);
    g_assert_nonnull(empty);
    check_preview(empty, "");
}

static void streams(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"a\\u0000\\u001b[3\"}");
    check_preview(out, "a␀");
    push(out, "stream", "{\"text\":[]}");
    push(out, "status", "{}");
    push(out, "stream", "{\"name\":\"stdout\",\"text\":[\"1mβ\\u001b[0m\","
                        "\"\\u001b]8;;url\\u001b\\\\c\\u001b]8;;\\u0007\"]}");
    push(out, "stream", "{\"name\":\"stderr\",\"text\":\"warn\"}");
    push(out, "stream", "{\"name\":\"stderr\",\"text\":\"ing\\n\"}");
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"<ok>&\"}");
    check_preview(out, "a␀βc\n[stderr] warning\n<ok>&");

    g_autofree char *json = ioc_output_json(out);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_val *items = yyjson_doc_get_root(doc);
    g_assert_cmpuint(yyjson_arr_size(items), ==, 3);
    yyjson_val *first = yyjson_arr_get_first(items);
    const char raw[] = "a\0\033[31mβ\033[0m\033]8;;url\033\\c\033]8;;\a";
    g_assert_true(yyjson_equals_strn(yyjson_obj_get(first, "text"), raw, sizeof raw - 1));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(yyjson_arr_get(items, 1), "name"), "stderr"));
}

static void results(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    guint64 count;
    g_assert_false(ioc_output_count(out, &count));
    push(out, "execute_input", "{\"execution_count\":0,\"code\":\"hidden\"}");
    g_assert_true(ioc_output_count(out, &count));
    g_assert_cmpuint(count, ==, 0);
    const char *bundle = "\"data\":{\"text/plain\":[\"one\\n\",\"two\\u0000!\"],\"text/html\":\"<b>hidden</b>\","
                         "\"application/x-test+json\":{\"a\\u0000b\":[1e400,123456789012345678901234567890]}},"
                         "\"metadata\":{\"custom\":[1.2345678901234567890e-7,\"a\\u0000b\"]}";
    g_autofree char *event = g_strdup_printf("{ %s, \"transient\":{\"display_id\":\"x\"}}", bundle);
    push(out, "display_data", event);
    g_clear_pointer(&event, g_free);
    push(out, "update_display_data", "{\"data\":{\"text/plain\":\"ignored\"},\"transient\":{\"display_id\":\"other\"}}");
    push(out, "execute_result", "{\"execution_count\":0,\"data\":{\"text/plain\":\"42\"},\"transient\":{}}");
    push(out, "display_data", "{\"data\":{\"image/png\":\"abcd\",\"text/html\":\"<script>hidden</script>\"}}");
    push(out, "execute_reply", "{\"status\":\"ok\",\"execution_count\":0,\"user_expressions\":{}}");
    check_preview(out, "one\ntwo␀!\n42");
    g_autofree char *json = ioc_output_json(out);
    g_autofree char *expected = g_strdup_printf(
        "[{\"output_type\":\"display_data\",%s},"
        "{\"output_type\":\"execute_result\",\"execution_count\":0,\"data\":{\"text/plain\":\"42\"},\"metadata\":{}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"abcd\",\"text/html\":\"<script>hidden</script>\"},\"metadata\":{}}]", bundle);
    g_assert_cmpstr(json, ==, expected);
}

static void updates(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    const char *update = "{\"transient\":{\"display_id\":\"id\\u0000a\"},\"data\":{\"text/plain\":\"new\","
                         "\"application/x-test+json\":{\"v\":[1e400,123456789012345678901234567890]}},"
                         "\"metadata\":{\"image/png\":{\"width\":20}}}";
    push(out, "update_display_data", update);
    push(out, "display_data", "{\"transient\":{\"display_id\":\"id\\u0000a\"},\"data\":{\"text/plain\":\"old\"}}");
    push(out, "display_data", "{\"transient\":{\"display_id\":\"id\"},\"data\":{\"text/plain\":\"keep\"}}");
    push(out, "execute_result", "{\"execution_count\":8,\"transient\":{\"display_id\":\"id\\u0000a\"},"
         "\"metadata\":{\"gone\":true},\"data\":{\"text/plain\":\"old\"}}");
    push(out, "update_display_data", "{\"data\":{\"text/plain\":\"missing ID\"}}");
    check_preview(out, "old\nkeep\nold");
    g_autoptr(GPtrArray) before = ioc_output_blocks(out, FALSE);
    guint revision = ((IocBlock *)g_ptr_array_index(before, 1))->revision;
    push(out, "update_display_data", update);
    push(out, "update_display_data", update);
    check_preview(out, "new\nkeep\nnew");
    g_autoptr(GPtrArray) after = ioc_output_blocks(out, FALSE);
    g_assert_cmpuint(after->len, ==, 3);
    g_assert_cmpuint(((IocBlock *)g_ptr_array_index(after, 1))->revision, ==, revision);
    g_autofree char *json = ioc_output_json(out);
    g_assert_null(ioc_output_feedback(out, strlen(update) + 64));
    g_autofree char *feedback = ioc_output_feedback(out, 4096);
    g_assert_cmpstr(feedback, ==, json);
    g_assert_null(strstr(json, "transient"));
    g_assert_null(strstr(json, "gone"));
    g_assert_nonnull(strstr(json, "\"output_type\":\"execute_result\",\"execution_count\":8"));
    g_assert_nonnull(strstr(json, "[1e400,123456789012345678901234567890]"));
    g_assert_nonnull(strstr(json, "\"metadata\":{\"image/png\":{\"width\":20}}"));
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "update_display_data", update);
    check_preview(out, "new\nkeep\nnew");
    push(out, "stream", "{\"text\":\"replacement\"}");
    push(out, "update_display_data", update);
    check_preview(out, "replacement");
}

static void display_ids(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"text\":\"a\"}");
    push(out, "stream", "{\"text\":\"b\"}");
    push(out, "stream", "{\"name\":\"stderr\",\"text\":\"c\"}");
    const char *event = "{\"data\":{},\"transient\":{\"display_id\":\"a\\u0000β\"}}";
    push(out, "display_data", event);
    push(out, "execute_result", event);
    push(out, "display_data", "{\"data\":{},\"transient\":{\"display_id\":\"\"}}");
    push(out, "display_data", "{\"data\":{},\"transient\":{\"display_id\":42}}");
    push(out, "execute_reply", "{\"status\":\"error\",\"transient\":{\"display_id\":\"ignored\"}}");
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "update_display_data", event);
    g_autofree char *snapshot = ioc_output_json(out);
    g_assert_null(strstr(snapshot, "transient"));
    g_autoptr(GBytes) a = ioc_output_display_id(out, 2);
    g_autoptr(GBytes) b = ioc_output_display_id(out, 3);
    g_assert_nonnull(a);
    g_assert_nonnull(b);
    for (guint i = 0; i < 8; i++) {
        if (i != 2 && i != 3)
            g_assert_null(ioc_output_display_id(out, i));
    }
    push(out, "display_data", event);
    g_assert_null(ioc_output_display_id(out, 2));
    g_autoptr(GBytes) replacement = ioc_output_display_id(out, 0);
    g_assert_nonnull(replacement);
    push(out, "clear_output", "{}");
    g_assert_null(ioc_output_display_id(out, 0));
    g_clear_pointer(&out, ioc_output_free);
    g_assert_true(g_bytes_equal(a, b));
    g_assert_true(g_bytes_equal(a, replacement));
    g_assert_cmpmem(g_bytes_get_data(a, NULL), g_bytes_get_size(a), "a\0β", 4);
}

static void watched_updates(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autoptr(GBytes) key = g_bytes_new_static("x\0y", 3);
    ioc_output_watch(out, key);
    const char *ignored[] = { "null", "42", "{}", "\"\"", "\"x\"", "\"x\\u0000z\"" };
    for (guint i = 0; i < G_N_ELEMENTS(ignored); i++) {
        g_autofree char *json = g_strdup_printf("{\"transient\":{\"display_id\":%s},\"data\":{}}", ignored[i]);
        push(out, "update_display_data", json);
        g_assert_null(ioc_output_update(out, key));
    }
    push(out, "stream", "{\"text\":\"before\"}");
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "update_display_data", "{\"transient\":{\"display_id\":\"x\\u0000y\"},\"data\":{\"text/plain\":\"a\"}}");
    check_preview(out, "before");
    push(out, "display_data", "{\"transient\":{\"display_id\":\"x\\u0000y\"},\"data\":{\"text/plain\":\"b\"}}");
    check_preview(out, "b");
    push(out, "update_display_data", "{\"transient\":{\"display_id\":\"x\\u0000y\"},\"data\":{\"text/plain\":\"c\"}}");
    check_preview(out, "c");
    push(out, "clear_output", "{}");
    check_preview(out, "");
    yyjson_val *data = yyjson_obj_get(ioc_output_update(out, key), "data");
    g_assert_true(yyjson_equals_str(yyjson_obj_get(data, "text/plain"), "c"));
    g_autofree char *long_id = g_strnfill(IOC_DISPLAY_ID_LIMIT + 1, 'a');
    g_autofree char *event = g_strdup_printf("{\"transient\":{\"display_id\":\"%s\"},\"data\":{}}", long_id);
    push(out, "display_data", event);
    g_autoptr(GBytes) exact = ioc_output_display_id(out, 0);
    g_assert_cmpuint(g_bytes_get_size(exact), ==, IOC_DISPLAY_ID_LIMIT + 1);
    g_assert_null(ioc_output_display_key(out, 0));
}

static void blocks(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autofree char *line = g_strnfill(40000, 'x');
    g_autofree char *content = g_strdup_printf("{\"text\":\"%s\"}", line);
    push(out, "stream", content);
    push(out, "display_data", "{\"data\":{\"image/png\":\"abc\"}}");
    g_autoptr(GPtrArray) shown = ioc_output_blocks(out, TRUE);
    g_assert_cmpuint(shown->len, ==, 2);
    IocBlock *image = g_ptr_array_index(shown, 1);
    g_assert_true(yyjson_equals_str(yyjson_obj_get(image->data, "image/png"), "abc"));
    push(out, "clear_output", "{}");
    for (int i = 0; i < 500; i++)
        push(out, "display_data", "{\"data\":{\"text/plain\":\"item\"}}");
    g_autoptr(GPtrArray) bounded = ioc_output_blocks(out, TRUE);
    g_assert_cmpuint(bounded->len, <, 500);
    IocBlock *last = g_ptr_array_index(bounded, bounded->len - 1);
    g_assert_nonnull(strstr(last->text, "truncated"));
    g_autofree char *json = ioc_output_json(out);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    g_assert_cmpuint(yyjson_arr_size(yyjson_doc_get_root(doc)), ==, 500);
}

static void counts(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    guint64 count;
    push(out, "execute_result", "{\"execution_count\":18446744073709551615,\"data\":{}}");
    push(out, "execute_reply", "{\"status\":\"ok\"}");
    g_assert_true(ioc_output_count(out, &count));
    g_assert_cmpuint(count, ==, G_MAXUINT64);
    g_autofree char *json = ioc_output_json(out);
    g_assert_nonnull(strstr(json, "\"execution_count\":18446744073709551615"));
    push(out, "execute_reply", "{\"status\":\"ok\",\"execution_count\":10}");
    push(out, "execute_input", "{\"execution_count\":9}");
    g_assert_true(ioc_output_count(out, &count));
    g_assert_cmpuint(count, ==, 10);
}

static void errors(void)
{
    const char *reply = "{\"status\":\"error\",\"execution_count\":8,\"ename\":\"Error\",\"evalue\":\"shell\"}";
    const char *error = "{\"ename\":\"ValueError\",\"evalue\":\"bad\","
                        "\"traceback\":[\"line 1\",\"\\u001b[31mValueError: bad\\u001b[0m\"]}";
    for (int first = 0; first < 2; first++) {
        g_autoptr(IocOutput) out = ioc_output_new();
        if (first)
            push(out, "execute_reply", reply);
        push(out, "stream", "{\"name\":\"stdout\",\"text\":\"before\"}");
        push(out, "error", error);
        push(out, "stream", "{\"name\":\"stdout\",\"text\":\"after\"}");
        if (!first)
            push(out, "execute_reply", reply);
        check_preview(out, "before\nline 1\nValueError: bad\nafter");
        g_autofree char *json = ioc_output_json(out);
        g_assert_null(strstr(json, "shell"));
        g_assert_nonnull(strstr(json, "\"ename\":\"ValueError\""));
        g_assert_nonnull(strstr(json, "[31m"));
    }
}

static void error_text(void)
{
    const char *cases[][2] = {
        {"{\"ename\":\"ValueError\",\"evalue\":\"invalid\",\"traceback\":[\"line 1\",\"line 2\"]}",
         "line 1\nline 2\nValueError: invalid"},
        {"{\"ename\":\"ZeroDivisionError\",\"evalue\":\"division by zero\",\"traceback\":["
         "\"ZeroDivisionError  Traceback (most recent call last)\",\"\\u001b[31mZeroDivisionError\\u001b[0m: division by zero\"]}",
         "ZeroDivisionError  Traceback (most recent call last)\nZeroDivisionError: division by zero"},
        {"{\"ename\":\"\\u001b[32mOops\\u001b[0m\",\"evalue\":\"λ\\u0000!\",\"traceback\":[\"at fit\"]}",
         "at fit\nOops: λ␀!"},
        {"{\"evalue\":\"missing name\"}", "Execution failed: missing name"},
        /* Only streams interpret CR as a progress rewrite. */
        {"{\"ename\":\"Oops\",\"evalue\":\"a\\rb\\r\\nc\"}", "Oops: ab\nc"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(IocOutput) out = ioc_output_new();
        push(out, "error", cases[i][0]);
        check_preview(out, cases[i][1]);
        g_autofree char *json = ioc_output_json(out);
        g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
        g_autofree char *reader = ioc_output_read_text(yyjson_arr_get_first(yyjson_doc_get_root(doc)), NULL);
        g_assert_cmpstr(reader, ==, cases[i][1]);
    }
}

static void preview_ordinals(void)
{
    const char *json = "[{\"output_type\":\"stream\",\"text\":\"a\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"b\"}},"
        "{\"output_type\":\"stream\",\"text\":\"c\"},{\"output_type\":\"stream\",\"text\":\"d\"},"
        "{\"output_type\":\"error\",\"ename\":\"Oops\"},{\"output_type\":\"other\"},"
        "{\"output_type\":\"stream\",\"text\":\"e\"},{\"output_type\":\"error\",\"ename\":\"Bad\"},"
        "{\"output_type\":\"stream\",\"text\":\"f\"}]";
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(yyjson_doc_get_root(doc));
    const guint expected[] = {0, 1, G_MAXUINT, 4, G_MAXUINT, 7, 8};
    g_assert_cmpuint(blocks->len, ==, G_N_ELEMENTS(expected));
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = blocks->pdata[i];
        g_assert_cmpuint(block->ordinal, ==, expected[i]);
    }
}

static void error_after_limit(void)
{
    g_autofree char *line = g_strnfill(40000, 'x');
    g_autofree char *stream = g_strdup_printf("{\"name\":\"stdout\",\"text\":\"%s\"}", line);
    g_autofree char *error = g_strdup_printf("{\"ename\":\"FitFailed\",\"evalue\":\"bad\","
        "\"traceback\":[\"%s\",\"FitFailed: bad\"]}", line);
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", stream);
    push(out, "error", error);
    push(out, "display_data", "{\"metadata\":{\"keep\":7},\"data\":{\"image/png\":\"abc\"}}");
    push(out, "error", "{\"ename\":\"Second\",\"evalue\":\"λ\"}");
    g_autofree char *raw = ioc_output_json(out);
    g_autoptr(yyjson_doc) doc = yyjson_read(raw, strlen(raw), 0);
    yyjson_val *records = yyjson_doc_get_root(doc);
    g_autofree char *full = ioc_output_read_text(yyjson_arr_get(records, 1), NULL);
    g_assert_true(g_str_has_prefix(full, line));
    g_assert_cmpstr(full + strlen(line), ==, "\nFitFailed: bad");
    for (int i = 0; i < 3; i++) {
        g_autoptr(GPtrArray) blocks = i == 2 ? ioc_output_saved_blocks(records) : ioc_output_blocks(out, i == 1);
        g_autofree char *text = join_blocks(blocks);
        g_assert_nonnull(strstr(text, "FitFailed: bad"));
        g_assert_true(g_str_has_suffix(text, "Second: λ"));
        g_assert_cmpuint(blocks->len, ==, 4);
        for (guint j = 0; j < blocks->len; j++) {
            IocBlock *block = blocks->pdata[j];
            g_assert_cmpint(block->error, ==, j == 1 || j == 3);
            g_assert_cmpuint(block->ordinal, ==, j);
        }
        IocBlock *image = blocks->pdata[2];
        g_assert_true(yyjson_equals_str(yyjson_obj_get(image->data, "image/png"), "abc"));
        g_autofree char *metadata = yyjson_val_write(image->metadata, 0, NULL);
        g_assert_cmpstr(metadata, ==, "{\"keep\":7}");
        g_assert_cmpuint(strlen(text), <=, IOC_OUTPUT_PREVIEW_LIMIT + 64);
        g_assert_nonnull(strstr(text, "output truncated"));
        g_assert_true(g_utf8_validate(text, -1, NULL));
    }
    g_autofree char *same = ioc_output_json(out);
    g_assert_cmpstr(same, ==, raw);
}

static void error_limits(void)
{
    g_autofree char *invisible = g_strnfill(160000, 'x');
    g_autofree char *stream = g_strdup_printf("{\"text\":\"start\\u001b]%s\\u0007end\"}", invisible);
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", stream);
    push(out, "execute_reply", "{\"status\":\"error\",\"ename\":\"FitFailed\",\"evalue\":\"bad\"}");
    g_autofree char *provisional = live_preview(out);
    g_assert_null(strstr(provisional, "FitFailed"));
    g_autoptr(GPtrArray) complete = ioc_output_blocks(out, TRUE);
    g_assert_cmpuint(complete->len, ==, 2);
    IocBlock *reply = complete->pdata[1];
    g_assert_true(reply->error);
    g_assert_cmpuint(reply->ordinal, ==, 1);
    g_assert_cmpstr(reply->text, ==, "FitFailed: bad");
    g_autofree char *json = ioc_output_json(out);
    g_autofree char *reopened = saved_preview(json);
    g_assert_true(g_str_has_suffix(reopened, "FitFailed: bad"));

    g_autoptr(IocOutput) many = ioc_output_new();
    g_autoptr(GString) value = g_string_new(NULL);
    for (int i = 0; i < 512; i++)
        g_string_append(value, "λπ");
    g_autofree char *error = g_strdup_printf("{\"ename\":\"Bad%s\",\"evalue\":\"why %s\"}", value->str, value->str);
    for (int i = 0; i < 300; i++)
        push(many, "error", error);
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(many, TRUE);
    g_assert_cmpuint(blocks->len, ==, 257);  /* 256 records and one truncation notice. */
    gsize bytes = 0;
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = blocks->pdata[i];
        bytes += strlen(block->text);
        g_assert_true(g_utf8_validate(block->text, -1, NULL));
        if (i < 256) {
            g_assert_true(g_str_has_prefix(block->text, "Badλ"));
            g_assert_nonnull(strstr(block->text, "…: why λ"));
        } else {
            g_assert_nonnull(strstr(block->text, "output truncated"));
        }
    }
    g_assert_cmpuint(bytes, <=, IOC_OUTPUT_PREVIEW_LIMIT + 64);
    g_autofree char *raw = ioc_output_json(many);
    g_autoptr(yyjson_doc) doc = yyjson_read(raw, strlen(raw), 0);
    g_autofree char *full = ioc_output_read_text(yyjson_arr_get_first(yyjson_doc_get_root(doc)), NULL);
    g_autofree char *expected = g_strdup_printf("Bad%s: why %s", value->str, value->str);
    g_assert_cmpstr(full, ==, expected);

    g_autofree char *trace = g_strnfill(IOC_OUTPUT_READER_LIMIT, 'a');
    g_autofree char *huge = g_strdup_printf("{\"output_type\":\"error\",\"ename\":\"FitFailed\","
        "\"evalue\":\"bad\",\"traceback\":[\"%s\"]}", trace);
    g_autoptr(yyjson_doc) record = yyjson_read(huge, strlen(huge), 0);
    g_assert_null(ioc_output_read_text(yyjson_doc_get_root(record), NULL));
}

static void shell_error(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "execute_reply", "{\"status\":\"error\",\"execution_count\":7,"
                               "\"ename\":\"Oops\",\"evalue\":\"bad\\u0000!\"}");
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"late\"}");
    guint64 count;
    g_assert_true(ioc_output_count(out, &count));
    g_assert_cmpuint(count, ==, 7);
    g_autofree char *live = live_preview(out);
    g_assert_cmpstr(live, ==, "late");
    g_autofree char *json = ioc_output_json(out);
    g_assert_cmpstr(json, ==, "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"late\"},"
                              "{\"output_type\":\"error\",\"ename\":\"Oops\","
                              "\"evalue\":\"bad\\u0000!\",\"traceback\":[]}]");
    g_autofree char *again = ioc_output_json(out);
    g_assert_cmpstr(again, ==, json);
    g_autofree char *saved = saved_preview(json);
    g_assert_cmpstr(saved, ==, "late\nOops: bad␀!");
    g_autoptr(IocOutput) aborted = ioc_output_new();
    push(aborted, "execute_reply", "{\"status\":\"abort\"}");
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(aborted, TRUE);
    g_autofree char *text = join_blocks(blocks);
    g_assert_cmpstr(text, ==, "Execution aborted");
}

static void clear(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"old\"}");
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "execute_input", "{\"execution_count\":6}");
    push(out, "future_event", "not JSON");
    push(out, "execute_reply", "{\"status\":\"ok\"}");
    check_preview(out, "old");
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"new\"}");
    check_preview(out, "new");
    push(out, "clear_output", "{\"wait\":false}");
    check_preview(out, "");
    guint64 count;
    g_assert_true(ioc_output_count(out, &count));
    g_assert_cmpuint(count, ==, 6);
    g_autofree char *json = ioc_output_json(out);
    g_assert_cmpstr(json, ==, "[]");
}

static void saved_multiline(void)
{
    g_autofree char *saved = saved_preview(
        "[{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":[\"one\\n\",\"two\\u001b[\"]},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"0m!\"},"
        "{\"output_type\":\"future\",\"value\":1e400},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":[\"<\",\"&\",\">\"]}},"
        "{\"output_type\":\"error\",\"traceback\":\"reason\"}]");
    g_assert_cmpstr(saved, ==, "[stderr] one\ntwo!\n[Unsupported output]\n<&>\nreason");
    g_autofree char *latex = saved_preview("[{\"output_type\":\"display_data\",\"data\":{\"text/latex\":[\"x\",\"^2\"]}}]");
    g_assert_cmpstr(latex, ==, "x^2");
}

static void malformed_mime(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "display_data", "{\"data\":{\"image/png\":42,\"text/plain\":\"fallback\"}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":[\"bad\",false],\"text/latex\":\"x\"}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":\"\",\"text/latex\":\"y\"}}");
    push(out, "display_data", "{\"data\":{\"text/latex\":[\"a\",42,\"b\"]}}");
    push(out, "execute_result", "{\"data\":{\"text/plain\":\"after\"},\"execution_count\":1}");
    check_preview(out, "fallback\nx\ny\nafter");
    g_autofree char *json = ioc_output_json(out);
    g_assert_nonnull(strstr(json, "\"image/png\":42"));
    g_assert_nonnull(strstr(json, "[\"a\",42,\"b\"]"));
}

static void check_bundle(const char *data, const char *expected)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autofree char *content = g_strdup_printf("{\"execution_count\":7,\"data\":{%s},\"metadata\":{\"k\":1e400}}", data);
    push(out, "execute_result", content);
    check_preview(out, expected);
    g_autofree char *json = ioc_output_json(out);
    g_autofree char *exact = g_strdup_printf("[{\"output_type\":\"execute_result\",%s]", content + 1);
    g_assert_cmpstr(json, ==, exact);
}

static void literal_bundles(void)
{
    check_bundle("\"text/markdown\":[\"<b>**a**</b>\\n\",\"| a|b | 2 |\"],\"text/plain\":\"p\"",
                 "<b>**a**</b>\n| a|b | 2 |");
    check_bundle("\"text/plain\":\"p\",\"text/markdown\":\"![x](file:///sample) &lt;\"", "![x](file:///sample) &lt;");
    check_bundle("\"text/html\":\"ignored\",\"text/markdown\":\"m\",\"text/plain\":\"a|b 2\"", "a|b 2");
    check_bundle("\"text/markdown\":\"m\",\"text/plain\":\"p\",\"text/latex\":\"x\"", "p");
    check_bundle("\"text/latex\":\"x\",\"text/plain\":[\"a\",false],\"text/markdown\":\"m\"", "m");
    check_bundle("\"text/markdown\":\"m\",\"text/html\":null,\"text/plain\":\"\\u001B[31m\"", "m");
    check_bundle("\"text/markdown\":[\"bad\",0],\"text/plain\":\"p\"", "p");
    check_bundle("\"text/markdown\":[\"bad\",{}],\"text/csv\":[\"a,b\\r\\n\",\"=1,2\"]", "a,b\n=1,2");
    check_bundle("\"text/csv\":\"a,b\",\"text/plain\":\"p\"", "p");
    check_bundle("\"text/csv\":[null],\"text/latex\":\"not a formula\"", "not a formula");
    check_bundle("\"text/html\":\"<script>x</script>\",\"application/x+json\":{},\"text/markdown;x\":\"no\"", "");
    check_bundle("\"text/plain\":\"a\\rb\",\"text/html\":\"<a>\"", "ab");
    check_bundle("\"application/json\":null,\"text/markdown\":\"no\"", "null");
    check_bundle("\"text/plain\":\"p\",\"text/html\":\"h\",\"text/markdown\":\"m\",\"application/json\":[\"a\",\"b\"]",
                 "[\n  \"a\",\n  \"b\"\n]");
    check_bundle("\"application/json\":\"[1,null,true]\",\"text/plain\":\"p\"", "\"[1,null,true]\"");
    check_bundle("\"application/json\":{\"x\\u0000y\":[1e400,123456789012345678901234567890,-0.1200E+2,{},true]}",
                 "{\n  \"x\\u0000y\": [\n    1e400,\n    123456789012345678901234567890,\n    -0.1200E+2,\n    {},\n    true\n  ]\n}");
}

static void variant_limits(void)
{
    g_autofree char *open = g_strnfill(1000, '['), *close = g_strnfill(1000, ']');
    g_autofree char *deep = g_strdup_printf("\"application/json\":%snull%s,\"text/markdown\":\"m\"", open, close);
    check_bundle(deep, "m");
    g_autoptr(GString) wide = g_string_new("\"application/json\":[");
    for (guint i = 0; i < 40000; i++)
        g_string_append(wide, "0,");
    g_string_append(wide, "0],\"text/plain\":\"p\"");
    check_bundle(wide->str, "p");
    g_autofree char *large = g_strnfill(65536, 'x');
    g_autofree char *data = g_strdup_printf("\"application/json\":\"%s\",\"text/markdown\":\"%s\",\"text/plain\":\"p\"", large, large);
    check_bundle(data, "p");
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "display_data", "{\"data\":{\"text/markdown\":\"**m**\",\"text/plain\":[\"<p>\\r\\n\",\"\\u001b[1mβ\"]}}");
    g_autofree char *exact = g_strdup_printf("{\"data\":{\"text/plain\":[\"%s\",\"\"]}}", large);
    push(out, "display_data", exact);
    push(out, "display_data", "{\"data\":{}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":null}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":\"\"}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":[\"\",\"\"]}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":\"a\\u0000b\"}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":[\"bad\",null]}}");
    g_autofree char *over = g_strdup_printf("{\"data\":{\"text/plain\":[\"%s\",\"!\"]}}", large);
    push(out, "display_data", over);
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(out, TRUE);
    IocBlock *first = g_ptr_array_index(blocks, 0);
    g_autofree char *copy = ioc_output_copy_plain(first->data);
    IocBlock *second = g_ptr_array_index(blocks, 1);
    g_autofree char *full = ioc_output_copy_plain(second->data);
    g_assert_cmpstr(full, ==, large);
    for (guint i = 2; i < blocks->len; i++) {
        IocBlock *block = g_ptr_array_index(blocks, i);
        g_assert_null(ioc_output_copy_plain(block->data));
    }
    g_clear_pointer(&out, ioc_output_free);
    g_assert_cmpstr(copy, ==, "<p>\r\n\033[1mβ");
}

static void check_styles(GPtrArray *blocks, const char *expected, const IocSpan *spans, guint count)
{
    g_assert_cmpuint(blocks->len, ==, 1);
    IocBlock *block = g_ptr_array_index(blocks, 0);
    g_assert_cmpstr(block->text, ==, expected);
    g_assert_cmpuint(block->spans ? block->spans->len : 0, ==, count);
    for (guint i = 0; i < count; i++) {
        IocSpan span = g_array_index(block->spans, IocSpan, i);
        g_assert_cmpuint(span.start, ==, spans[i].start);
        g_assert_cmpuint(span.end, ==, spans[i].end);
        g_assert_cmpuint(span.foreground, ==, spans[i].foreground);
        g_assert_cmpint(span.bold, ==, spans[i].bold);
    }
}

static char *stream_part(const char *s, gsize len)
{
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *obj = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, obj);
    yyjson_mut_obj_add_str(doc, obj, "output_type", "stream");
    yyjson_mut_obj_add_str(doc, obj, "name", "stderr");
    yyjson_mut_obj_add_strn(doc, obj, "text", s, len);
    return yyjson_mut_write(doc, 0, NULL);
}

static void split_progress(void)
{
    const char *s = "old\rkeep\r\n\033[32mlonger λλ\r\033[1;31mβ\033[22m!\033[39m\033]8;;url\033\\.\033]52;;hidden\a\r";
    const IocSpan spans[] = { { 14, 16, 31, TRUE }, { 16, 17, 31, FALSE } };
    const char *expected = "[stderr] keep\nβ!.";
    for (const char *split = s; *split; split = g_utf8_next_char(split)) {
        g_autofree char *a = stream_part(s, split - s), *b = stream_part(split, strlen(split));
        g_autoptr(IocOutput) out = ioc_output_new();
        push(out, "stream", a);
        push(out, "stream", b);
        g_autoptr(GPtrArray) live = ioc_output_blocks(out, FALSE);
        check_styles(live, expected, spans, G_N_ELEMENTS(spans));
        g_autofree char *raw = ioc_output_json(out);
        g_autofree char *whole = stream_part(s, strlen(s));
        g_autofree char *snapshot = g_strdup_printf("[%s]", whole);
        g_assert_cmpstr(raw, ==, snapshot);
        /* Unlike the live accumulator, a notebook can have adjacent records. */
        g_autofree char *saved = g_strdup_printf("[%s,%s]", a, b);
        g_autoptr(yyjson_doc) doc = yyjson_read(saved, strlen(saved), 0);
        g_autoptr(GPtrArray) restored = ioc_output_saved_blocks(yyjson_doc_get_root(doc));
        check_styles(restored, expected, spans, G_N_ELEMENTS(spans));
        g_autoptr(GPtrArray) report = ioc_output_report_blocks(yyjson_doc_get_root(doc));
        check_styles(report, expected, spans, G_N_ELEMENTS(spans));
    }
}

static void progress_boundaries(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"text\":\"first\\nlong 10%\\r\"}");
    check_preview(out, "first\nlong 10%");
    push(out, "stream", "{\"text\":[\"50%\\r\",\"OK\\r\",\"\\n\",\"\\u001b[1mλ\\r\"]}");
    push(out, "stream", "{\"name\":\"other\",\"text\":\"new\\r\"}");
    push(out, "stream", "{\"name\":\"other\\u0000\",\"text\":\"next\"}");
    push(out, "stream", "{\"name\":\"stderr\",\"text\":\"\\rA\\r\\rB\\r\\u001b[2K\"}");
    check_preview(out, "first\nOK\nλ\nnew\nnext\n[stderr] B");
    const IocSpan bold = { 9, 11, 0, TRUE };
    g_autoptr(GPtrArray) live = ioc_output_blocks(out, TRUE);
    check_styles(live, "first\nOK\nλ\nnew\nnext\n[stderr] B", &bold, 1);
    push(out, "clear_output", "{\"wait\":true}");
    push(out, "stream", "{\"text\":\"clean\"}");
    g_autoptr(GPtrArray) clean = ioc_output_blocks(out, TRUE);
    check_styles(clean, "clean", NULL, 0);
    push(out, "clear_output", "{}");
    push(out, "display_data", "{\"data\":{\"text/plain\":[\"\\u001b[3\",\"4mλ\\u001b[1m!\\u001b[0m.\"]}}");
    const IocSpan styles[] = { { 0, 2, 34, FALSE }, { 2, 3, 34, TRUE } };
    g_autoptr(GPtrArray) plain = ioc_output_blocks(out, TRUE);
    check_styles(plain, "λ!.", styles, 2);
}

static void control_limits(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"text\":\"\\u001b[8mnot hidden\\u001b[2K\\u001b[38;2;1;31;32m!\\u001b[?1;31m?"
                        "\\u001bPsecret\\u001b\\\\\\u001b(B.\\u009d52;secret\\u009c\\u001b[1;3\"}");
    g_autoptr(GPtrArray) clean = ioc_output_blocks(out, TRUE);
    check_styles(clean, "not hidden!?.", NULL, 0);
    push(out, "clear_output", "{}");
    g_autoptr(GString) flood = g_string_new(NULL);
    for (guint i = 0; i < 1000; i++)
        g_string_append(flood, "\033[31mx\033[my");
    g_autofree char *styles = stream_part(flood->str, flood->len);
    push(out, "stream", styles);
    g_autoptr(GPtrArray) styled = ioc_output_blocks(out, TRUE);
    IocBlock *block = g_ptr_array_index(styled, 0);
    g_assert_cmpuint(strlen(block->text), ==, 2009);
    g_assert_cmpuint(block->spans->len, <=, 512);
    push(out, "clear_output", "{}");
    g_string_truncate(flood, 0);
    for (guint i = 0; i < 70000; i++)
        g_string_append(flood, "x\r");
    g_autofree char *frames = stream_part(flood->str, flood->len);
    push(out, "stream", frames);
    g_autofree char *preview = live_preview(out);
    g_assert_nonnull(strstr(preview, "truncated"));
    g_assert_cmpuint(strlen(preview), <, 64);
    check_preview(out, preview);
}

static void bounded(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    for (guint i = 0; i < 12000; i++)
        push(out, "stream", "{\"name\":\"stdout\",\"text\":\"☃\"}");
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"end\"}");
    g_autofree char *live = live_preview(out);
    g_assert_true(g_utf8_validate(live, -1, NULL));
    g_assert_cmpuint(strlen(live), <, 32 * 1024 + 64);
    g_assert_nonnull(strstr(live, "truncated"));
    check_preview(out, live);
    g_autofree char *json = ioc_output_json(out);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_val *items = yyjson_doc_get_root(doc);
    g_assert_cmpuint(yyjson_arr_size(items), ==, 1);
    yyjson_val *text = yyjson_obj_get(yyjson_arr_get_first(items), "text");
    g_assert_cmpuint(yyjson_get_len(text), ==, 36003);
    g_assert_true(g_str_has_suffix(yyjson_get_str(text), "end"));
}

static void preview_limits(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autofree char *prefix = g_strnfill(32 * 1024 - 1, 'x');
    g_autofree char *event = g_strdup_printf("{\"data\":{\"text/plain\":\"%sλ\"}}", prefix);
    push(out, "display_data", event);
    g_autofree char *live = live_preview(out);
    g_assert_true(g_utf8_validate(live, -1, NULL));
    g_assert_true(g_str_has_prefix(live, prefix));
    g_assert_nonnull(strstr(live, "truncated"));
    check_preview(out, live);

    push(out, "clear_output", "{}");
    g_autofree char *hidden = g_strnfill(256 * 1024, 'x');
    g_autofree char *escape = g_strdup_printf("{\"text\":\"start\\u001b]%s\\u0007end\"}", hidden);
    push(out, "stream", escape);
    g_autofree char *shortened = live_preview(out);
    g_assert_true(g_str_has_prefix(shortened, "start"));
    g_assert_nonnull(strstr(shortened, "truncated"));
    check_preview(out, shortened);
}

static void report_wave(void)
{
    g_autoptr(yyjson_doc) doc = yyjson_read_file("tests/fixtures/wave-6.ipynb", YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_assert_nonnull(doc);
    yyjson_val *cell = yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(doc), "cells"), 4);
    g_assert_true(yyjson_equals_str(yyjson_obj_get(cell, "id"), "quarter-hours"));
    yyjson_val *outputs = yyjson_obj_get(cell, "outputs");
    yyjson_val *lines = yyjson_obj_get(yyjson_arr_get_first(outputs), "text");
    g_assert_cmpuint(yyjson_arr_size(lines), ==, 672);
    g_autoptr(GPtrArray) report = ioc_output_report_blocks(outputs);
    g_assert_cmpuint(report->len, ==, 1);
    IocBlock *log = report->pdata[0];
    g_assert_false(log->truncated);
    g_assert_cmpuint(strlen(log->text), >, IOC_OUTPUT_PREVIEW_LIMIT);
    const char *next = log->text;
    size_t i, n;
    yyjson_val *line;
    yyjson_arr_foreach(lines, i, n, line) {
        g_assert_true(g_str_has_prefix(next, yyjson_get_str(line)));
        next += yyjson_get_len(line);
    }
    g_assert_cmpstr(next, ==, "");
    g_assert_nonnull(strstr(log->text, "Sun 23:45"));
    g_autoptr(GPtrArray) preview = ioc_output_saved_blocks(outputs);
    IocBlock *short_log = preview->pdata[0];
    g_assert_true(short_log->truncated);
    g_assert_null(strstr(short_log->text, "Sun 23:45"));
}

static void report_progress(void)
{
    g_autoptr(GString) records = g_string_new("[");
    for (guint i = 0; i < 12000; i++)
        g_string_append(records, "{\"output_type\":\"stream\",\"text\":[\"working...\",\" 99%\\r\"]},");
    g_string_append(records,
        "{\"output_type\":\"stream\",\"text\":\"\\u001b[1;3\"},"
        "{\"output_type\":\"stream\",\"text\":\"2mλ\\r\"},"
        "{\"output_type\":\"stream\",\"text\":[\"\\n\\u001b]secret\",\"\\u001b\"]},"
        "{\"output_type\":\"stream\",\"text\":\"\\\\OK\\r\"},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"old\\r!\"},"
        "{\"output_type\":\"error\",\"ename\":\"Failed\",\"evalue\":\"why\",\"traceback\":[\"where\"]}]");
    g_autoptr(yyjson_doc) doc = yyjson_read(records->str, records->len, 0);
    g_autoptr(GPtrArray) report = ioc_output_report_blocks(yyjson_doc_get_root(doc));
    g_assert_cmpuint(report->len, ==, 2);
    IocBlock *log = report->pdata[0], *error = report->pdata[1];
    g_assert_cmpuint(log->ordinal, ==, G_MAXUINT);
    g_assert_false(log->truncated);
    g_assert_cmpstr(log->text, ==, "λ\nOK\n[stderr] !");
    g_assert_cmpuint(log->spans->len, ==, 2);
    IocSpan span = g_array_index(log->spans, IocSpan, 1);
    g_assert_cmpuint(span.start, ==, 3);
    g_assert_cmpuint(span.end, ==, 5);
    g_assert_true(span.bold);
    g_assert_cmpuint(span.foreground, ==, 32);
    g_assert_true(error->error);
    g_assert_cmpuint(error->ordinal, ==, 12005);
    g_assert_cmpuint(error->trace_len, ==, 5);
    g_assert_cmpstr(error->text, ==, "where\nFailed: why");
}

static void check_report_bounds(GPtrArray *blocks)
{
    gsize bytes = 0;
    g_assert_cmpuint(blocks->len, <=, 2048);
    for (guint i = 0; i < blocks->len; i++) {
        IocBlock *block = blocks->pdata[i];
        g_assert_true(g_utf8_validate(block->text, -1, NULL));
        bytes += strlen(block->text);
        if (block->truncated)
            g_assert_nonnull(strstr(block->text, "truncated"));
    }
    g_assert_cmpuint(bytes, <=, IOC_OUTPUT_REPORT_LIMIT);
}

static void report_mime(void)
{
    g_autofree char *large = g_strnfill(65536, 'a');
    g_autofree char *records = g_strdup_printf(
        "[{\"output_type\":\"execute_result\",\"metadata\":{\"k\":true},\"data\":{\"text/plain\":\"rounded\","
        "\"application/json\":[\"%s\",1e400,123456789012345678901234567890,-0.1200E+2]}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/markdown\":\"%s\",\"text/plain\":\"short\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"h\",\"text/markdown\":\"m\",\"text/plain\":\"p\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":[\"bad\",false],\"text/csv\":[\"x,\",\"y\"]}},"
        "{\"output_type\":\"display_data\",\"data\":{\"application/json\":\"[1,null]\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"application/json\":null}}]", large, large);
    g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_val *outputs = yyjson_doc_get_root(doc);
    g_autoptr(GPtrArray) report = ioc_output_report_blocks(outputs);
    g_autofree char *json = g_strdup_printf("[\n  \"%s\",\n  1e400,\n  123456789012345678901234567890,\n  -0.1200E+2\n]", large);
    const char *expected[] = { json, large, "p", "x,y", "\"[1,null]\"", "null" };
    g_assert_cmpuint(report->len, ==, G_N_ELEMENTS(expected));
    for (guint i = 0; i < report->len; i++) {
        IocBlock *block = report->pdata[i];
        g_assert_false(block->truncated);
        g_assert_cmpuint(block->ordinal, ==, i);
        g_assert_true(block->record == yyjson_arr_get(outputs, i));
        g_assert_true(block->data == yyjson_obj_get(block->record, "data"));
        g_assert_true(block->metadata == yyjson_obj_get(block->record, "metadata"));
        g_assert_cmpstr(block->text, ==, expected[i]);
    }
    g_autoptr(GPtrArray) preview = ioc_output_saved_blocks(outputs);
    g_assert_cmpstr(((IocBlock *)preview->pdata[0])->text, ==, "rounded");
}

static void report_json_budget(void)
{
    const char *pretty = "{\n  \"x\": 1.25e-12\n}";
    const guint remaining[] = { strlen(pretty), 14, 8, 0 };
    for (guint i = 0; i < G_N_ELEMENTS(remaining); i++) {
        g_autofree char *prefix = g_strnfill(IOC_OUTPUT_REPORT_LIMIT - remaining[i], 'x');
        g_autofree char *records = g_strdup_printf(
            "[{\"output_type\":\"stream\",\"text\":\"%s\"},"
            "{\"output_type\":\"display_data\",\"data\":{\"application/json\":{\"x\":1.25e-12},\"text/plain\":\"p\"}},"
            "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"unavailable\"}}]", prefix);
        g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), YYJSON_READ_NUMBER_AS_RAW);
        g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(doc));
        g_assert_cmpuint(blocks->len, ==, 3);
        check_report_bounds(blocks);
        IocBlock *json = blocks->pdata[1], *html = blocks->pdata[2];
        if (i == 0) {
            g_assert_false(json->truncated);
            g_assert_cmpstr(json->text, ==, pretty);
        } else {
            g_assert_true(json->truncated);
            g_assert_nonnull(strstr(json->text, "application/json omitted"));
            g_assert_null(strstr(json->text, "1.25"));
        }
        g_assert_false(html->truncated);
        g_assert_cmpstr(html->text, ==, "");
    }
    g_autofree char *open = g_strnfill(80, '['), *close = g_strnfill(80, ']');
    g_autofree char *records = g_strdup_printf(
        "[{\"output_type\":\"display_data\",\"data\":{\"application/json\":%snull%s,\"text/plain\":\"rounded\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"after\"}}]", open, close);
    g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), 0);
    g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(doc));
    g_assert_cmpuint(blocks->len, ==, 2);
    IocBlock *json = blocks->pdata[0], *after = blocks->pdata[1];
    g_assert_true(json->truncated);
    g_assert_nonnull(strstr(json->text, "application/json omitted"));
    g_assert_null(strstr(json->text, "rounded"));
    g_assert_false(after->truncated);
    g_assert_cmpstr(after->text, ==, "after");
}

static void report_json_size(void)
{
    g_autofree char *s = g_strnfill(IOC_OUTPUT_REPORT_LIMIT - 2, 'x');
    for (guint i = 0; i < 2; i++) {
        g_autofree char *records = g_strdup_printf(
            "[{\"output_type\":\"display_data\",\"data\":{\"application/json\":\"%s%s\",\"text/plain\":\"short\"}}]",
            s, i ? "\\n" : "");
        g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), 0);
        g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(doc));
        g_assert_cmpuint(blocks->len, ==, 1);
        check_report_bounds(blocks);
        IocBlock *block = blocks->pdata[0];
        if (i) {
            g_assert_true(block->truncated);
            g_assert_nonnull(strstr(block->text, "application/json omitted"));
            g_assert_null(strstr(block->text, "short"));
        } else {
            g_assert_false(block->truncated);
            g_assert_cmpuint(strlen(block->text), ==, IOC_OUTPUT_REPORT_LIMIT);
        }
    }
}

static void report_limits(void)
{
    g_autofree char *full = g_strnfill(IOC_OUTPUT_REPORT_LIMIT, 'x');
    g_autofree char *records = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%s\"}]", full);
    g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), 0);
    g_autoptr(GPtrArray) exact = ioc_output_report_blocks(yyjson_doc_get_root(doc));
    g_assert_cmpuint(exact->len, ==, 1);
    IocBlock *stream = exact->pdata[0];
    g_assert_false(stream->truncated);
    g_assert_cmpuint(strlen(stream->text), ==, IOC_OUTPUT_REPORT_LIMIT);

    g_autofree char *hidden = g_strnfill(4 * IOC_OUTPUT_REPORT_LIMIT, 'h');
    for (int work = 0; work <= 1; work++) {
        g_autofree char *array = g_strdup_printf(
            "[{\"output_type\":\"stream\",\"text\":\"start%s%sEND\"},"
            "{\"output_type\":\"error\",\"ename\":\"Failed\",\"evalue\":\"why\"},"
            "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"image\"}},"
            "{\"output_type\":\"error\",\"ename\":\"Later\",\"evalue\":\"λ\"}]",
            work ? "\\u001b]" : "", work ? hidden : full);
        g_autoptr(yyjson_doc) parsed = yyjson_read(array, strlen(array), 0);
        g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(parsed));
        g_assert_cmpuint(blocks->len, ==, 4);
        check_report_bounds(blocks);
        IocBlock *log = blocks->pdata[0], *error = blocks->pdata[1], *image = blocks->pdata[2], *later = blocks->pdata[3];
        g_assert_true(log->truncated);
        g_assert_true(g_str_has_prefix(log->text, "start"));
        g_assert_null(strstr(log->text, "END"));
        if (work)
            g_assert_cmpuint(strlen(log->text), <, 64);
        g_assert_true(error->error);
        g_assert_cmpstr(error->text, ==, "Failed: why");
        g_assert_false(image->truncated);
        g_assert_cmpstr(image->text, ==, "");
        g_assert_true(yyjson_equals_str(yyjson_obj_get(image->data, "image/png"), "image"));
        g_assert_true(later->error);
        g_assert_cmpstr(later->text, ==, "Later: λ");
    }
}

static void report_style_limit(void)
{
    g_autoptr(GString) text = g_string_new(NULL);
    for (guint i = 0; i < 17000; i++)
        g_string_append(text, "\033[31mx\033[my");
    for (guint rewrite = 0; rewrite < 2; rewrite++) {
        if (rewrite)
            g_string_append(text, "\rOK");
        g_autofree char *stream = stream_part(text->str, text->len);
        g_autofree char *records = g_strdup_printf("[%s]", stream);
        g_autoptr(yyjson_doc) doc = yyjson_read(records, strlen(records), 0);
        g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(doc));
        g_assert_cmpuint(blocks->len, ==, 1);
        IocBlock *log = blocks->pdata[0];
        if (rewrite) {
            g_assert_false(log->truncated);
            check_styles(blocks, "[stderr] OK", NULL, 0);
        } else {
            g_assert_true(log->truncated);
            g_assert_cmpuint(log->spans->len, ==, 16384);
            g_assert_nonnull(strstr(log->text, "styling truncated"));
        }
    }
}

static void report_block_limit(void)
{
    g_autoptr(GString) records = g_string_new("[");
    for (guint i = 0; i < 2048; i++)
        g_string_append(records, "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"x\"}},");
    records->str[records->len - 1] = ']';
    g_autoptr(yyjson_doc) doc = yyjson_read(records->str, records->len, 0);
    g_autoptr(GPtrArray) exact = ioc_output_report_blocks(yyjson_doc_get_root(doc));
    g_assert_cmpuint(exact->len, ==, 2048);
    g_assert_cmpstr(((IocBlock *)exact->pdata[2047])->text, ==, "x");
    records->str[records->len - 1] = ',';
    g_string_append(records, "{\"output_type\":\"error\",\"ename\":\"Late failure\"}]");
    g_autoptr(yyjson_doc) longer = yyjson_read(records->str, records->len, 0);
    g_autoptr(GPtrArray) blocks = ioc_output_report_blocks(yyjson_doc_get_root(longer));
    g_assert_cmpuint(blocks->len, ==, 2048);
    check_report_bounds(blocks);
    IocBlock *notice = blocks->pdata[2046], *error = blocks->pdata[2047];
    g_assert_true(notice->truncated);
    g_assert_null(notice->data);
    g_assert_true(error->error);
    g_assert_cmpuint(error->ordinal, ==, 2048);
    g_assert_cmpstr(error->text, ==, "Late failure");

    g_autofree char *message = g_strnfill(1024, 'x');
    g_string_printf(records, "[{\"output_type\":\"error\",\"ename\":\"First\",\"evalue\":\"%s\"}", message);
    for (guint i = 0; i < 2048; i++)
        g_string_append(records, ",{\"output_type\":\"error\",\"ename\":\"Oops\"}");
    g_string_append_c(records, ']');
    g_autoptr(yyjson_doc) failures = yyjson_read(records->str, records->len, 0);
    g_autoptr(GPtrArray) errors = ioc_output_report_blocks(yyjson_doc_get_root(failures));
    g_assert_cmpuint(errors->len, ==, 2048);
    check_report_bounds(errors);
    IocBlock *first = errors->pdata[0], *last = errors->pdata[2047];
    g_assert_true(first->error && first->truncated);
    g_assert_true(g_str_has_prefix(first->text, "First: x"));
    g_assert_true(last->error && last->truncated);
    g_assert_true(g_str_has_prefix(last->text, "Oops"));
}

static void invalid(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"kept\"}");
    push(out, "clear_output", "{\"wait\":true}");
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_output_push(out, "display_data", "{", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_false(ioc_output_push(out, "stream", "{\"text\":[\"partial\",1]}", NULL));
    g_assert_false(ioc_output_push(out, "error", "{\"traceback\":[\"partial\",null]}", NULL));
    g_assert_false(ioc_output_push(out, "execute_input", "{\"execution_count\":18446744073709551616}", NULL));
    check_preview(out, "kept");
    g_autofree char *saved = saved_preview("not JSON");
    g_assert_cmpstr(saved, ==, "");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/output/direct", direct_outputs);
    g_test_add_func("/output/table-snapshots", table_snapshots);
    g_test_add_func("/output/streams", streams);
    g_test_add_func("/output/results", results);
    g_test_add_func("/output/updates", updates);
    g_test_add_func("/output/display-ids", display_ids);
    g_test_add_func("/output/watched-updates", watched_updates);
    g_test_add_func("/output/blocks", blocks);
    g_test_add_func("/output/counts", counts);
    g_test_add_func("/output/errors", errors);
    g_test_add_func("/output/error-text", error_text);
    g_test_add_func("/output/preview-ordinals", preview_ordinals);
    g_test_add_func("/output/error-after-limit", error_after_limit);
    g_test_add_func("/output/error-limits", error_limits);
    g_test_add_func("/output/shell-error", shell_error);
    g_test_add_func("/output/clear", clear);
    g_test_add_func("/output/saved-multiline", saved_multiline);
    g_test_add_func("/output/malformed-mime", malformed_mime);
    g_test_add_func("/output/literal-bundles", literal_bundles);
    g_test_add_func("/output/variant-limits", variant_limits);
    g_test_add_func("/output/split-progress", split_progress);
    g_test_add_func("/output/progress-boundaries", progress_boundaries);
    g_test_add_func("/output/control-limits", control_limits);
    g_test_add_func("/output/bounded", bounded);
    g_test_add_func("/output/preview-limits", preview_limits);
    g_test_add_func("/output/report/wave", report_wave);
    g_test_add_func("/output/report/progress", report_progress);
    g_test_add_func("/output/report/mime", report_mime);
    g_test_add_func("/output/report/json-budget", report_json_budget);
    g_test_add_func("/output/report/json-size", report_json_size);
    g_test_add_func("/output/report/limits", report_limits);
    g_test_add_func("/output/report/block-limit", report_block_limit);
    g_test_add_func("/output/report/style-limit", report_style_limit);
    g_test_add_func("/output/invalid", invalid);
    return g_test_run();
}
