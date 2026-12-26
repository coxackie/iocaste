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
    push(out, "display_data", "{\"data\":{\"text/plain\":\"a\\u0000b\"}}");
    push(out, "display_data", "{\"data\":{\"text/plain\":[\"bad\",null]}}");
    g_autofree char *over = g_strdup_printf("{\"data\":{\"text/plain\":[\"%s\",\"!\"]}}", large);
    push(out, "display_data", over);
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(out, TRUE);
    IocBlock *first = g_ptr_array_index(blocks, 0);
    g_autofree char *copy = ioc_output_copy_plain(first->data);
    for (guint i = 1; i < blocks->len; i++) {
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

static void invalid(void)
{
    g_autoptr(IocOutput) out = ioc_output_new();
    push(out, "stream", "{\"name\":\"stdout\",\"text\":\"kept\"}");
    push(out, "clear_output", "{\"wait\":true}");
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_output_push(out, "display_data", "{", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_false(ioc_output_push(out, "stream", "{\"text\":[\"partial\",1]}", NULL));
    g_assert_false(ioc_output_push(out, "execute_input", "{\"execution_count\":18446744073709551616}", NULL));
    check_preview(out, "kept");
    g_autofree char *saved = saved_preview("not JSON");
    g_assert_cmpstr(saved, ==, "");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/output/direct", direct_outputs);
    g_test_add_func("/output/streams", streams);
    g_test_add_func("/output/results", results);
    g_test_add_func("/output/updates", updates);
    g_test_add_func("/output/display-ids", display_ids);
    g_test_add_func("/output/watched-updates", watched_updates);
    g_test_add_func("/output/blocks", blocks);
    g_test_add_func("/output/counts", counts);
    g_test_add_func("/output/errors", errors);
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
    g_test_add_func("/output/invalid", invalid);
    return g_test_run();
}
