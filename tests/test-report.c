#include "report.h"
#include "output.h"
#include "pdf.h"
#include "table.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void check_html(const char *html)
{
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

    const char *css = strstr(html, "<style>");
    g_assert_nonnull(css);
    css += strlen("<style>");
    const char *end = strstr(css, "</style>");
    g_assert_nonnull(end);
    g_assert_null(strstr(end, "<style>"));
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(checksum, (const guchar *)css, end - css);
    guchar digest[32];
    gsize len = sizeof digest;
    g_checksum_get_digest(checksum, digest, &len);
    g_autofree char *hash = g_base64_encode(digest, len);
    g_autofree char *policy = g_strdup_printf("style-src 'sha256-%s'\">", hash);
    g_assert_nonnull(g_strstr_len(html, css - html, policy));
}

static char *render(const IocNotebook *book, gboolean include_code)
{
    g_autoptr(GError) error = NULL;
    char *html = ioc_report_html(book, include_code, &error);
    g_assert_no_error(error);
    check_html(html);
    return html;
}

static char *render_html(const IocNotebook *book, const IocReportOptions *options)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = ioc_report_render(book, options, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(bytes);
    gsize length;
    const char *data = g_bytes_get_data(bytes, &length);
    g_assert_cmpuint(length, >, 0);
    g_assert_null(memchr(data, 0, length));
    char *html = g_strndup(data, length);
    check_html(html);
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

static void markdown_overflow(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    const char *records = "[{\"output_type\":\"display_data\",\"data\":{\"text/markdown\":"
                          "\"$x$\\n\\n| item | n |\\n|---|---|\\n| a|b | 27 |\"}}]";
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, records, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_nonnull(strstr(html, "| a|b | 27 |"));
    g_assert_null(strstr(html, "<table>"));
    g_assert_null(strstr(html, "<img"));
    g_assert_null(strstr(html, ".m1{"));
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
        "{\"output_type\":\"display_data\",\"data\":{\"\":0,\"a\\u0000b\":1,\"c\":2,\"d\":3,\"e\":4,\"f\":5}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='8193' height='1'/>\",\"text/plain\":\"wide SVG\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' "
        "width='16' height='16'/>\\u0000tail\",\"text/plain\":\"bad SVG NUL\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"PHN2Zz48L3N2Zz4=\",\"text/plain\":\"fake PNG\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":[\"iVBORw0KGgo=\",true],\"text/plain\":\"bad array\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgo=\\u0000\",\"text/plain\":\"bad NUL\"}},"
        /* Same bytes as raster()'s valid PNG, but nonzero Base64 padding bits. */
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgoAAAANSUhEUgAAACQAAAASCAIAAAC8Qet/"
        "AAAAIElEQVR42mP4z8BAN8QwatmoZaOWjVo2atmoZaOWkYYAkw6FlzoWT0EAAAAASUVORK5CYIJ=\",\"text/plain\":\"bad padding\"}},"
        /* A valid 8193 × 1 PNG must still fail the side limit. */
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgoAAAANSUhEUgAAIAEAAAABAQAAAACx8nbz"
        "AAAAEklEQVR4nGNgGAWjYBQwjFgAAAQCAAGBoWAYAAAAAElFTkSuQmCC\",\"text/plain\":\"too wide\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/jpeg\":\"!!!!\",\"text/plain\":\"invalid JPEG\"}}]";
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 0), NULL, json, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_null(strstr(html, "secret-"));
    g_assert_null(strstr(html, "<img"));
    g_assert_nonnull(strstr(html, "No static representation: image/svg+xml, text/html"));
    g_assert_nonnull(strstr(html, "[No static representation: ?, ?, c, d, e, …]"));
    g_assert_nonnull(strstr(html, "&lt;/p&gt;&lt;script&gt;"));
    g_assert_nonnull(strstr(html, "wide SVG"));
    g_assert_nonnull(strstr(html, "bad SVG NUL"));
    g_assert_nonnull(strstr(html, "fake PNG"));
    g_assert_nonnull(strstr(html, "bad array"));
    g_assert_nonnull(strstr(html, "bad NUL"));
    g_assert_nonnull(strstr(html, "bad padding"));
    g_assert_nonnull(strstr(html, "too wide"));
    g_assert_nonnull(strstr(html, "invalid JPEG"));
}

/* Parse saved records directly: an execution edit rejects duplicate routing keys. */
static char *render_records(const char *records)
{
    g_autofree char *json = g_strconcat("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"outputs\":[", records, "]}]}", NULL);
    g_autoptr(IocNotebook) book = parse(json);
    return render(book, FALSE);
}

#define RESOURCE(rows) "\"" IOC_TABLE_MIME "\":{\"schema\":{\"fields\":[{\"name\":\"x\",\"type\":\"any\"}]},\"data\":[" rows "]}"
#define SAMPLE RESOURCE("{\"x\":0.0}")
#define PRODUCER_HTML "\"text/html\":\"<table class=\\\"dataframe\\\"><caption>A matrix: 1 × 1 of type int</caption>" \
                      "<tbody><tr><td>producer-only</td></tr></tbody></table>\""

static void resource(void)
{
    g_autofree char *html = render_records(
        "{\"output_type\":\"execute_result\",\"data\":{\"" IOC_TABLE_MIME "\":{\"schema\":{\"fields\":["
        "{\"name\":\" <&> \",\"type\":\"number\",\"title\":\"<b>annotation-only</b>\"},{\"name\":\"x\",\"type\":\"any\"}]},\"data\":["
        "{\"x\":\"  α  </td><script> & \\\"'\\n\\t**literal**  \",\" <&> \":9007199254740993},"
        "{\"x\":null,\" <&> \":-0.1200E+2},{\"x\":\"\",\" <&> \":1},{\"x\":\"Null\",\" <&> \":2}]}}},"
        "{\"output_type\":\"display_data\",\"data\":{" PRODUCER_HTML "," RESOURCE("") "}}");
    g_assert_nonnull(strstr(html, "<caption class=\"notice\">4 rows supplied · Data may be partial or rounded</caption>"));
    g_assert_nonnull(strstr(html, ".resource th,.resource td{white-space:break-spaces}"));
    g_assert_nonnull(strstr(html, "<thead><tr><th scope=\"col\"> &lt;&amp;&gt; </th><th scope=\"col\">x</th></tr></thead>"));
    g_assert_nonnull(strstr(html, "<tbody><tr><td>9007199254740993</td>"
        "<td>  α  &lt;/td&gt;&lt;script&gt; &amp; &quot;&#39;\n\t**literal**  </td></tr>"
        "<tr><td>-0.1200E+2</td><td aria-label=\"Null value\"><em>Null</em></td></tr>"
        "<tr><td>1</td><td></td></tr><tr><td>2</td><td>Null</td></tr></tbody>"));
    g_assert_nonnull(strstr(html, "0 rows supplied"));
    g_assert_nonnull(strstr(html, "<tbody></tbody></table>"));
    g_assert_null(strstr(html, "producer-only"));
    g_assert_null(strstr(html, "annotation-only"));
    g_assert_null(strstr(html, "No static representation"));
}

static void resource_newlines(void)
{
    g_autofree char *html = render_records("{\"output_type\":\"display_data\",\"data\":{" RESOURCE(
        "{\"x\":\"a\\rb\"},{\"x\":\"a\\r\\nb\"},{\"x\":\"a\\nb\"},{\"x\":\"\\r<&\\r\"}") "}}");
    g_assert_nonnull(strstr(html, "<tr><td>a&#13;b</td></tr><tr><td>a&#13;\nb</td></tr>"
                                 "<tr><td>a\nb</td></tr><tr><td>&#13;&lt;&amp;&#13;</td></tr>"));
}

static void resource_selection(void)
{
    g_autofree char *html = render_records(
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"text/plain\":\"β  1.250000e-12\\n[65 rows x 1 columns]\","
        "\"text/html\":\"producer-only\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"text/csv\":\"x,y\\n1,2\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"text/markdown\":\"**chosen**\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"application/json\":\"json-only\"}}");
    g_assert_nonnull(strstr(html, "<samp>β  1.250000e-12\n[65 rows x 1 columns]</samp>"));
    g_assert_nonnull(strstr(html, "<samp>x,y\n1,2</samp>"));
    g_assert_nonnull(strstr(html, "<strong>chosen</strong>"));
    g_assert_nonnull(strstr(html, "<samp>&quot;json-only&quot;</samp>"));
    g_assert_null(strstr(html, "producer-only"));
    g_assert_null(strstr(html, "<table"));
}

static void resource_json_budget(void)
{
    /* The formatted JSON needs more room than the initial traversal estimate. */
    const int exact = strlen("{\n  \"x\": 1.25e-12\n}");
    const int remaining[] = {28, exact, exact - 1, 14, 8, 0, -1};
    for (guint i = 0; i < G_N_ELEMENTS(remaining); i++) {
        g_autofree char *prefix = g_strnfill(IOC_OUTPUT_REPORT_LIMIT - remaining[i], 'x');
        g_autofree char *records = g_strdup_printf(
            "{\"output_type\":\"stream\",\"text\":\"%s\"},"
            "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"application/json\":{\"x\":1.25e-12}}}", prefix);
        g_autofree char *html = render_records(records);
        g_assert_null(strstr(html, "<table"));
        g_assert_null(strstr(html, "No static representation"));
        g_assert_cmpint(strstr(html, "1.25e-12") != NULL, ==, remaining[i] >= exact);
        g_assert_cmpint(strstr(html, "application/json omitted") != NULL, ==, remaining[i] < exact);
        g_assert_cmpint(strstr(html, "output truncated") != NULL, ==, remaining[i] < exact);
    }
}

static void resource_rejected(void)
{
    g_autoptr(GString) rows = g_string_new("{\"x\":\"partial-row\"}");
    for (guint i = 0; i < IOC_TABLE_MAX_ROWS; i++)
        g_string_append(rows, ",{\"x\":1}");
    g_autofree char *records = g_strdup_printf(
        "{\"output_type\":\"display_data\",\"data\":{" RESOURCE("{\"x\":\"partial-row\"},{\"x\":[]}") "}},"
        "{\"output_type\":\"display_data\",\"data\":{" RESOURCE("%s") "}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE "," SAMPLE "}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE "},\"d\\u0061ta\":{}},"
        "{\"output_type\":\"execute_result\",\"output_type\":\"stream\",\"data\":{" SAMPLE "}},"
        "{\"output_type\":\"display_data\",\"data\":{" PRODUCER_HTML "}}",
        rows->str);
    g_autofree char *html = render_records(records);
    g_assert_null(strstr(html, "<table"));
    g_assert_null(strstr(html, "partial-row"));
    g_assert_null(strstr(html, "producer-only"));
    g_assert_nonnull(strstr(html, "No static representation: " IOC_TABLE_MIME));
    g_assert_nonnull(strstr(html, "No static representation: text/html"));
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
    g_autofree char *half = g_strnfill(IOC_OUTPUT_REPORT_LIMIT / 2, 'z');
    g_autofree char *json = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%sMID%sEND\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"never\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"text/plain\":\"1.250000e-12\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" RESOURCE("{\"x\":true}") "}}]", half, half);
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(book, 1), NULL, json, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_null(strstr(html, "<h1>"));
    g_assert_nonnull(strstr(html, "Markdown shown as text"));
    g_assert_nonnull(strstr(html, "&lt;script&gt;deep"));
    const char *body = strstr(html, "<body>");
    g_assert_nonnull(body);
    g_assert_nonnull(strstr(body, "zMIDz"));
    g_assert_nonnull(strstr(body, "output truncated"));
    g_assert_null(strstr(body, "END"));
    g_assert_nonnull(strstr(html, "No static representation: text/html"));
    g_assert_null(strstr(html, "1.250000e-12"));
    g_assert_null(strstr(html, "<td>0.0</td>"));
    g_assert_nonnull(strstr(html, "<td>true</td>"));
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
    if (!strstr(html, "alt=\"$x^2$\"") && !g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(html, "<code>$x^2$</code>"));
        g_assert_nonnull(strstr(html, "square"));
        g_test_message("Sandboxed math unavailable; checked readable TeX");
        return;
    }
    g_assert_nonnull(strstr(html, "alt=\"$x^2$\" src=\"data:image/png;base64,iVBOR"));
    g_assert_nonnull(strstr(html, "<img class=\"math display\""));
    g_assert_nonnull(strstr(html, "alt=\"$y^2$\" src=\"data:image/png;base64,iVBOR"));
}

static void math_baseline(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 0, "markdown");
    g_assert_true(ioc_cell_set_source(cell, "H $x^2$ H $x_{ij}$ H $\\frac{x}{y}$ H\n\n"
        "$$a+b$$ $\\badcommand{</style>}$", -1, NULL));
    g_autofree char *html = render(book, FALSE);
    g_assert_null(strstr(html, " style="));
    g_assert_nonnull(strstr(html, "<code>$\\badcommand{&lt;/style&gt;}$</code>"));
    if (!strstr(html, "<img") && !g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(html, "<code>$x_{ij}$</code>"));
        g_test_skip("Sandboxed math unavailable");
        return;
    }
    const char *css = strstr(html, "<style>");
    const char *end = strstr(css, "</style>");
    g_assert_null(g_strstr_len(css, end - css, "badcommand"));
    g_assert_nonnull(g_strstr_len(css, end - css, "vertical-align:calc(-1 * var(--d) * var(--unit))"));
    const char *samples[] = { "$x^2$", "$x_{ij}$", "$\\frac{x}{y}$" };
    IocReportMedia media;
    ioc_report_media_init(&media, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(samples); i++) {
        g_autoptr(GString) tex = g_string_new(samples[i]);
        IocFigure figure;
        g_assert_true(ioc_report_math(&media, tex, FALSE, 0, &figure));
        g_object_unref(figure.texture);
        g_autofree char *image = g_strdup_printf("<img class=\"math m%u\" width=\"%u\" alt=\"%s\"",
                                                 i + 1, (guint)figure.width, tex->str);
        g_assert_nonnull(strstr(end, image));
        g_autofree char *rule = g_strdup_printf(".m%u{--d:%u;--w:%u;--h:%u}", i + 1,
            (guint)(figure.height - figure.baseline), (guint)figure.width, (guint)figure.height);
        g_assert_nonnull(g_strstr_len(css, end - css, rule));
    }
    g_assert_nonnull(strstr(end, "<img class=\"math display\""));
    g_assert_null(g_strstr_len(css, end - css, ".m4{"));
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
    g_assert_nonnull(strstr(html, "<img class=\"plot\" width=\"36\" alt=\"A red &quot;plot&quot;\" src=\"data:image/png;base64,iVBOR"));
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

static IocNotebook *report_snapshot(void)
{
    g_autoptr(IocNotebook) live = parse("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"cell_type\":\"markdown\",\"metadata\":{},\"source\":\"# Opening notes\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"first_input\",\"execution_count\":17,"
        "\"outputs\":[{\"output_type\":\"stream\",\"text\":\"first_result\"}]},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"middle_input\","
        "\"outputs\":[{\"output_type\":\"stream\",\"text\":\"middle_result\"}]},"
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"raw notes\"},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"last_input\",\"outputs\":[]},"
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"silent_input\",\"outputs\":[]}]}");
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(live, 4), &(guint64){23},
        "[{\"output_type\":\"execute_result\",\"data\":{\"text/plain\":\"last_result\"}}]", NULL));
    return ioc_notebook_snapshot(live);
}

static void sparse_indices(void)
{
    g_autoptr(IocNotebook) book = report_snapshot();
    const guint indices[] = {1, 4};
    const IocReportOptions options = { .format = IOC_REPORT_HTML, .content = IOC_REPORT_ALL,
        .indices = indices, .count = G_N_ELEMENTS(indices), .title = "Δ </title><script>", .author = "A & <B>" };
    g_autofree char *html = render_html(book, &options);
    g_assert_nonnull(strstr(html, "Δ &lt;/title&gt;&lt;script&gt;"));
    g_assert_nonnull(strstr(html, "A &amp; &lt;B&gt;"));
    const char *ordered[] = { "Cell 2", "Execution 17", "first_input", "first_result",
                              "Cell 5", "Execution 23", "last_input", "last_result" };
    const char *p = html;
    for (guint i = 0; i < G_N_ELEMENTS(ordered); i++) {
        p = strstr(p, ordered[i]);
        g_assert_nonnull(p);
    }
    g_assert_null(strstr(html, "Opening notes"));
    g_assert_null(strstr(html, "middle_input"));
    g_assert_null(strstr(html, "middle_result"));
    g_assert_null(strstr(html, "raw notes"));
    g_assert_null(strstr(html, "silent_input"));
}

static void content_modes(void)
{
    g_autoptr(IocNotebook) book = report_snapshot();
    const IocReportContent modes[] = { IOC_REPORT_ALL, IOC_REPORT_NO_CODE, IOC_REPORT_RESULTS };
    for (guint i = 0; i < G_N_ELEMENTS(modes); i++) {
        const IocReportOptions options = { .format = IOC_REPORT_HTML, .content = modes[i] };
        g_autofree char *html = render_html(book, &options);
        g_assert_cmpint(strstr(html, "Opening notes") != NULL, ==, modes[i] != IOC_REPORT_RESULTS);
        g_assert_cmpint(strstr(html, "raw notes") != NULL, ==, modes[i] != IOC_REPORT_RESULTS);
        g_assert_cmpint(strstr(html, "first_input") != NULL, ==, modes[i] == IOC_REPORT_ALL);
        g_assert_cmpint(strstr(html, "silent_input") != NULL, ==, modes[i] == IOC_REPORT_ALL);
        g_assert_cmpint(strstr(html, "Cell 6") != NULL, ==, modes[i] == IOC_REPORT_ALL);
        g_assert_nonnull(strstr(html, "first_result"));
        g_assert_nonnull(strstr(html, "middle_result"));
        g_assert_nonnull(strstr(html, "last_result"));
    }
}

static void invalid_options(void)
{
    g_autoptr(IocNotebook) book = report_snapshot();
    const guint levels[] = { 1, 0, 0, 0, 0, 0 };
    const IocSlidePdf slides = { .levels = levels, .count = G_N_ELEMENTS(levels), .depth = 2 };
    g_assert_cmpuint(slides.count, ==, ioc_notebook_count(book));
    const IocReportOptions invalid[] = {
        { .format = IOC_REPORT_HTML, .count = 1 },
        { .format = IOC_REPORT_HTML, .indices = (const guint[]){0} },
        { .format = IOC_REPORT_HTML, .indices = (const guint[]){1, 1}, .count = 2 },
        { .format = IOC_REPORT_HTML, .indices = (const guint[]){4, 1}, .count = 2 },
        { .format = IOC_REPORT_HTML, .indices = (const guint[]){1, ioc_notebook_count(book)}, .count = 2 },
        { .format = IOC_REPORT_PDF, .indices = (const guint[]){G_MAXUINT}, .count = 1 },
        { .format = IOC_REPORT_HTML, .title = "bad\xff" },
        { .format = IOC_REPORT_HTML, .author = "bad\xff" },
        { .format = IOC_REPORT_PDF, .title = "bad\xff" },
        { .format = IOC_REPORT_PDF, .author = "bad\xff" },
        { .format = IOC_REPORT_PDF, .margin_mm = 9 },
        { .format = IOC_REPORT_PDF, .margin_mm = 36 },
        { .format = IOC_REPORT_PDF, .paper = (IocPaper)99 },
        { .format = IOC_REPORT_HTML, .content = (IocReportContent)99 },
        { .format = (IocReportFormat)99 },
        { .format = IOC_REPORT_HTML, .slides = &slides },
        { .format = IOC_REPORT_PDF, .slides = &slides, .indices = (const guint[]){1}, .count = 1 },
        { .format = IOC_REPORT_PDF, .slides = &(IocSlidePdf){ .levels = levels, .count = slides.count - 1, .depth = 2 } },
        { .format = IOC_REPORT_PDF, .slides = &(IocSlidePdf){ .levels = levels, .count = slides.count, .depth = 0 } },
        { .format = IOC_REPORT_PDF, .slides = &(IocSlidePdf){ .levels = levels, .count = slides.count, .depth = 7 } },
    };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_autoptr(GError) error = NULL;
        g_test_message("Invalid options case %u", i);
        g_assert_null(ioc_report_render(book, &invalid[i], NULL, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    }
}

static void check_pdf(GBytes *bytes)
{
    g_assert_nonnull(bytes);
    gsize length;
    const guint8 *data = g_bytes_get_data(bytes, &length);
    while (length && g_ascii_isspace(data[length - 1]))
        length--;
    g_assert_cmpuint(length, >, 10);
    g_assert_cmpmem(data, 5, "%PDF-", 5);
    g_assert_nonnull(memchr(data, 0, length));
    g_assert_cmpmem(data + length - 5, 5, "%%EOF", 5);
}

/* Cairo writes one MediaBox per page, inside compressed object streams since PDF 1.7. */
static void check_slide_pages(GBytes *bytes, guint expected)
{
    gsize length;
    const char *data = g_bytes_get_data(bytes, &length), *end = data + length;
    g_autoptr(GString) objects = g_string_new_len(data, length);
    for (const char *p = data; (p = memmem(p, end - p, "/Type /ObjStm", 13));) {
        p = memmem(p, end - p, "stream\n", 7);
        g_assert_nonnull(p);
        p += 7;
        g_autoptr(GZlibDecompressor) z = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB);
        GConverterResult result;
        do {
            char buf[4096];
            gsize consumed, written;
            g_autoptr(GError) error = NULL;
            result = g_converter_convert(G_CONVERTER(z), p, end - p, buf, sizeof buf, G_CONVERTER_INPUT_AT_END,
                                         &consumed, &written, &error);
            g_assert_no_error(error);
            g_string_append_len(objects, buf, written);
            p += consumed;
        } while (result != G_CONVERTER_FINISHED);
    }
    guint pages = 0;
    end = objects->str + objects->len;
    for (const char *p = objects->str; (p = memmem(p, end - p, "/MediaBox", 9)); p += 9) {
        double w, h;
        g_assert_cmpint(sscanf(p, "/MediaBox [ 0 0 %lf %lf", &w, &h), ==, 2);
        g_assert_cmpfloat(h, >, 0);
        g_assert_cmpfloat_with_epsilon(w / h, 16.0 / 9, 0.0001);
        pages++;
    }
    g_assert_cmpuint(pages, ==, expected);
}

static void check_slides(const IocNotebook *book, const IocSlidePdf *slides, guint pages, const char *expected)
{
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = slides };
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = ioc_report_render(book, &options, NULL, &error);
    g_assert_no_error(error);
    check_pdf(bytes);
    check_slide_pages(bytes, pages);

    /* Optional Poppler check: ignore line wrapping, retain every page break. */
    g_autofree char *tool = g_find_program_in_path("pdftotext");
    if (!expected || !tool)
        return;
    g_autoptr(GSubprocess) proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE,
                                                  &error, tool, "-raw", "-", "-", NULL);
    g_assert_no_error(error);
    g_autoptr(GBytes) output = NULL;
    g_subprocess_communicate(proc, bytes, NULL, &output, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(g_subprocess_get_successful(proc));
    g_autoptr(GString) text = g_string_new(NULL);
    gsize length;
    const char *data = g_bytes_get_data(output, &length);
    for (gsize i = 0; i < length; i++)
        if (data[i] == '\f' || !g_ascii_isspace(data[i]))
            g_string_append_c(text, data[i] == '\f' ? '|' : data[i]);
    g_assert_cmpstr(text->str, ==, expected);
}

static void slide_demo(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_open("docs/slides.ipynb", NULL);
    g_assert_nonnull(book);
    const guint levels[17] = { [0] = 1, [3] = 2, [8] = 2, [10] = 2, [14] = 2 };
    IocSlidePdf slides = { .levels = levels, .count = G_N_ELEMENTS(levels), .depth = 2 };
    guint64 revision = ioc_notebook_revision(book);
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    check_slides(book, &slides, 10, NULL);
    slides.handout = TRUE;
    check_slides(book, &slides, 5, NULL);

    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_autoptr(GError) error = NULL;
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = &slides };
    g_assert_null(ioc_report_render(book, &options, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_assert_cmpstr(before, ==, after);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_false(ioc_notebook_is_dirty(book));
}

#define SLIDE_BOOK(cells) "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":[" cells "]}"
#define SLIDE(role, text) "{\"cell_type\":\"markdown\",\"metadata\":{\"slideshow\":{\"slide_type\":\"" role "\"}},\"source\":\"" text "\"}"

static void slide_steps(void)
{
    g_autoptr(IocNotebook) book = parse(SLIDE_BOOK(SLIDE("fragment", "") "," SLIDE("fragment", "# Prompt") ","
        SLIDE("fragment", "") "," SLIDE("fragment", "## Answer") "," SLIDE("subslide", "")));
    const guint levels[] = { 0, 1, 0, 2, 0 };
    IocSlidePdf slides = { .levels = levels, .count = G_N_ELEMENTS(levels), .depth = 1 };
    check_slides(book, &slides, 5, "|Prompt|Prompt|PromptAnswer||");
    slides.handout = TRUE;
    check_slides(book, &slides, 2, "PromptAnswer||");
    slides.handout = FALSE;
    slides.headings = TRUE;
    check_slides(book, &slides, 1, "PromptAnswer|");
    slides.depth = 6;
    check_slides(book, &slides, 2, "Prompt|Answer|");
}

static void slide_visibility(void)
{
    g_autoptr(GString) tall = g_string_new(NULL);
    for (guint i = 0; i < 100; i++)
        g_string_append(tall, "line\\n\\n");
    const guint levels[7] = { 0 };
    IocSlidePdf slides = { .levels = levels, .count = G_N_ELEMENTS(levels), .depth = 2 };
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = &slides };
    /* Unhide one oversized half at a time, keeping its public counterpart. */
    for (guint exposed = 0; exposed < 3; exposed++) {
        g_autofree char *json = g_strdup_printf(SLIDE_BOOK(SLIDE("slide", "Intro") "," SLIDE("notes", "%s") ","
            SLIDE("skip", "%s") "," "{\"cell_type\":\"raw\",\"metadata\":{\"raw_mimetype\":\"text/html\"},\"source\":\"%s\"},"
            "{\"cell_type\":\"code\",\"metadata\":{\"slideshow\":{\"slide_type\":\"subslide\"},\"jupyter\":{\"source_hidden\":%s}},"
            "\"source\":\"%s\",\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"Result\"}]},"
            "{\"cell_type\":\"code\",\"metadata\":{\"slideshow\":{\"slide_type\":\"fragment\"},\"jupyter\":{\"outputs_hidden\":%s}},"
            "\"source\":\"Code\",\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"%s\"}]},"
            "{\"cell_type\":\"raw\",\"metadata\":{\"format\":\"text/latex\"},\"source\":\"%s\"}"),
            tall->str, tall->str, tall->str, exposed == 1 ? "false" : "true", tall->str,
            exposed == 2 ? "false" : "true", tall->str, tall->str);
        g_autoptr(IocNotebook) book = parse(json);
        if (!exposed) {
            check_slides(book, &slides, 3, "Intro|Result|ResultCode|");
            continue;
        }
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_report_render(book, &options, NULL, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
        g_autofree char *message = g_ascii_strdown(error->message, -1);
        g_assert_nonnull(strstr(message, "slide 2"));
        g_assert_nonnull(strstr(message, exposed == 1 ? "cell 5" : "cell 6"));
        if (exposed == 1) {
            slides.code = IOC_DECK_RESULTS_ONLY;
            check_slides(book, &slides, 3, "Intro|Result|Result|");
            slides.code = IOC_DECK_DEFAULT;
        }
    }
}

static void slide_tables(void)
{
    g_autoptr(IocNotebook) book = parse(SLIDE_BOOK("{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"hide()\",\"outputs\":["
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"plain\",\"text/csv\":\"a,b\\n1,2\"}},"
        "{\"output_type\":\"display_data\",\"data\":{" SAMPLE ",\"text/plain\":\"plain\"}}]}"));
    const IocSlidePdf slides = { .levels = (const guint[]){0}, .count = 1, .depth = 2 };
    /* CSV has no declared header: its first record is data. */
    check_slides(book, &slides, 1, "Column1Column2ab121rowsupplied·Datamaybepartialorroundedx0.0|");
}

static void slide_fallback(void)
{
    g_autoptr(IocNotebook) book = parse(SLIDE_BOOK("{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"outputs\":["
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"Saved text\",\"application/vnd.plotly.v1+json\":"
        "{\"data\":[{\"type\":\"surface\",\"z\":[[0,1],[1,0]]}]}}}]}"));
    const IocSlidePdf slides = { .levels = (const guint[]){0}, .count = 1, .depth = 2 };
    check_slides(book, &slides, 1, "Plotly:figureunavailableforthisslide.Savedtext|");
}

static void slide_limits(void)
{
    g_autoptr(GString) json = g_string_new("{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":[" SLIDE("slide", "Start"));
    for (guint i = 0; i < IOC_PDF_MAX_PAGES; i++)
        g_string_append(json, "," SLIDE("fragment", ""));
    g_string_append(json, "]}");
    g_autoptr(IocNotebook) book = parse(json->str);
    g_autofree guint *levels = g_new0(guint, ioc_notebook_count(book));
    IocSlidePdf slides = { .levels = levels, .count = ioc_notebook_count(book), .depth = 2 };
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = &slides };
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_report_render(book, &options, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    slides.handout = TRUE;
    check_slides(book, &slides, 1, "Start|");
}

static void slide_errors(void)
{
    const IocSlidePdf slides = { .levels = (const guint[]){0}, .count = 1, .depth = 2, .headings = TRUE };
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = &slides };
    g_autoptr(IocNotebook) invalid = parse(SLIDE_BOOK(SLIDE("future", "Text")));
    g_autoptr(IocNotebook) notes = parse(SLIDE_BOOK(SLIDE("notes", "Private")));
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_report_render(invalid, &options, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    g_assert_null(ioc_report_render(notes, &options, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}

static void pdf_binary(void)
{
    g_autoptr(IocNotebook) book = report_snapshot();
    const guint indices[] = {0, 4};
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .content = IOC_REPORT_NO_CODE,
        .indices = indices, .count = G_N_ELEMENTS(indices), .title = "Selected results", .author = "A. Writer",
        .paper = IOC_PAPER_LETTER, .landscape = TRUE, .margin_mm = 35 };
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = ioc_report_render(book, &options, NULL, &error);
    g_assert_no_error(error);
    g_clear_pointer(&book, ioc_notebook_free);
    check_pdf(bytes);
}

static void pdf_heading(void)
{
    const IocReportOptions options = { .format = IOC_REPORT_PDF };
    g_autoptr(IocPdf) pdf = ioc_pdf_new(&options, "Observations", NULL);
    /* A short heading fits by itself, but not with the next indivisible item. */
    pdf->y = pdf->bottom - 120;
    {
        g_autoptr(GString) heading = g_string_new("## **A &amp; B** &#60; &#x3b2; &bogus; &#9; &#xD800; `&amp;`");
        ioc_pdf_markdown(pdf, heading, NULL);
    }
    g_assert_cmpstr(pdf->heading, ==, "A & B < β &bogus; &#9; &#xD800; &amp;");
    g_assert_true(ioc_pdf_fit(pdf, 200));
    g_assert_cmpuint(pdf->page, ==, 2);
    g_assert_cmpfloat(pdf->y, >, pdf->top);
    g_assert_cmpfloat(pdf->bottom - pdf->y, >=, 200);
    g_assert_cmpint(pdf->outlines[1], >, 0);
    ioc_pdf_text(pdf, "Appendix", IOC_PDF_HEADING, 1, 0, NULL);
    ioc_pdf_text(pdf, "End", IOC_PDF_HEADING, 2, 0, NULL);
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = ioc_pdf_finish(pdf, &error);
    g_assert_no_error(error);
    check_pdf(bytes);
    g_assert_cmpint(pdf->outlines[0], >, 0);
    g_assert_cmpint(pdf->outlines[1], >, pdf->outlines[0]);
}

static void illustrated_report(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_open("docs/report.ipynb", NULL);
    g_assert_nonnull(book);
    g_autofree char *html = render(book, FALSE);
    g_assert_nonnull(strstr(html, "<h2>Distance between flashes</h2>"));
    g_assert_null(strstr(html, "def fall_cm"));
    g_assert_nonnull(strstr(html, "<td>500</td><td>122.5</td><td>44.1</td>"));
    if (g_getenv("IOC_REPORT_REQUIRE_MEDIA")) {
        g_assert_nonnull(strstr(html, "<img class=\"plot\""));
        g_assert_nonnull(strstr(html, "<img class=\"math display\""));
    }
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .content = IOC_REPORT_NO_CODE };
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = ioc_report_render(book, &options, NULL, &error);
    g_assert_no_error(error);
    check_pdf(bytes);
    g_assert_false(ioc_notebook_is_dirty(book));
}

static void pdf_bounds(void)
{
    /* One uninterrupted run of zero-width spaces must not hang the reflow loop. */
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_autoptr(GString) content = g_string_new(NULL);
    for (guint i = 0; i < 4096; i++)
        g_string_append(content, "\u200b");
    g_assert_true(ioc_cell_set_source(ioc_notebook_cell(book, 0), content->str, -1, NULL));
    g_autofree char *dir = g_dir_make_tmp("iocaste-bounds-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autoptr(GFile) dest = g_file_new_build_filename(dir, "failed.pdf", NULL);
    const IocReportOptions options = { .format = IOC_REPORT_PDF };
    g_autoptr(GError) error = NULL;
    g_assert_cmpint(ioc_report_publish(book, dest, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_assert_false(g_file_query_exists(dest, NULL));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void cancelled(void)
{
    g_autoptr(IocNotebook) book = report_snapshot();
    g_autofree char *dir = g_dir_make_tmp("iocaste-cancel-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    const IocReportFormat formats[] = { IOC_REPORT_PDF, IOC_REPORT_HTML };
    for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
        const IocReportOptions options = { .format = formats[i] };
        const char *name = formats[i] == IOC_REPORT_PDF ? "cancel.pdf" : "cancel.html";
        g_autoptr(GFile) file = g_file_new_build_filename(dir, name, NULL);
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_report_render(book, &options, cancel, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        g_clear_error(&error);
        g_assert_cmpint(ioc_report_publish(book, file, &options, cancel, &error), ==, IOC_WRITE_FAILED);
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        g_assert_false(g_file_query_exists(file, NULL));
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void publish(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-publish-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autoptr(GFile) pdf = g_file_new_build_filename(dir, "report.PDF", NULL);
    g_autoptr(GFile) html = g_file_new_build_filename(dir, "report.html", NULL);
    g_autoptr(IocNotebook) book = report_snapshot();
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    g_assert_nonnull(before);
    g_autofree char *baseline = ioc_notebook_baseline_digest(book);
    guint64 revision = ioc_notebook_revision(book);
    const guint indices[] = {1, 4};
    const IocReportFormat formats[] = { IOC_REPORT_PDF, IOC_REPORT_HTML };
    for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
        IocReportOptions options = { .format = formats[i], .content = IOC_REPORT_RESULTS,
            .indices = indices, .count = G_N_ELEMENTS(indices), .title = "Original report" };
        GFile *file = formats[i] == IOC_REPORT_PDF ? pdf : html;
        GFile *wrong = formats[i] == IOC_REPORT_PDF ? html : pdf;
        g_autoptr(GError) error = NULL;
        g_assert_cmpint(ioc_report_publish(book, wrong, &options, NULL, &error), ==, IOC_WRITE_FAILED);
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_assert_false(g_file_query_exists(wrong, NULL));
        g_clear_error(&error);
        IocReportOptions invalid = options;
        invalid.indices = (const guint[]){1, ioc_notebook_count(book)};
        g_assert_cmpint(ioc_report_publish(book, file, &invalid, NULL, &error), ==, IOC_WRITE_FAILED);
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_assert_false(g_file_query_exists(file, NULL));
        g_clear_error(&error);
        g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_PUBLISHED);
        g_assert_no_error(error);
        g_autoptr(GBytes) saved = g_file_load_bytes(file, NULL, NULL, &error);
        g_assert_no_error(error);
        g_assert_nonnull(saved);
        if (formats[i] == IOC_REPORT_PDF) {
            check_pdf(saved);
        } else {
            g_autofree char *expected = render_html(book, &options);
            g_assert_nonnull(strstr(expected, "first_result"));
            g_assert_nonnull(strstr(expected, "last_result"));
            g_assert_null(strstr(expected, "middle_result"));
            g_assert_null(strstr(expected, "first_input"));
            g_assert_cmpmem(g_bytes_get_data(saved, NULL), g_bytes_get_size(saved), expected, strlen(expected));
        }
        options.title = "Replacement";
        /* Even an exact identity cannot authorize HTML replacement. */
        struct stat existing;
        if (formats[i] == IOC_REPORT_HTML) {
            g_assert_cmpint(lstat(g_file_peek_path(file), &existing), ==, 0);
            options.confirmed_pdf = &existing;
        }
        g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
        g_clear_error(&error);
        g_autoptr(GBytes) unchanged = g_file_load_bytes(file, NULL, NULL, &error);
        g_assert_no_error(error);
        g_assert_true(g_bytes_equal(saved, unchanged));
        g_assert_true(g_file_delete(file, NULL, NULL));
    }
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_autofree char *digest = ioc_notebook_baseline_digest(book);
    g_assert_cmpstr(after, ==, before);
    g_assert_cmpstr(digest, ==, baseline);
    g_assert_cmpuint(ioc_notebook_revision(book), ==, revision);
    g_assert_null(ioc_notebook_path(book));
    g_assert_true(ioc_notebook_is_dirty(book));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_replacement(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-pdf-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "report.PDF", NULL);
    g_autofree char *other = g_build_filename(dir, "other.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(IocNotebook) book = report_snapshot();
    g_autoptr(GError) error = NULL;
    IocReportOptions options = { .format = IOC_REPORT_PDF };
    struct stat original, replaced;
    g_assert_false(ioc_report_pdf_candidate(book, file, &original, &error));
    g_assert_no_error(error);
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_PUBLISHED);
    g_assert_no_error(error);
    g_autoptr(GBytes) first = g_file_load_bytes(file, NULL, NULL, NULL);
    check_pdf(first);
    g_assert_true(ioc_report_pdf_candidate(book, file, &original, &error));
    g_assert_no_error(error);
    options.confirmed_pdf = &original;
    options.title = "Revised edition";
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_PUBLISHED);
    g_assert_no_error(error);
    g_autoptr(GBytes) second = g_file_load_bytes(file, NULL, NULL, NULL);
    check_pdf(second);
    g_assert_false(g_bytes_equal(first, second));
    g_assert_cmpint(lstat(path, &replaced), ==, 0);
    g_assert_cmpuint(original.st_ino, !=, replaced.st_ino);
    g_assert_cmpuint(original.st_mode, ==, replaced.st_mode);
    /* Reusing the old approval must not refresh it from the path. */
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    options.confirmed_pdf = &replaced;
    g_assert_cmpint(ioc_write_bytes(path, first, &original, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_cmpint(ioc_report_publish(book, file, &options, cancel, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);
    options.margin_mm = 1;
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    options.margin_mm = 20;
    g_assert_cmpint(g_rename(path, other), ==, 0);
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_assert_false(g_file_query_exists(file, NULL));
    g_assert_cmpint(symlink(other, path), ==, 0);
    g_assert_false(ioc_report_pdf_candidate(book, file, &original, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    g_assert_true(g_file_test(path, G_FILE_TEST_IS_SYMLINK));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rename(other, path), ==, 0);
    g_assert_cmpint(g_chmod(path, 0400), ==, 0);
    g_assert_false(ioc_report_pdf_candidate(book, file, &original, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    g_autoptr(GBytes) unchanged = g_file_load_bytes(file, NULL, NULL, NULL);
    g_assert_true(g_bytes_equal(unchanged, second));
    g_assert_cmpint(g_remove(path), ==, 0);
    /* The loader accepts a notebook even if its name ends in .pdf. */
    g_autofree char *json = ioc_notebook_serialize(book, NULL);
    g_assert_true(g_file_set_contents(path, json, -1, NULL));
    g_autoptr(IocNotebook) source = ioc_notebook_open(path, NULL);
    g_assert_nonnull(source);
    g_assert_false(ioc_report_pdf_candidate(source, file, &original, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_cmpint(lstat(path, &replaced), ==, 0);
    g_assert_cmpint(ioc_report_publish(source, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_source(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-source-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "notebook.pdf", NULL);
    g_autofree char *alias = g_build_filename(dir, "open.ipynb", NULL);
    g_autoptr(GFile) original = g_file_new_for_path(path);
    g_autoptr(GFile) report = g_file_new_build_filename(dir, "report.pdf", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    g_assert_true(ioc_notebook_save_as(book, path, NULL));
    g_autoptr(GBytes) before = g_file_load_bytes(original, NULL, NULL, NULL);
    g_assert_cmpint(symlink(path, alias), ==, 0);
    g_autoptr(IocNotebook) opened = ioc_notebook_open(alias, NULL);
    g_assert_nonnull(opened);
    g_autoptr(IocNotebook) copy = ioc_notebook_snapshot(opened);
    g_assert_cmpstr(ioc_notebook_path(copy), ==, alias);
    g_autoptr(GError) error = NULL;
    struct stat candidate;
    g_assert_false(ioc_report_pdf_candidate(copy, original, &candidate, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);

    /* Removing the name we opened does not remove the underlying notebook. */
    g_assert_cmpint(g_unlink(alias), ==, 0);
    gboolean offered = ioc_report_pdf_candidate(copy, original, &candidate, &error);
    g_autoptr(GError) publish_error = NULL;
    struct stat selected;
    g_assert_cmpint(lstat(path, &selected), ==, 0);
    IocReportOptions options = { .format = IOC_REPORT_PDF, .confirmed_pdf = &selected };
    IocWriteResult result = ioc_report_publish(copy, original, &options, NULL, &publish_error);
    g_autoptr(GBytes) after = g_file_load_bytes(original, NULL, NULL, NULL);
    g_test_message("Missing source alias: offered=%d, published=%d, original preserved=%d (%zu -> %zu bytes)",
                   offered, result == IOC_WRITE_PUBLISHED, g_bytes_equal(before, after),
                   g_bytes_get_size(before), g_bytes_get_size(after));
    g_assert_true(g_bytes_equal(before, after));
    g_assert_false(offered);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_clear_error(&error);
    g_assert_cmpint(result, ==, IOC_WRITE_FAILED);
    g_assert_error(publish_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);

    options.confirmed_pdf = NULL;
    g_assert_false(ioc_report_pdf_candidate(copy, report, &candidate, &error));
    g_assert_no_error(error);
    g_assert_cmpint(ioc_report_publish(copy, report, &options, NULL, &error), ==, IOC_WRITE_PUBLISHED);
    g_assert_no_error(error);
    g_autoptr(GBytes) pdf = g_file_load_bytes(report, NULL, NULL, NULL);
    check_pdf(pdf);
    /* Approval for a distinct file does not outlive loss of the source. */
    g_assert_cmpint(symlink(path, alias), ==, 0);
    g_assert_true(ioc_report_pdf_candidate(copy, report, &candidate, &error));
    g_assert_no_error(error);
    options.confirmed_pdf = &candidate;
    g_assert_cmpint(g_unlink(alias), ==, 0);
    g_assert_cmpint(ioc_report_publish(copy, report, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_clear_error(&error);
    g_assert_cmpint(g_mkdir(alias, 0700), ==, 0);
    g_assert_false(ioc_report_pdf_candidate(copy, report, &selected, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE);
    g_clear_error(&error);
    g_assert_cmpint(g_rmdir(alias), ==, 0);
    g_assert_cmpint(symlink(g_file_peek_path(report), alias), ==, 0);
    g_assert_cmpint(ioc_report_publish(copy, report, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_autoptr(GBytes) kept = g_file_load_bytes(report, NULL, NULL, NULL);
    g_assert_true(g_bytes_equal(pdf, kept));
    /* The alias now points elsewhere, but the file we read is still the notebook. */
    g_assert_false(ioc_report_pdf_candidate(copy, original, &selected, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_cmpint(lstat(path, &selected), ==, 0);
    options.confirmed_pdf = &selected;
    g_assert_cmpint(ioc_report_publish(copy, original, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    options.confirmed_pdf = &candidate;
    g_assert_cmpint(g_unlink(alias), ==, 0);
    g_assert_cmpint(symlink(path, alias), ==, 0);
    g_assert_true(ioc_report_pdf_candidate(copy, report, &candidate, &error));
    g_assert_no_error(error);
    options.title = "New edition";
    g_assert_cmpint(ioc_report_publish(copy, report, &options, NULL, &error), ==, IOC_WRITE_PUBLISHED);
    g_assert_no_error(error);
    g_autoptr(GBytes) revised = g_file_load_bytes(report, NULL, NULL, NULL);
    check_pdf(revised);
    g_assert_false(g_bytes_equal(pdf, revised));
    g_assert_true(g_file_delete(report, NULL, NULL));
    g_assert_cmpint(g_unlink(alias), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_rebased_source(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-rebase-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "book.ipynb", NULL);
    g_autoptr(GFile) moved = g_file_new_build_filename(dir, "old.pdf", NULL);
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    for (guint step = 0; step < 2; step++) {
        g_autoptr(IocNotebook) snapshot = ioc_notebook_snapshot(book);
        g_assert_true(step ? ioc_notebook_save(snapshot, NULL) : ioc_notebook_save_as(snapshot, path, NULL));
        g_assert_true(ioc_notebook_rebase(book, snapshot));
        g_assert_cmpint(g_rename(path, g_file_peek_path(moved)), ==, 0);
        g_assert_true(g_file_set_contents(path, "different", -1, NULL));
        g_autoptr(IocNotebook) export = ioc_notebook_snapshot(book);
        g_autoptr(GError) error = NULL;
        struct stat candidate;
        g_assert_false(ioc_report_pdf_candidate(export, moved, &candidate, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
        g_assert_cmpint(g_rename(g_file_peek_path(moved), path), ==, 0);
        g_assert_nonnull(ioc_notebook_insert(book, 0, "code"));
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_race(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-race-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "report.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(IocNotebook) book = report_snapshot();
    g_autoptr(GError) error = NULL;
    IocReportOptions options = { .format = IOC_REPORT_PDF };
    struct stat candidate, edited;
    g_assert_false(ioc_report_pdf_candidate(book, file, &candidate, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents_full(path, "New arrival", -1, G_FILE_SET_CONTENTS_NONE, 0600, NULL));
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    g_assert_true(ioc_report_pdf_candidate(book, file, &candidate, &error));
    g_assert_no_error(error);
    g_assert_cmpint(candidate.st_size, ==, strlen("New arrival"));
    options.confirmed_pdf = &candidate;
    g_assert_true(g_file_set_contents_full(path, "Edited in place", -1, G_FILE_SET_CONTENTS_NONE, 0600, NULL));
    g_assert_cmpint(lstat(path, &edited), ==, 0);
    g_assert_cmpuint(candidate.st_ino, ==, edited.st_ino);
    g_assert_cmpint(ioc_report_publish(book, file, &options, NULL, &error), ==, IOC_WRITE_FAILED);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_autofree char *bytes = NULL;
    g_assert_true(g_file_get_contents(path, &bytes, NULL, NULL));
    g_assert_cmpstr(bytes, ==, "Edited in place");
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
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
    g_test_add_func("/report/markdown-overflow", markdown_overflow);
    g_test_add_func("/report/outputs", outputs);
    g_test_add_func("/report/unsupported", unsupported);
    g_test_add_func("/report/resource", resource);
    g_test_add_func("/report/resource-newlines", resource_newlines);
    g_test_add_func("/report/resource-selection", resource_selection);
    g_test_add_func("/report/resource-json-budget", resource_json_budget);
    g_test_add_func("/report/resource-rejected", resource_rejected);
    g_test_add_func("/report/limits", limits);
    g_test_add_func("/report/math", math);
    g_test_add_func("/report/math-baseline", math_baseline);
    g_test_add_func("/report/raster", raster);
    g_test_add_func("/report/svg", svg);
    g_test_add_func("/report/sparse-indices", sparse_indices);
    g_test_add_func("/report/content-modes", content_modes);
    g_test_add_func("/report/invalid-options", invalid_options);
    g_test_add_func("/report/slides/demo", slide_demo);
    g_test_add_func("/report/slides/steps", slide_steps);
    g_test_add_func("/report/slides/visibility", slide_visibility);
    g_test_add_func("/report/slides/errors", slide_errors);
    g_test_add_func("/report/slides/tables", slide_tables);
    g_test_add_func("/report/slides/limits", slide_limits);
    g_test_add_func("/report/slides/fallback", slide_fallback);
    g_test_add_func("/report/pdf-binary", pdf_binary);
    g_test_add_func("/report/pdf-heading", pdf_heading);
    g_test_add_func("/report/illustrated", illustrated_report);
    g_test_add_func("/report/pdf-bounds", pdf_bounds);
    g_test_add_func("/report/cancelled", cancelled);
    g_test_add_func("/report/publish", publish);
    g_test_add_func("/report/pdf-replacement", pdf_replacement);
    g_test_add_func("/report/pdf-race", pdf_race);
    g_test_add_func("/report/pdf-source", pdf_source);
    g_test_add_func("/report/pdf-rebased-source", pdf_rebased_source);
    g_test_add_func("/report/publication", publication);
    return g_test_run();
}
