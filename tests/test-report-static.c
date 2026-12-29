#include "report-static.h"
#include "nbjson.h"

#include <string.h>

#define WIDGET "\"application/vnd.jupyter.widget-view+json\":{\"model_id\":\"<private>\"}"
#define PLOTLY "\"application/vnd.plotly.v1+json\":{\"data\":[{\"type\":\"bar\"}]}"

static const char *saved(const char *name, guint cell, guint output, gboolean image, gboolean animation)
{
    g_autofree char *path = g_strdup_printf("tests/fixtures/%s.ipynb", name);
    g_autoptr(yyjson_doc) doc = yyjson_read_file(path, YYJSON_READ_NUMBER_AS_RAW, NULL, NULL);
    g_assert_nonnull(doc);
    yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(doc), "cells");
    yyjson_val *outputs = yyjson_obj_get(yyjson_arr_get(cells, cell), "outputs");
    yyjson_val *data = yyjson_obj_get(yyjson_arr_get(outputs, output), "data");
    g_assert_true(yyjson_is_obj(data));
    return ioc_report_static_note(data, image, animation);
}

static const char *note(const char *json, gboolean image, gboolean animation)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(doc);
    return ioc_report_static_note(yyjson_doc_get_root(doc), image, animation);
}

static void widgets(void)
{
    const char *text = "Widget: saved output only, not live state.";
    g_assert_cmpstr(saved("m7-saved", 0, 0, FALSE, FALSE), ==, text);
    g_assert_cmpstr(saved("m7-julia", 4, 0, TRUE, FALSE), ==, "Widget: saved static image only.");
    g_assert_cmpstr(note("{\"text/latex\":\"x\"," WIDGET "}", FALSE, FALSE), ==, text);
    g_assert_cmpstr(note("{" WIDGET "}", FALSE, FALSE), ==, text);
}

static void plotly(void)
{
    const char *none = "Plotly: no saved figure available for this report.";
    g_assert_cmpstr(saved("m3-formats", 0, 1, TRUE, FALSE), ==, "Plotly: saved static image only.");
    g_assert_cmpstr(saved("m3-formats", 0, 5, FALSE, FALSE), ==, none);
    /* The PNG is present, but the caller could not export it. */
    g_assert_cmpstr(saved("m3-formats", 0, 1, FALSE, FALSE), ==, none);
    g_assert_cmpstr(note("{" PLOTLY ",\"text/latex\":\"x\"}", FALSE, FALSE), ==, none);
    g_assert_cmpstr(note("{" PLOTLY "}", FALSE, FALSE), ==, none);
    g_assert_cmpstr(note("{" PLOTLY "," WIDGET "}", FALSE, FALSE), ==,
                    "Widget and Plotly: no saved figure available for this report.");
    g_assert_cmpstr(note("{" WIDGET "," PLOTLY ",\"image/png\":\"...\"}", TRUE, FALSE), ==,
                    "Widget and Plotly: saved static image only.");
}

static void animations(void)
{
    const char *frame = "Animation: first decoded frame only.";
    g_assert_cmpstr(saved("animation", 0, 0, TRUE, TRUE), ==, frame);
    g_assert_null(saved("animation", 0, 0, TRUE, FALSE));
    g_assert_cmpstr(ioc_report_static_note(NULL, TRUE, TRUE), ==, frame);
    g_assert_cmpstr(note("{" WIDGET "}", TRUE, TRUE), ==,
                    "Widget: first decoded frame of the saved animation only.");
    g_assert_cmpstr(note("{" PLOTLY "}", TRUE, TRUE), ==,
                    "Plotly: first decoded frame of the saved animation only.");
    g_assert_cmpstr(note("{" PLOTLY "," WIDGET "}", TRUE, TRUE), ==,
                    "Widget and Plotly: first decoded frame of the saved animation only.");
}

static void unrelated(void)
{
    g_assert_null(ioc_report_static_note(NULL, FALSE, FALSE));
    g_assert_null(note("[]", FALSE, FALSE));
    g_assert_null(note("{}", TRUE, FALSE));
    g_assert_null(saved("m3-formats", 0, 0, TRUE, FALSE));
    g_assert_null(note("{\"application/vnd.jupyter.widget-state+json\":{},"
                       "\"application/vnd.plotly.v1+json\\u0000extra\":{},"
                       "\"text/html\":\"Plotly.newPlot()\",\"application/x-other\":{" WIDGET "}}",
                       FALSE, FALSE));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/report-static/widgets", widgets);
    g_test_add_func("/report-static/plotly", plotly);
    g_test_add_func("/report-static/animations", animations);
    g_test_add_func("/report-static/unrelated", unrelated);
    return g_test_run();
}
