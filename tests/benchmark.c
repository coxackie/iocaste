/* Private desktop load and live Python probes. */
#include "private-wayland.h"
#include <cairo.h>
#include <locale.h>

static cairo_status_t append_png(void *bytes, const unsigned char *data, unsigned int length)
{
    g_byte_array_append(bytes, data, length);
    return CAIRO_STATUS_SUCCESS;
}

static char *png(guint i)
{
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1024, 768);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, (i * 39 % 256) / 255., 109 / 255., 191 / 255.);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 231 / 255., 201 / 255., 85 / 255.);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_line_width(cr, 5);
    cairo_move_to(cr, 0, 0);
    cairo_line_to(cr, 1024, 768);
    cairo_stroke(cr);
    cairo_status_t status = cairo_status(cr);
    cairo_destroy(cr);

    g_autoptr(GByteArray) bytes = g_byte_array_new();
    if (status == CAIRO_STATUS_SUCCESS)
        status = cairo_surface_write_to_png_stream(surface, append_png, bytes);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS) {
        g_printerr("PNG %u: %s\n", i, cairo_status_to_string(status));
        return NULL;
    }
    return g_base64_encode(bytes->data, bytes->len);
}

static gboolean workload(const char *runtime, const char *name, guint cells, gboolean images)
{
    g_autoptr(GString) book = g_string_new("{\n \"cells\": [\n");
    for (guint i = 0; i < cells; i++) {
        if (interrupted)
            return FALSE;
        if (i)
            g_string_append(book, ",\n");
        g_string_append(book, "  {\n   \"cell_type\": \"code\",\n   \"execution_count\": ");
        if (images)
            g_string_append_printf(book, "%u", i + 1);
        else
            g_string_append(book, "null");
        g_string_append_printf(book, ",\n   \"id\": \"cell-%u\",\n   \"metadata\": {},\n   \"outputs\": [", i);
        if (images) {
            g_autofree char *data = png(i);
            if (!data)
                return FALSE;
            g_string_append_printf(book,
                "\n    {\n     \"data\": {\n      \"image/png\": \"%s\",\n"
                "      \"text/plain\": [\n       \"fallback %u\"\n      ]\n     },\n"
                "     \"metadata\": {},\n     \"output_type\": \"display_data\"\n    }\n   ", data, i);
        }
        g_string_append_printf(book, "],\n   \"source\": [\n    \"2 + %u\"\n   ]\n  }", i);
    }
    g_string_append(book, "\n ],\n \"metadata\": {},\n \"nbformat\": 4,\n \"nbformat_minor\": 5\n}\n");
    g_autofree char *path = g_build_filename(runtime, name, NULL);
    g_autoptr(GError) error = NULL;
    if (!g_file_set_contents(path, book->str, book->len, &error)) {
        g_printerr("%s\n", error->message);
        return FALSE;
    }
    return TRUE;
}


static gboolean probe(Wayland *w, const char *gui, const char *mode, const char *libdir)
{
    gboolean python = g_str_equal(mode, "python");
    gboolean replacements = g_str_equal(mode, "replacements");
    if (python || g_str_equal(mode, "simple"))
        use_x11(w);
    else if (g_str_equal(mode, "ibus"))
        w->env = g_environ_setenv(w->env, "GTK_IM_MODULE", "ibus", TRUE);
    if (!replacements)
        w->env = g_environ_unsetenv(w->env, "G_DEBUG");

    const char *test = "/probe/load";
    if (python || replacements) {
        w->env = g_environ_setenv(w->env, "IOC_LIVE_KERNEL", "python3", TRUE);
        w->env = g_environ_setenv(w->env, "JUPYTER_RUNTIME_DIR", w->runtime, TRUE);
        test = python ? "/live/python-responsiveness" : "/probe/replacements";
        if (replacements) {
            w->env = g_environ_setenv(w->env, "GTK_IM_MODULE", "gtk-im-context-simple", TRUE);
            w->env = g_environ_setenv(w->env, "GSK_RENDERER", "gl", TRUE);
            w->env = g_environ_unsetenv(w->env, "LIBGL_ALWAYS_SOFTWARE");
            w->env = g_environ_setenv(w->env, "M5_REPLACE", "1", TRUE);
        }
    } else {
        if (!workload(w->runtime, "code100.ipynb", 100, FALSE) ||
            !workload(w->runtime, "code500.ipynb", 500, FALSE) ||
            !workload(w->runtime, "png40.ipynb", 40, TRUE))
            return FALSE;
        w->env = g_environ_setenv(w->env, "IOC_LOAD_FIXTURES", w->runtime, TRUE);
    }
    w->env = g_environ_setenv(w->env, "LD_LIBRARY_PATH", libdir, TRUE);
    g_print("%s, GTK_IM_MODULE=%s\n", g_environ_getenv(w->env, "GDK_BACKEND"),
            g_environ_getenv(w->env, "GTK_IM_MODULE"));
    fflush(stdout);
    const char *args[] = { gui, "-p", test, NULL };
    return run_command(NULL, args, w->env, 90) && connections_closed(w->runtime);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    g_autofree char *mode = NULL;
    const char *modes[] = { "simple", "wayland", "ibus", "python", "replacements", NULL };
    GOptionEntry entries[] = {
        { "probe", 0, 0, G_OPTION_ARG_STRING, &mode, "Offline: simple, wayland, ibus; live Python: python, replacements", "MODE" },
        { 0 }
    };
    g_autoptr(GOptionContext) options = g_option_context_new("- run a private desktop probe");
    g_autoptr(GError) error = NULL;
    if (!parse_options(options, entries, &argc, &argv, &error) || argc != 1 || !mode || !g_strv_contains(modes, mode)) {
        g_printerr("%s\n", error ? error->message : "Expected --probe simple|wayland|ibus|python|replacements");
        return 2;
    }
    g_autofree char *gui = test_tool("test-gui");
    if (!executable(gui))
        return 2;
    g_autofree char *libdir = cyllene_libdir();
    if (!libdir)
        return 1;
    catch_interrupts();
    Wayland w = { 0 };
    gboolean ok = start_wayland(&w, "iocaste-bench-XXXXXX") && probe(&w, gui, mode, libdir);
    return stop_wayland(&w) && ok && !interrupted ? 0 : 1;
}
