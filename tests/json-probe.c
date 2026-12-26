/* Optional I0 experiment: strict DOM read + compact write, no notebook editing.
 * Run each mode in a fresh process. JSON goes to stdout, measurements to stderr. */
#include <glib.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <yyjson.h>

int main(int argc, char **argv)
{
    if (argc != 4 || !(g_str_equal(argv[1], "yyjson") || g_str_equal(argv[1], "json-c") ||
                       g_str_equal(argv[1], "relaxed"))) {
        g_printerr("Usage: json-probe yyjson|json-c|relaxed FILE ITERATIONS\n");
        return 2;
    }
    g_autofree char *input = NULL;
    gsize length;
    guint64 rounds;
    if (!g_ascii_string_to_unsigned(argv[3], 10, 1, 100000, &rounds, NULL) ||
        !g_file_get_contents(argv[2], &input, &length, NULL) || length >= G_MAXINT)
        return 2;

    gboolean raw = g_str_equal(argv[1], "yyjson");
    int flags = JSON_TOKENER_VALIDATE_UTF8;
    if (g_str_equal(argv[1], "json-c"))
        flags |= JSON_TOKENER_STRICT;
    gint64 start = g_get_monotonic_time();
    for (guint i = 1; i <= rounds; i++) {
        if (raw) {
            yyjson_doc *doc = yyjson_read(input, length, YYJSON_READ_NUMBER_AS_RAW);
            if (!doc)
                return 1;
            char *output = yyjson_write(doc, 0, NULL);
            g_assert_nonnull(output);
            if (i == rounds)
                fputs(output, stdout);
            free(output);
            yyjson_doc_free(doc);
        } else {
            struct json_tokener *tok = json_tokener_new();
            json_tokener_set_flags(tok, flags);
            struct json_object *doc = json_tokener_parse_ex(tok, input, (int)length);
            if (!doc) {
                g_printerr("%s: %s at byte %zu\n", argv[1],
                           json_tokener_error_desc(json_tokener_get_error(tok)),
                           json_tokener_get_parse_end(tok));
                json_tokener_free(tok);
                return 1;
            }
            const char *output = json_object_to_json_string_ext(doc, JSON_C_TO_STRING_PLAIN);
            g_assert_nonnull(output);
            if (i == rounds)
                fputs(output, stdout);
            json_object_put(doc);
            json_tokener_free(tok);
        }
    }
    gint64 elapsed = g_get_monotonic_time() - start;
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    g_printerr("%s %s: %.1f us/round, peak RSS %ld KiB\n", argv[1], argv[2],
               (double)elapsed / rounds, usage.ru_maxrss);
    return 0;
}
