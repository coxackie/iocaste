#pragma once

#include <glib.h>
#include <yyjson.h>

/* The live test executes only the setup and one section of this built-in
 * notebook. The offline workflow also needs the saved outputs of every cell. */
typedef struct {
    yyjson_mut_doc *doc;
    yyjson_mut_val *cells;
    unsigned count;
} StationBook;

static yyjson_mut_val *station_cell(StationBook *book, const char *kind, const char *source)
{
    yyjson_mut_doc *doc = book->doc;
    yyjson_mut_val *cell = yyjson_mut_arr_add_obj(doc, book->cells);
    g_autofree char *id = g_strdup_printf("weekly-%03zu", yyjson_mut_arr_size(book->cells));
    yyjson_mut_obj_add_strcpy(doc, cell, "id", id);
    yyjson_mut_obj_add_obj(doc, cell, "metadata");
    yyjson_mut_obj_add_str(doc, cell, "cell_type", kind);
    yyjson_mut_obj_add_strcpy(doc, cell, "source", source);
    if (g_str_equal(kind, "code")) {
        yyjson_mut_obj_add_uint(doc, cell, "execution_count", ++book->count);
        yyjson_mut_obj_add_arr(doc, cell, "outputs");
    }
    return cell;
}

static yyjson_mut_val *station_output(StationBook *book, yyjson_mut_val *cell, const char *type)
{
    yyjson_mut_val *output = yyjson_mut_arr_add_obj(book->doc, yyjson_mut_obj_get(cell, "outputs"));
    yyjson_mut_obj_add_str(book->doc, output, "output_type", type);
    return output;
}

static void station_result(StationBook *book, const char *source, const char *result)
{
    yyjson_mut_doc *doc = book->doc;
    yyjson_mut_val *cell = station_cell(book, "code", source);
    yyjson_mut_val *output = station_output(book, cell, "execute_result");
    yyjson_mut_obj_add_uint(doc, output, "execution_count", book->count);
    yyjson_mut_obj_add_obj(doc, output, "metadata");
    yyjson_mut_obj_add_strcpy(doc, yyjson_mut_obj_add_obj(doc, output, "data"), "text/plain", result);
}

static void station_section(StationBook *book, int station)
{
    yyjson_mut_doc *doc = book->doc;
    g_autofree char *heading = g_strdup_printf("%s## Station %02d\n\nSynthetic readings in **cm**, Monday to Sunday.",
        station == 1 ? "# Weekly water levels\n\n" : "", station);
    station_cell(book, "markdown", heading);

    static const int offsets[] = {5, 23, 8, 16, 37, 13, 3};
    g_autoptr(GString) levels = g_string_new("[");
    g_autoptr(GString) points = g_string_new(NULL);
    int sum = 0, low = G_MAXINT, high = G_MININT;
    for (unsigned i = 0; i < G_N_ELEMENTS(offsets); i++) {
        int value = station * 5 + offsets[i];
        g_string_append_printf(levels, "%s%d", i ? ", " : "", value);
        g_string_append_printf(points, "%s%u,%d", i ? " " : "", 20 + i * 50, 110 - value);
        sum += value;
        low = MIN(low, value);
        high = MAX(high, value);
    }
    g_string_append_c(levels, ']');
    g_autofree char *readings = g_strdup_printf("station = %d\nlevels = %s", station, levels->str);
    yyjson_mut_val *cell = station_cell(book, "code", readings);
    yyjson_mut_val *meta = yyjson_mut_obj_get(cell, "metadata");
    yyjson_mut_arr_add_str(doc, yyjson_mut_obj_add_arr(doc, meta, "tags"), "readings");
    if (station == 2) {
        yyjson_mut_obj_add_bool(doc, meta, "editable", false);
        yyjson_mut_obj_add_bool(doc, meta, "deletable", false);
        yyjson_mut_obj_add_bool(doc, yyjson_mut_obj_add_obj(doc, meta, "jupyter"), "source_hidden", true);
    }

    station_cell(book, "markdown", "### Summary\n\nCompute the average and the two extremes.");
    char mean[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(mean, sizeof mean, "%.1f", (double)sum / G_N_ELEMENTS(offsets));
    station_result(book, "mean = sum(levels) / len(levels)\nmean", mean);
    g_autofree char *extremes = g_strdup_printf("(%d, %d)", low, high);
    station_result(book, "low, high = min(levels), max(levels)\nlow, high", extremes);

    station_cell(book, "markdown", "### Profile\n\nCompare the peak with the rest of the week.");
    cell = station_cell(book, "code", "display(spark(levels), raw=True)");
    yyjson_mut_val *output = station_output(book, cell, "display_data");
    yyjson_mut_obj_add_obj(doc, output, "metadata");
    yyjson_mut_val *data = yyjson_mut_obj_add_obj(doc, output, "data");
    g_autofree char *svg = g_strdup_printf("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"340\" height=\"120\">"
        "<polyline fill=\"none\" stroke=\"#3584e4\" stroke-width=\"3\" points=\"%s\"/></svg>", points->str);
    g_autofree char *plain = g_strconcat("Levels: ", levels->str, NULL);
    yyjson_mut_obj_add_strcpy(doc, data, "image/svg+xml", svg);
    yyjson_mut_obj_add_strcpy(doc, data, "text/plain", plain);
    g_autofree char *range = g_strdup_printf("%d", high - low);
    station_result(book, "max(levels) - min(levels)", range);

    cell = station_cell(book, "code", "print(f\"S{station:02} peak: {high} cm\")");
    if (station == 2) {
        meta = yyjson_mut_obj_get(cell, "metadata");
        yyjson_mut_obj_add_bool(doc, meta, "collapsed", true);
        yyjson_mut_obj_add_bool(doc, meta, "scrolled", true);
        yyjson_mut_obj_add_bool(doc, yyjson_mut_obj_add_obj(doc, meta, "jupyter"), "outputs_hidden", true);
    }
    output = station_output(book, cell, "stream");
    yyjson_mut_obj_add_str(doc, output, "name", "stdout");
    g_autofree char *text = g_strdup_printf("S%02d peak: %d cm\n", station, high);
    yyjson_mut_obj_add_strcpy(doc, output, "text", text);
    station_cell(book, "code", "summary = (low, mean, high)");
    station_cell(book, "markdown", "The peak falls on **Friday**.");
}

static char *stations_json(void)
{
    static const char setup[] =
        "from IPython.display import display\n\n"
        "def spark(levels):\n"
        "    points = ' '.join(f'{20 + i * 50},{110 - v}' for i, v in enumerate(levels))\n"
        "    svg = (f'<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"340\" height=\"120\">'\n"
        "           f'<polyline fill=\"none\" stroke=\"#3584e4\" stroke-width=\"3\" points=\"{points}\"/></svg>')\n"
        "    return {'image/svg+xml': svg, 'text/plain': f'Levels: {levels}'}\n";
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "nbformat", 4);
    yyjson_mut_obj_add_uint(doc, root, "nbformat_minor", 5);
    StationBook book = {doc, yyjson_mut_obj_add_arr(doc, root, "cells"), 0};
    yyjson_mut_val *cell = station_cell(&book, "code", setup);
    yyjson_mut_val *meta = yyjson_mut_obj_get(cell, "metadata");
    yyjson_mut_arr_add_str(doc, yyjson_mut_obj_add_arr(doc, meta, "tags"), "setup");
    for (int station = 1; station <= 9; station++)
        station_section(&book, station);

    meta = yyjson_mut_obj_add_obj(doc, root, "metadata");
    yyjson_mut_val *kernel = yyjson_mut_obj_add_obj(doc, meta, "kernelspec");
    yyjson_mut_obj_add_str(doc, kernel, "name", "python3");
    yyjson_mut_obj_add_str(doc, kernel, "language", "python");
    yyjson_mut_obj_add_str(doc, kernel, "display_name", "Python 3");
    yyjson_mut_val *n0 = yyjson_mut_obj_add_obj(doc, meta, "n0");
    yyjson_mut_obj_add_bool(doc, n0, "synthetic", true);
    yyjson_mut_obj_add_str(doc, n0, "units", "cm");
    char *json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    g_assert_nonnull(json);
    return json;
}
