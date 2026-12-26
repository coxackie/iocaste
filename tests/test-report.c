#include "report.h"

#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

static char *render(const IocNotebook *book, gboolean include_code)
{
    g_autoptr(GError) error = NULL;
    char *html = ioc_report_html(book, include_code, &error);
    g_assert_no_error(error);
    g_assert_nonnull(html);
    g_assert_true(g_utf8_validate(html, -1, NULL));
    g_assert_true(g_str_has_prefix(html, "<!doctype html>"));
    g_assert_true(g_str_has_suffix(html, "</body></html>\n"));
    g_assert_nonnull(strstr(html, "default-src 'none'"));
    g_assert_nonnull(strstr(html, "img-src data:"));
    g_assert_nonnull(strstr(html, "script-src 'none'"));
    g_assert_null(strstr(html, "unsafe-inline"));
    g_assert_null(strstr(html, "<script"));
    g_assert_null(strstr(html, "<svg"));
    g_assert_null(strstr(html, "src=\"data:image/svg"));
    g_assert_null(strstr(html, "<iframe"));
    g_assert_null(strstr(html, " href="));
    return html;
}

static IocNotebook *parse(const char *json)
{
    g_autoptr(GError) error = NULL;
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), &error);
    g_assert_no_error(error);
    return book;
}

static void snapshot(void)
{
    g_autoptr(IocNotebook) live = parse("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{\"opaque\":\"not-for-export\"},"
        "\"cells\":[{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"original\",\"outputs\":[]},"
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"<script>raw</script>\\u0000tail\"}]}");
    IocCell *cell = ioc_notebook_cell(live, 0);
    g_assert_true(ioc_cell_set_source(cell, "secret = '<&>\"'\n</code></pre><script>", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, &(guint64){17},
        "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"committed\"}]", NULL));
    g_autoptr(IocNotebook) book = ioc_notebook_snapshot(live);
    g_assert_true(ioc_cell_set_source(cell, "newer", -1, NULL));
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    g_clear_pointer(&live, ioc_notebook_free);
    guint64 revision = ioc_notebook_revision(book);
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    g_autofree char *shown = render(book, TRUE);
    g_autofree char *hidden = render(book, FALSE);
    g_assert_nonnull(strstr(shown, "secret = &#39;&lt;&amp;&gt;&quot;&#39;"));
    g_assert_nonnull(strstr(shown, "&lt;/code&gt;&lt;/pre&gt;&lt;script&gt;"));
    g_assert_null(strstr(shown, "newer"));
    g_assert_null(strstr(hidden, "secret"));
    g_assert_null(strstr(hidden, "original"));
    g_assert_null(strstr(hidden, "not-for-export"));
    g_assert_nonnull(strstr(hidden, "committed"));
    g_assert_nonnull(strstr(hidden, "Execution 17"));
    g_assert_nonnull(strstr(hidden, "&lt;script&gt;raw&lt;/script&gt;␀tail"));
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(before, ==, after);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_true(ioc_notebook_is_dirty(book));
}

static void markdown(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 0, "markdown");
    const char *source = "# Notes &amp; tests\n\n> **Strong** and *emphasis*, ~~removed~~.\n\n"
        "3. ordered\n4. second\n\n- [x] task\n\n| A | B |\n|---|---:|\n| 1 | 2 |\n\n"
        "```html\" onclick=bad\n</code><script>bad</script>\n```\n\n"
        "<iframe src=x></iframe>\n\n[Read me](javascript:alert(1)) and [site](https://invalid.example/)\n\n"
        "![a *nested* label](file:///etc/passwd) ![remote](https://invalid.example/track)\n\n"
        "![injected](data:image/svg+xml,bad) &lt;script&gt; `&amp;`";
    g_assert_true(ioc_cell_set_source(cell, source, -1, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_nonnull(strstr(html, "<h1>Notes &amp; tests</h1>"));
    g_assert_nonnull(strstr(html, "<blockquote>"));
    g_assert_nonnull(strstr(html, "<strong>Strong</strong> and <em>emphasis</em>, <del>removed</del>"));
    g_assert_nonnull(strstr(html, "<ol start=\"3\">"));
    g_assert_nonnull(strstr(html, "☑ task"));
    g_assert_nonnull(strstr(html, "<table>"));
    g_assert_nonnull(strstr(html, "<td class=\"right\">2</td>"));
    g_assert_nonnull(strstr(html, "&lt;/code&gt;&lt;script&gt;bad&lt;/script&gt;"));
    g_assert_nonnull(strstr(html, "&lt;iframe"));
    g_assert_nonnull(strstr(html, "<code>&amp;amp;</code>"));
    g_assert_nonnull(strstr(html, "Read me"));
    g_assert_nonnull(strstr(html, "Image omitted: a nested label"));
    g_assert_null(strstr(html, "<img"));
    g_assert_null(strstr(html, "invalid.example"));
    g_assert_null(strstr(html, "file:///"));
    g_assert_null(strstr(html, "javascript:"));
    g_assert_null(strstr(html, "data:image/svg"));
    g_assert_null(strstr(html, "onclick"));
}

static void outputs(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    const char *json = "["
        "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":[\"old\\r\",\"progress\"]},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"\\u001b[1;31mΔ <bad>\\u001b[0m\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/markdown\":[\"**first**\",\" <script>\"]}},"
        "{\"output_type\":\"error\",\"traceback\":[\"line one\",\"line two & three\"]},"
        "{\"output_type\":\"error\",\"ename\":\"Error\",\"evalue\":\"<details>\"},"
        "{\"output_type\":\"execute_result\",\"data\":{\"application/json\":{\"n\":1e400,\"k\":\"</samp>\"}}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"**literal**\",\"text/html\":\"unused-html\","
        "\"text/markdown\":\"**not selected**\"}}]";
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, json, NULL));
    g_autofree char *html = render(book, FALSE);
    const char *ordered[] = { "progress", "[stderr] ", "<span class=\"c31\"><b>Δ &lt;bad&gt;</b></span>",
        "<strong>first</strong> &lt;script&gt;", "line one\nline two &amp; three", "Error: &lt;details&gt;",
        "1e400", "&lt;/samp&gt;", "**literal**" };
    const char *p = html;
    for (guint i = 0; i < G_N_ELEMENTS(ordered); i++) {
        p = strstr(p, ordered[i]);
        g_assert_nonnull(p);
    }
    g_assert_null(strchr(html, '\033'));
    g_assert_null(strstr(html, "unused-html"));
    g_assert_null(strstr(html, "not selected"));
}

static void unsupported(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    const char *json = "["
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg>secret-svg</broken>\","
        "\"text/html\":\"secret-html\",\"application/javascript\":\"secret-js\",\"</p><script>\":false}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='8193' height='1'/>\",\"text/plain\":\"wide SVG\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='16' height='16'/>\\u0000tail\",\"text/plain\":\"bad SVG NUL\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"PHN2Zz48L3N2Zz4=\",\"text/plain\":\"fake PNG\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":[\"iVBORw0KGgo=\",true],\"text/plain\":\"bad array\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgo=\\u0000\",\"text/plain\":\"bad NUL\"}},"
        /* A valid 8193 × 1 PNG must still fail the side limit. */
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgoAAAANSUhEUgAAIAEAAAABAQAAAACx8nbz"
        "AAAAEklEQVR4nGNgGAWjYBQwjFgAAAQCAAGBoWAYAAAAAElFTkSuQmCC\",\"text/plain\":\"too wide\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/jpeg\":\"!!!!\",\"text/plain\":\"invalid JPEG\"}}]";
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, json, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_null(strstr(html, "secret-"));
    g_assert_null(strstr(html, "<img"));
    g_assert_nonnull(strstr(html, "No static representation: image/svg+xml, text/html"));
    g_assert_nonnull(strstr(html, "&lt;/p&gt;&lt;script&gt;"));
    g_assert_nonnull(strstr(html, "wide SVG"));
    g_assert_nonnull(strstr(html, "bad SVG NUL"));
    g_assert_nonnull(strstr(html, "fake PNG"));
    g_assert_nonnull(strstr(html, "bad array"));
    g_assert_nonnull(strstr(html, "bad NUL"));
    g_assert_nonnull(strstr(html, "too wide"));
    g_assert_nonnull(strstr(html, "invalid JPEG"));
}

static void limits(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_autofree char *empty = render(book, FALSE);
    g_assert_nonnull(strstr(empty, "No visible cells"));
    g_autoptr(GString) source = g_string_new("# Discard partial heading\n\n");
    for (guint i = 0; i < 100; i++)
        g_string_append(source, "> ");
    g_string_append(source, "<script>deep</script>");
    IocCell *cell = ioc_notebook_insert(book, 0, "markdown");
    g_assert_true(ioc_cell_set_source(cell, source->str, -1, NULL));
    g_autofree char *long_text = g_strnfill(50000, 'z');
    g_autofree char *json = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%sEND\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"never\"}}]", long_text);
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 1), NULL, json, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_null(strstr(html, "<h1>"));
    g_assert_nonnull(strstr(html, "Markdown shown as text"));
    g_assert_nonnull(strstr(html, "&lt;script&gt;deep"));
    g_assert_nonnull(strstr(html, "output truncated"));
    g_assert_null(strstr(html, "END"));
    g_assert_nonnull(strstr(html, "No static representation: text/html"));
    g_autoptr(IocNotebook) future = ioc_notebook_open("tests/fixtures/extensions.ipynb", NULL);
    g_assert_nonnull(future);
    g_autofree char *unknown = render(future, TRUE);
    g_assert_nonnull(strstr(unknown, "Unsupported cell 2"));
    g_assert_nonnull(strstr(unknown, "Unsupported output"));
}

static void math(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 0, "markdown");
    g_assert_true(ioc_cell_set_source(cell, "Inline $x^2$ and display $$x+1$$. $\\badcommand{<script>}$", -1, NULL));
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 1), NULL,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/latex\":[\"$y\",\"^2$\"],\"text/plain\":\"square\"}}]", NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_nonnull(strstr(html, "$x^2$"));
    g_assert_nonnull(strstr(html, "$$x+1$$"));
    g_assert_nonnull(strstr(html, "$y^2$"));
    g_assert_nonnull(strstr(html, "<code>$\\badcommand{&lt;script&gt;}$</code>"));
    if (!strstr(html, "<img class=\"math\"") && !g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(html, "<code>$x^2$</code>"));
        g_assert_nonnull(strstr(html, "square"));
        g_test_message("Sandboxed math unavailable; checked readable TeX");
        return;
    }
    g_assert_nonnull(strstr(html, "<img class=\"math\""));
    g_assert_nonnull(strstr(html, "<img class=\"math display\""));
    g_assert_nonnull(strstr(html, "alt=\"$y^2$\" src=\"data:image/png;base64,iVBOR"));
}

static void raster(void)
{
    g_autoptr(IocNotebook) book = parse("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"![A *red* \\\"plot\\\"](attachment:red%20plot.png)\","
        "\"attachments\":{\"red plot.png\":{\"image/png\":[\"iVBORw0KGgoAAAANSUhEUgAAACQAAAASCAIAAAC8Qet/\\n\","
        "\"AAAAIElEQVR42mP4z8BAN8QwatmoZaOWjVo2atmoZaOWkYYAkw6FlzoWT0EAAAAASUVORK5CYII=\"]}}}]}");
    g_autofree char *html = render(book, FALSE);
    g_autoptr(IocNotebook) ordered = ioc_notebook_open("tests/fixtures/ordered.ipynb", NULL);
    g_assert_nonnull(ordered);
    g_autofree char *plots = render(ordered, FALSE);
    g_assert_nonnull(strstr(plots, "broken image"));
    g_assert_nonnull(strstr(plots, "[stderr] after"));
    g_assert_null(strstr(plots, "temporary"));
    if (!strstr(html, "<img") && !g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(html, "Image omitted: A red &quot;plot&quot;"));
        g_assert_nonnull(strstr(plots, "red"));
        g_test_message("Sandboxed raster unavailable; checked image fallbacks");
        return;
    }
    g_assert_nonnull(strstr(html, "width=\"36\" alt=\"A red &quot;plot&quot;\" src=\"data:image/png;base64,iVBOR"));
    const char *p = strstr(plots, "before");
    g_assert_nonnull(p);
    const char *alts[] = { "red", "green", "blue" };
    for (guint i = 0; i < G_N_ELEMENTS(alts); i++) {
        g_autofree char *expected = g_strdup_printf("alt=\"%s\" src=\"data:image/png;base64,iVBOR", alts[i]);
        p = strstr(p, expected);
        g_assert_nonnull(p);
    }
    g_assert_nonnull(strstr(p, "[stderr] after"));
}

static void svg(void)
{
    g_autoptr(IocNotebook) julia = ioc_notebook_open("tests/fixtures/m7-julia.ipynb", NULL);
    g_autoptr(IocNotebook) notes = ioc_notebook_open("tests/fixtures/markdown.ipynb", NULL);
    g_autoptr(IocNotebook) mixed = ioc_notebook_open("tests/fixtures/mime-priority.ipynb", NULL);
    g_assert_nonnull(julia);
    g_assert_nonnull(notes);
    g_assert_nonnull(mixed);
    g_autofree char *plot = render(julia, FALSE);
    g_autofree char *attachment = render(notes, TRUE);
    g_autofree char *alternatives = render(mixed, FALSE);
    g_autoptr(IocNotebook) result = ioc_notebook_new();
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(result, 0), NULL,
        "[{\"output_type\":\"execute_result\",\"data\":{\"image/png\":\"broken\",\"text/plain\":\"<square>\","
        "\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24'>"
        "<script>secret-script</script><rect width='24' height='24' fill='red'/></svg>\"}}]", NULL));
    g_autofree char *square = render(result, FALSE);
    g_assert_null(strstr(square, "secret-script"));
    if (!strstr(alternatives, "<img class=\"plot\"") && !g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(square, "&lt;square&gt;"));
        g_assert_nonnull(strstr(plot, "2 × 2 · 1² + 3 = 4"));
        g_assert_nonnull(strstr(attachment, "Image omitted: One cycle"));
        g_test_message("Sandboxed images unavailable; checked SVG fallbacks");
        return;
    }
    /* A saved display_data string array and a single-string Markdown attachment. */
    g_assert_nonnull(strstr(plot, "width=\"368\" alt=\"2 × 2 · 1² + 3 = 4\" src=\"data:image/png;base64,iVBOR"));
    g_assert_nonnull(strstr(attachment, "width=\"560\" alt=\"One cycle, with the five quarter-turn samples marked\" "
                                         "src=\"data:image/png;base64,iVBOR"));
    g_assert_nonnull(strstr(alternatives, "width=\"36\" alt=\"vector\" src=\"data:image/png;base64,iVBOR"));
    g_assert_nonnull(strstr(square, "width=\"24\" alt=\"&lt;square&gt;\" src=\"data:image/png;base64,iVBOR"));
    g_assert_false(ioc_notebook_is_dirty(julia));
}

static void publication(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-report-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *source = g_build_filename(dir, "A <note> & B.ipynb", NULL);
    g_autofree char *path = g_build_filename(dir, "report.HTML", NULL);
    g_autofree char *link = g_build_filename(dir, "link.html", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, source, NULL));
    g_autofree char *disk = NULL;
    g_assert_true(g_file_get_contents(source, &disk, NULL, NULL));
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), "pending", -1, NULL));
    g_autoptr(IocNotebook) copy = ioc_notebook_snapshot(book);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFile) alias = g_file_new_for_path(link);
    g_autoptr(GFile) notebook = g_file_new_for_path(source);
    g_autoptr(GFile) remote = g_file_new_for_uri("https://example.invalid/report.html");
    g_autoptr(GError) error = NULL;
    g_assert_cmpint(ioc_report_write(copy, remote, TRUE, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_cmpint(ioc_report_write(copy, notebook, TRUE, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_cmpint(ioc_report_write(copy, file, FALSE, &error), ==, IOC_WRITE_PUBLISHED);
    g_assert_no_error(error);
    g_assert_cmpint(ioc_report_write(copy, file, TRUE, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    g_assert_cmpint(symlink(source, link), ==, 0);
    g_assert_cmpint(ioc_report_write(copy, alias, TRUE, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_assert_true(g_file_test(link, G_FILE_TEST_IS_SYMLINK));
    g_autofree char *saved = NULL, *html = NULL;
    g_assert_true(g_file_get_contents(path, &html, NULL, NULL));
    g_assert_nonnull(strstr(html, "A &lt;note&gt; &amp; B.ipynb"));
    g_assert_null(strstr(html, dir));
    g_assert_null(strstr(html, "pending"));
    g_assert_true(g_file_get_contents(source, &saved, NULL, NULL));
    g_assert_cmpstr(saved, ==, disk);
    g_assert_cmpstr(ioc_notebook_path(copy), ==, source);
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_cmpint(g_unlink(link), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(source), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/report/snapshot", snapshot);
    g_test_add_func("/report/markdown", markdown);
    g_test_add_func("/report/outputs", outputs);
    g_test_add_func("/report/unsupported", unsupported);
    g_test_add_func("/report/limits", limits);
    g_test_add_func("/report/math", math);
    g_test_add_func("/report/raster", raster);
    g_test_add_func("/report/svg", svg);
    g_test_add_func("/report/publication", publication);
    return g_test_run();
}
