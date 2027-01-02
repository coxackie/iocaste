#include "presentation.h"
#include "image.h"
#include "results.h"
#include "slide-settings.h"
#include "broadway.h"
#include "gui-wait.h"

#include <dlfcn.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#define WAIT(condition) GUI_WAIT(condition, 8, #condition)

static GtkApplication *app;

static IocWindow *open_book(const char *outputs)
{
    g_autofree char *json = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{},\"cells\":["
        "{\"id\":\"a\",\"cell_type\":\"code\",\"metadata\":{\"editable\":false},\"source\":\"x\",\"execution_count\":3,\"outputs\":%s},"
        "{\"id\":\"b\",\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"execution_count\":null,\"outputs\":[]}]}", outputs);
    IocNotebook *book = ioc_notebook_parse(json, strlen(json), NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    return w;
}

static GtkWidget *box(IocWindow *w)
{
    return g_object_get_data(g_ptr_array_index(w->rows, 0), "output");
}

static AdwDialog *dialog(IocWindow *w)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static GtkWidget *find(GtkWidget *widget, GType type, const char *label)
{
    if (G_TYPE_CHECK_INSTANCE_TYPE(widget, type) && (!label ||
        (GTK_IS_LABEL(widget) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), label)) ||
        (ADW_IS_PREFERENCES_ROW(widget) && !g_strcmp0(adw_preferences_row_get_title(ADW_PREFERENCES_ROW(widget)), label)) ||
        (GTK_IS_MENU_BUTTON(widget) && !g_strcmp0(gtk_widget_get_tooltip_text(widget), label)) ||
        (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label))))
        return widget;
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *match = find(child, type, label);
        if (match)
            return match;
    }
    return NULL;
}

static GtkWidget *control(IocWindow *w, GType type, const char *label)
{
    GtkWidget *match = find(GTK_WIDGET(dialog(w)), type, label);
    g_assert_nonnull(match);
    return match;
}

static GtkWidget *button(IocWindow *w, const char *name)
{
    return control(w, GTK_TYPE_BUTTON, name);
}

static void click(IocWindow *w, const char *name)
{
    GtkWidget *b = button(w, name);
    g_assert_true(gtk_widget_is_visible(b));
    g_assert_true(gtk_widget_is_sensitive(b));
    g_signal_emit_by_name(b, "clicked");
}

static gboolean enabled(IocWindow *w)
{
    return g_action_group_get_action_enabled(G_ACTION_GROUP(w), "output-options");
}

static void choose_output(IocWindow *w, guint number)
{
    GtkWidget *spin = control(w, GTK_TYPE_SPIN_BUTTON, NULL);
    if (number > 1)
        g_assert_true(gtk_widget_is_visible(spin));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), number);
}

static GtkDropDown *options(IocWindow *w, guint number)
{
    g_assert_true(enabled(w));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.output-options", NULL));
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_false(enabled(w));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Output Options");
    choose_output(w, number);
    return GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
}

static void select_format(GtkDropDown *drop, const char *format)
{
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(drop)));
    GtkStringList *names = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
    for (guint i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(names)); i++) {
        if (g_str_equal(gtk_string_list_get_string(names, i), format)) {
            gtk_drop_down_set_selected(drop, i);
            return;
        }
    }
    g_error("Missing format: %s", format);
}

static void check_text(IocWindow *w, const char *expected)
{
    GtkTextView *view = GTK_TEXT_VIEW(control(w, GTK_TYPE_TEXT_VIEW, NULL));
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(view)));
    g_assert_false(gtk_text_view_get_editable(view));
    g_assert_false(gtk_text_view_get_accepts_tab(view));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *actual = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    g_assert_cmpuint(strlen(actual), ==, strlen(expected));
    g_assert_cmpstr(actual, ==, expected);
}

static void check_clipboard(IocWindow *w, const char *expected)
{
    GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(w));
    g_auto(GValue) copy = G_VALUE_INIT;
    g_value_init(&copy, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(gdk_clipboard_get_content(clipboard), &copy, NULL));
    g_assert_cmpstr(g_value_get_string(&copy), ==, expected);
}

static void find_error(IocWindow *w, const char *summary)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.find", NULL));
    GtkWidget *outputs = find(GTK_WIDGET(w), GTK_TYPE_TOGGLE_BUTTON, "Outputs");
    g_assert_nonnull(outputs);
    GtkWidget *bar = gtk_widget_get_parent(gtk_widget_get_parent(outputs));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(outputs), TRUE);
    gtk_editable_set_text(GTK_EDITABLE(find(bar, GTK_TYPE_ENTRY, NULL)), summary);
    WAIT(find(bar, GTK_TYPE_LABEL, "1 match"));
}

static void saved_error(void)
{
    IocNotebook *book = ioc_notebook_open("tests/fixtures/mixed.ipynb", NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    GtkWidget *card = g_ptr_array_index(w->rows, 1);
    IocCell *cell = ioc_notebook_cell(book, 1);
    g_autofree char *before = ioc_cell_outputs_json(cell);
    GtkWidget *output = g_object_get_data(G_OBJECT(card), "output");
    g_assert_nonnull(find(output, GTK_TYPE_LABEL, "line 1\nline 2"));
    g_assert_nonnull(find(output, GTK_TYPE_LABEL, "ValueError: invalid"));
    GtkWidget *link = find(output, GTK_TYPE_BUTTON, "View Error");
    g_assert_nonnull(link);
    g_assert_true(gtk_widget_is_visible(link));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "go-failed"));
    ioc_editor_focus(w, 3);
    g_signal_emit_by_name(link, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Output Options");
    g_assert_cmpuint(w->selected, ==, 1);
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(control(w, GTK_TYPE_SPIN_BUTTON, NULL))), ==, 5);
    check_text(w, "line 1\nline 2\nValueError: invalid");
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.go-back", NULL));
    WAIT(w->selected == 3);
    find_error(w, "ValueError: invalid");
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.find-next", NULL));
    WAIT(w->selected == 1);
    g_autofree char *after = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(after, ==, before);
    g_assert_cmpstr(gtk_label_get_text(g_object_get_data(G_OBJECT(card), "input-rail")), ==, "[27]");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(g_object_get_data(G_OBJECT(card), "output-rail")), ==, "5 outputs");
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void committed_error(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"Error: ordinary text\"}]");
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    g_assert_null(find(box(w), GTK_TYPE_BUTTON, "View Error"));
    g_autoptr(IocOutput) out = ioc_output_new();
    g_autofree char *line = g_strnfill(40000, 'a');
    g_autofree char *stream = g_strdup_printf("{\"text\":\"%s\"}", line);
    g_assert_true(ioc_output_push(out, "stream", stream, NULL));
    ioc_results_show(card, NULL, out);
    GtkWidget *log = gtk_widget_get_first_child(box(w));
    GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(log));
    g_assert_cmpint(gtk_text_view_get_wrap_mode(GTK_TEXT_VIEW(view)), ==, GTK_WRAP_CHAR);
    g_assert_true(ioc_output_push(out, "error", "{\"ename\":\"FitFailed\",\"evalue\":\"bad\",\"traceback\":[\"at fit\"]}", NULL));
    ioc_results_show(card, NULL, out);
    g_assert_null(find(box(w), GTK_TYPE_BUTTON, "View Error"));
    g_assert_nonnull(find(box(w), GTK_TYPE_LABEL, "FitFailed: bad"));
    g_assert_true(log == gtk_widget_get_first_child(box(w)));
    g_autofree char *json = ioc_output_json(out);
    guint64 count = 4;
    g_assert_true(ioc_cell_set_execution(cell, &count, json, NULL));
    ioc_results_show(card, cell, out);
    g_clear_pointer(&out, ioc_output_free);
    g_assert_nonnull(find(box(w), GTK_TYPE_LABEL, "FitFailed: bad"));
    GtkWidget *button = find(box(w), GTK_TYPE_BUTTON, "View Error");
    g_assert_nonnull(button);
    g_autoptr(GtkWidget) link = g_object_ref(button);
    g_signal_emit_by_name(link, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(control(w, GTK_TYPE_SPIN_BUTTON, NULL))), ==, 2);
    check_text(w, "at fit\nFitFailed: bad");
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    find_error(w, "FitFailed: bad");
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    ioc_results_show(card, cell, NULL);
    g_signal_emit_by_name(link, "clicked");
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void error_targets(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"error\",\"ename\":\"First\",\"evalue\":\"one\"},"
        "{\"output_type\":\"stream\",\"text\":\"progress\"},{\"output_type\":\"stream\",\"text\":\"done\"},"
        "{\"output_type\":\"error\",\"ename\":\"Second\",\"evalue\":\"two\",\"traceback\":[\"Second: two\"]}]");
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    GtkWidget *first = find(box(w), GTK_TYPE_BUTTON, "View Error");
    g_assert_nonnull(first);
    GtkWidget *second = gtk_widget_get_next_sibling(first);
    g_assert_true(GTK_IS_BUTTON(second));
    g_signal_emit_by_name(second, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(control(w, GTK_TYPE_SPIN_BUTTON, NULL))), ==, 4);
    check_text(w, "Second: two");
    g_signal_emit_by_name(first, "clicked");
    check_text(w, "Second: two");
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_signal_emit_by_name(first, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    check_text(w, "First: one");
    g_assert_true(w->reading);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reader(void)
{
    g_autofree char *large = g_strnfill(70000, 'a');
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":[\"%s\",\"λ end\"]},"
        "{\"output_type\":\"stream\",\"name\":\"stderr\",\"text\":\"old\\rnew\\u001b[31m!\\u001b[0m\"},"
        "{\"output_type\":\"error\",\"traceback\":[\"line one\",\"line two\"]},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"after preview limit\",\"application/json\":false}}]", large);
    IocWindow *w = open_book(outputs);
    ioc_editor_focus(w, 1);
    g_assert_false(enabled(w));
    ioc_editor_focus(w, 0);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    g_assert_true(w->reading);
    GtkWidget *log = gtk_widget_get_first_child(box(w));
    g_assert_true(GTK_IS_SCROLLED_WINDOW(log));
    GtkDropDown *drop = options(w, 1);
    g_assert_false(gtk_widget_is_visible(GTK_WIDGET(drop)));
    g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    g_autofree char *expected = g_strconcat(large, "λ end", NULL);
    check_text(w, expected);
    click(w, "Copy Text");
    check_clipboard(w, expected);
    choose_output(w, 2);
    check_text(w, "new!");
    choose_output(w, 3);
    check_text(w, "line one\nline two");
    choose_output(w, 4);
    select_format(drop, "Plain Text");
    check_text(w, "after preview limit");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(log == gtk_widget_get_first_child(box(w)));
    GtkWidget *error = gtk_widget_get_next_sibling(log);
    g_assert_true(GTK_IS_LABEL(error));
    g_assert_nonnull(find(box(w), GTK_TYPE_BUTTON, "View Error"));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_next_sibling(error))), ==, "after preview limit");
    g_assert_true(w->reading);
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static GtkEditable *reader_query(IocWindow *w)
{
    GtkWidget *entry = control(w, GTK_TYPE_ENTRY, NULL);
    gtk_test_accessible_assert_property(entry, GTK_ACCESSIBLE_PROPERTY_LABEL, "Find in output");
    return GTK_EDITABLE(entry);
}

static GtkTextView *check_match(IocWindow *w, const char *status, const char *expected)
{
    GtkTextView *view = GTK_TEXT_VIEW(control(w, GTK_TYPE_TEXT_VIEW, NULL));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    g_assert_false(gtk_text_view_get_editable(view));
    g_assert_true(gtk_widget_is_visible(control(w, GTK_TYPE_LABEL, status)));
    GtkTextIter a, b;
    g_assert_true(gtk_text_buffer_get_selection_bounds(buffer, &a, &b));
    g_autofree char *selected = gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
    g_assert_cmpstr(selected, ==, expected);
    return view;
}

static void reader_find(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"stream\",\"text\":\"earlier\"},"
        "{\"output_type\":\"stream\",\"text\":\"λ 😀 Straße.*[x] / STRASSE.*[x]\"}]");
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    g_autofree char *before = ioc_cell_outputs_json(cell);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    ioc_editor_select_range(w, 1, 0);
    ioc_presentation_search(w, 1, "earlier");
    g_assert_null(dialog(w));
    ioc_editor_focus(w, 0);
    ioc_presentation_search(w, 2, "earlier");
    g_assert_null(dialog(w));
    /* Adjacent streams can share one preview. The reader takes the saved ordinal. */
    ioc_presentation_search(w, 1, "strasse.*[x]");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(control(w, GTK_TYPE_SPIN_BUTTON, NULL))), ==, 2);
    GtkEditable *entry = reader_query(w);
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "strasse.*[x]");
    gtk_test_accessible_assert_property(button(w, "Previous"), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous match");
    gtk_test_accessible_assert_property(button(w, "Next"), GTK_ACCESSIBLE_PROPERTY_LABEL, "Next match");
    GtkTextView *view = check_match(w, "1 of 2", "Straße.*[x]");
    ioc_presentation_search(w, 0, "earlier");
    click(w, "Previous");
    check_match(w, "2 of 2", "STRASSE.*[x]");
    click(w, "Next");
    check_match(w, "1 of 2", "Straße.*[x]");
    g_signal_emit_by_name(entry, "activate");
    check_match(w, "2 of 2", "STRASSE.*[x]");
    click(w, "Copy Text");
    check_clipboard(w, "λ 😀 Straße.*[x] / STRASSE.*[x]");
    gtk_editable_set_text(entry, "s");
    check_match(w, "1 of 4", "S");  /* Do not select half of ß. */
    gtk_editable_set_text(entry, ".*x");
    g_assert_true(gtk_widget_is_visible(control(w, GTK_TYPE_LABEL, "No matches")));
    g_assert_false(gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view)));
    g_assert_false(gtk_widget_is_sensitive(button(w, "Next")));
    g_assert_false(gtk_widget_is_sensitive(button(w, "Previous")));
    gtk_editable_set_text(entry, "");
    g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_LABEL, "No matches"));
    gtk_editable_set_text(entry, "λ");
    check_match(w, "1 of 1", "λ");
    choose_output(w, 1);
    check_text(w, "earlier");
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "");
    g_assert_false(gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view)));
    g_assert_false(gtk_widget_is_sensitive(button(w, "Next")));
    g_autofree char *after = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(after, ==, before);
    g_assert_true(w->reading);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reader_formats(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"text/markdown\":\"**target**\","
        "\"application/json\":[\"Target\",\"TARGET\"],\"text/plain\":\"other\"}}]");
    select_format(options(w, 1), "Markdown Source");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    /* Neither inline choice nor object member order overrides reader order. */
    ioc_presentation_search(w, 0, "target");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    check_text(w, "[\n  \"Target\",\n  \"TARGET\"\n]");
    GtkTextView *view = check_match(w, "1 of 2", "Target");
    GtkDropDown *drop = GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
    select_format(drop, "Markdown Source");
    g_assert_cmpstr(gtk_editable_get_text(reader_query(w)), ==, "");
    g_assert_false(gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view)));
    g_assert_false(gtk_widget_is_sensitive(button(w, "Previous")));
    const char *choice;
    g_assert_true(ioc_results_choice(g_ptr_array_index(w->rows, 0), 0, &choice));
    g_assert_cmpstr(choice, ==, "text/markdown");
    select_format(drop, "JSON");
    gtk_editable_set_text(reader_query(w), "target");
    g_autoptr(GtkWidget) next = g_object_ref(button(w, "Next"));
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(w->book, 0), NULL,
        "[{\"output_type\":\"stream\",\"text\":\"replacement\"}]", NULL));
    g_signal_emit_by_name(next, "clicked");
    check_match(w, "1 of 2", "Target");
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w));
    g_signal_emit_by_name(next, "clicked");
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean match_visible(GtkTextView *view)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter a, b;
    if (!gtk_text_buffer_get_selection_bounds(buffer, &a, &b))
        return FALSE;
    GdkRectangle visible, hit;
    gtk_text_view_get_visible_rect(view, &visible);
    gtk_text_view_get_iter_location(view, &a, &hit);
    return visible.y > 0 && hit.y >= visible.y && hit.y + hit.height <= visible.y + visible.height;
}

static void reader_wave(void)
{
    IocNotebook *book = ioc_notebook_open("tests/fixtures/wave-6.ipynb", NULL);
    g_assert_nonnull(book);
    IocCell *cell = ioc_notebook_cell(book, 4);
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(ioc_cell_outputs(cell));
    g_assert_cmpuint(blocks->len, ==, 1);
    IocBlock *preview = g_ptr_array_index(blocks, 0);
    g_assert_nonnull(strstr(preview->text, "Sun 03:45"));
    g_assert_null(strstr(preview->text, "Sun 23:45"));
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    ioc_editor_focus(w, 4);
    ioc_presentation_search(w, 0, "Sun 23:45");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    GtkTextView *view = check_match(w, "1 of 1", "Sun 23:45");
    /* Viewerless Broadway can leave the mapped dialog at zero size until
     * another frame is acknowledged. Flush layout, not the scroll position. */
    GtkWidget *window = GTK_WIDGET(w);
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        WAIT(gtk_widget_get_width(window) > 0 && gtk_widget_get_height(window) > 0);
        gtk_widget_allocate(window, gtk_widget_get_width(window), gtk_widget_get_height(window), -1, NULL);
    }
    WAIT(match_visible(view));
    gtk_editable_set_text(reader_query(w), "23:45");
    check_match(w, "1 of 7", "23:45");
    WAIT(match_visible(view));
    click(w, "Previous");
    check_match(w, "7 of 7", "23:45");
    WAIT(match_visible(view));
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_assert_cmpuint(w->selected, ==, 4);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.go-back", NULL));
    WAIT(w->selected == 0);
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static const char mixed[] = "[{\"output_type\":\"display_data\",\"metadata\":{\"keep\":5},\"data\":{"
    "\"text/html\":\"<script>unsafe</script>\",\"text/plain\":[\"plain\",\" β\"],\"application/json\":{\"x\":1e400},"
    "\"text/markdown\":\"**raw** <a href='file:///x'>link</a>\"}},"
    "{\"output_type\":\"execute_result\",\"data\":{\"text/plain\":\"neighbour\"}}]";

static void switching(void)
{
    IocWindow *w = open_book(mixed);
    GtkWidget *other = gtk_widget_get_last_child(box(w));
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    guint64 revision = ioc_cell_revision(cell);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.toggle-outputs", NULL));
    g_assert_false(gtk_widget_is_visible(box(w)));
    GtkDropDown *drop = options(w, 1);
    g_assert_cmpuint(g_list_model_get_n_items(gtk_drop_down_get_model(drop)), ==, 3);
    select_format(drop, "JSON");
    check_text(w, "{\n  \"x\": 1e400\n}");
    select_format(drop, "Plain Text");
    check_text(w, "plain β");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(gtk_widget_is_visible(box(w)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==, "plain β");
    drop = options(w, 1);
    g_assert_false(gtk_widget_get_sensitive(button(w, "Show Inline")));
    /* Rebase destroys the borrowed yyjson storage while the dialog is open. */
    g_autofree char *dir = g_dir_make_tmp("iocaste-options-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    g_assert_true(ioc_notebook_save_as(w->book, path, NULL));
    select_format(drop, "Markdown Source");
    check_text(w, "**raw** <a href='file:///x'>link</a>");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==,
                    "**raw** <a href='file:///x'>link</a>");
    options(w, 1);
    click(w, "Automatic");
    WAIT(!dialog(w));
    GtkWidget *first = gtk_widget_get_first_child(box(w));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(first)), ==, "{\n  \"x\": 1e400\n}");
    g_assert_true(gtk_widget_get_next_sibling(first) == other && gtk_widget_get_last_child(box(w)) == other);
    g_assert_cmpuint(ioc_cell_revision(cell), ==, revision);
    g_assert_false(ioc_window_needs_save(w));
    g_autoptr(IocNotebook) reopened = ioc_notebook_open(path, NULL);
    g_autofree char *same = ioc_cell_outputs_json(ioc_notebook_cell(reopened, 0));
    g_assert_cmpstr(same, ==, mixed);
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static GtkColumnView *table_grid(IocWindow *w)
{
    GtkWidget *grid = control(w, GTK_TYPE_COLUMN_VIEW, NULL);
    WAIT(gtk_widget_get_mapped(grid) && gtk_widget_get_width(grid) > 0);
    g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    g_assert_false(gtk_widget_is_visible(button(w, "Save As…")));
    return GTK_COLUMN_VIEW(grid);
}

static void tables(void)
{
    const char outputs[] = "[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"before\"},"
        "{\"output_type\":\"execute_result\",\"execution_count\":3,\"metadata\":{\"keep\":2},\"data\":{"
        "\"text/plain\":\"1.25e-12\",\"text/csv\":\"x\\n1.25e-12\\n\",\"application/x-extra\":42,"
        "\"" IOC_TABLE_MIME "\":{\"schema\":{\"fields\":[{\"name\":\"x\",\"type\":\"number\",\"unit\":\"µs\"}],\"revision\":3},"
        "\"data\":[{\"x\":9007199254740993},{\"x\":0.0},{\"x\":1e-400}]}}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"after\",\"" IOC_TABLE_MIME "\":{},"
        "\"text/html\":\"<table><script>bad</script></table>\",\"text/csv\":\"a,b\\nc\"}}]";
    IocWindow *w = open_book(outputs);
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    GtkWidget *last = gtk_widget_get_last_child(box(w));
    g_assert_null(find(last, GTK_TYPE_BUTTON, "View Table"));
    g_assert_null(find(box(w), GTK_TYPE_COLUMN_VIEW, NULL));
    GtkWidget *link = find(box(w), GTK_TYPE_BUTTON, "View Table");
    g_assert_nonnull(link);
    g_autoptr(GtkWidget) retained = g_object_ref(link);
    ioc_editor_focus(w, 1);
    g_signal_emit_by_name(link, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpuint(w->selected, ==, 0);
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(control(w, GTK_TYPE_SPIN_BUTTON, NULL))), ==, 2);
    GtkDropDown *drop = GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
    GtkColumnView *grid = table_grid(w);
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(gtk_column_view_get_model(grid))), ==, 3);
    g_autofree char *dir = g_dir_make_tmp("iocaste-table-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "saved.ipynb", NULL);
    g_assert_true(ioc_notebook_save_as(w->book, path, NULL));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(grid), "table.sort", "i", 1));
    g_object_add_weak_pointer(G_OBJECT(grid), (gpointer *)&grid);
    select_format(drop, "Data Resource JSON");
    WAIT(!grid);
    check_text(w, "{\n  \"schema\": {\n    \"fields\": [\n      {\n        \"name\": \"x\",\n        \"type\": \"number\","
        "\n        \"unit\": \"µs\"\n      }\n    ],\n    \"revision\": 3\n  },"
        "\n  \"data\": [\n    {\n      \"x\": 9007199254740993\n    },\n    {\n      \"x\": 0.0\n    },\n    {\n      \"x\": 1e-400\n    }\n  ]\n}");
    select_format(drop, "CSV Table");
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(gtk_column_view_get_model(table_grid(w)))), ==, 2);
    choose_output(w, 3);
    g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_COLUMN_VIEW, NULL));
    g_assert_cmpuint(g_list_model_get_n_items(gtk_drop_down_get_model(drop)), ==, 3);
    check_text(w, "after");
    choose_output(w, 2);
    select_format(drop, "Plain Text");
    check_text(w, "1.25e-12");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_null(find(box(w), GTK_TYPE_BUTTON, "View Table"));
    g_signal_emit_by_name(retained, "clicked");
    g_assert_null(dialog(w));
    options(w, 2);
    click(w, "Automatic");
    WAIT(!dialog(w));
    g_assert_true(last == gtk_widget_get_last_child(box(w)));
    g_assert_nonnull(find(box(w), GTK_TYPE_BUTTON, "View Table"));
    g_assert_false(ioc_window_needs_save(w));
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    g_autofree char *same = ioc_cell_outputs_json(cell);
    g_assert_cmpstr(same, ==, outputs);
    guint64 count;
    g_assert_true(ioc_cell_execution_count(cell, &count));
    g_assert_cmpuint(count, ==, 3);
    select_format(options(w, 2), "Table");
    table_grid(w);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[]", NULL));
    ioc_results_show(card, cell, NULL);
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void table_search(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"" IOC_TABLE_MIME "\":{"
        "\"schema\":{\"fields\":[{\"name\":\"value\",\"type\":\"string\"}]},\"data\":[{\"value\":\"needle\"}]}}}]");
    options(w, 1);
    table_grid(w);
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    ioc_presentation_search(w, 0, "needle");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_COLUMN_VIEW, NULL));
    check_match(w, "1 of 1", "needle");
    select_format(GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL)), "Table");
    table_grid(w);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void table_size(void)
{
    g_autoptr(GString) outputs = g_string_new("[{\"output_type\":\"display_data\",\"data\":{\"text/csv\":\"1,2\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/csv\":\"");
    for (guint i = 0; i < 60; i++)
        g_string_append(outputs, "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16\\n");
    g_string_append(outputs, "\"}}]");
    IocWindow *w = open_book(outputs->str);
    GtkDropDown *drop = options(w, 1);
    GtkWidget *content = adw_dialog_get_child(dialog(w));
    WAIT(gtk_widget_get_width(content) > 0);
    int reader_width = gtk_widget_get_width(content), reader_height = gtk_widget_get_height(content);
    select_format(drop, "CSV Table");
    GtkWidget *small = GTK_WIDGET(table_grid(w));
    int width = gtk_widget_get_width(content), height = gtk_widget_get_height(content);
    g_assert_cmpint(width, <, reader_width);
    g_assert_cmpint(height, <, reader_height);
    g_assert_cmpint(gtk_widget_get_width(small), <, width - 40);
    choose_output(w, 2);
    select_format(drop, "CSV Table");
    GtkWidget *large = GTK_WIDGET(table_grid(w));
    g_assert_cmpint(gtk_widget_get_width(content), >, width);
    g_assert_cmpint(gtk_widget_get_height(content), >, height);
    g_assert_cmpint(gtk_widget_get_width(content), <=, gtk_widget_get_width(GTK_WIDGET(w)));
    g_assert_cmpint(gtk_widget_get_height(content), <=, gtk_widget_get_height(GTK_WIDGET(w)));
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_widget_get_parent(large));
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(scroll), *v = gtk_scrolled_window_get_vadjustment(scroll);
    g_assert_cmpfloat(gtk_adjustment_get_upper(h), >, gtk_adjustment_get_page_size(h));
    g_assert_cmpfloat(gtk_adjustment_get_upper(v), >, gtk_adjustment_get_page_size(v));
    select_format(drop, "CSV Source");
    WAIT(gtk_widget_get_width(content) == reader_width && gtk_widget_get_height(content) == reader_height);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void snapshot(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"saved\"}]");
    g_autoptr(IocOutput) out = ioc_output_new();
    g_assert_true(ioc_output_push(out, "display_data", "{\"data\":{\"text/csv\":\"one\\ntwo\\nthree\\nfour\\nfive\"}}", NULL));
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(out, TRUE);
    GtkWidget *slot = ioc_result_render(blocks->pdata[0], NULL);
    gtk_box_append(GTK_BOX(box(w)), slot);
    g_signal_emit_by_name(find(slot, GTK_TYPE_BUTTON, "View Table"), "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Table Snapshot");
    GtkColumnView *grid = GTK_COLUMN_VIEW(control(w, GTK_TYPE_COLUMN_VIEW, NULL));
    g_assert_true(ioc_output_push(out, "clear_output", "{}", NULL));
    gtk_box_remove(GTK_BOX(box(w)), slot);
    WAIT(gtk_widget_get_width(GTK_WIDGET(grid)) > 0);
    GtkWidget *content = adw_dialog_get_child(dialog(w));
    g_assert_cmpint(gtk_widget_get_width(content), <, 720);
    g_assert_cmpint(gtk_widget_get_height(content), <, 520);
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(gtk_column_view_get_model(grid))), ==, 5);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_widget_get_parent(GTK_WIDGET(grid)));
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(scroll);
    g_assert_cmpfloat(gtk_adjustment_get_upper(v), ==, gtk_adjustment_get_page_size(v));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(grid), "table.sort", "i", -1));
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static GtkLabel *preview_label(IocWindow *w, const char *text)
{
    GtkLabel *label = GTK_LABEL(control(w, GTK_TYPE_LABEL, text));
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(label)));
    g_assert_true(gtk_label_get_selectable(label));
    g_assert_false(gtk_label_get_use_markup(label));
    return label;
}

static void check_span(IocWindow *w, const char *text, int column, int width, int height)
{
    GtkWidget *cell = GTK_WIDGET(preview_label(w, text));
    while (cell && !GTK_IS_GRID(gtk_widget_get_parent(cell)))
        cell = gtk_widget_get_parent(cell);
    g_assert_nonnull(cell);
    int x, y, cols, rows;
    gtk_grid_query_child(GTK_GRID(gtk_widget_get_parent(cell)), cell, &x, &y, &cols, &rows);
    g_assert_cmpint(x, ==, column);
    g_assert_cmpint(y, ==, 0);
    g_assert_cmpint(cols, ==, width);
    g_assert_cmpint(rows, ==, height);
}

static int span_value(GtkLabel *label, const char *word, PangoAttrType type)
{
    const char *text = gtk_label_get_text(label);
    const char *start = strstr(text, word);
    g_assert_nonnull(start);
    PangoAttrList *attrs = gtk_label_get_attributes(label);
    g_assert_nonnull(attrs);
    PangoAttrIterator *iter = pango_attr_list_get_iterator(attrs);
    int value = 0;
    do {
        PangoAttribute *a = pango_attr_iterator_get(iter, type);
        if (a && a->start_index == start - text && a->end_index == a->start_index + strlen(word))
            value = ((PangoAttrInt *)a)->value;
    } while (pango_attr_iterator_next(iter));
    pango_attr_iterator_destroy(iter);
    return value;
}

static void check_rich(IocWindow *w, const char *id)
{
    g_assert_false(gtk_widget_is_visible(control(w, GTK_TYPE_TEXT_VIEW, NULL)));
    g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_COLUMN_VIEW, NULL));
    if (g_str_equal(id, "formatted-note")) {
        const char *text = "The lavender patch covers 6 m2.";
        GtkLabel *note = preview_label(w, text);
        g_assert_cmpint(span_value(note, "lavender", PANGO_ATTR_STYLE), ==, PANGO_STYLE_ITALIC);
        g_assert_true(span_value(note, "2", PANGO_ATTR_BASELINE_SHIFT) == PANGO_BASELINE_SHIFT_SUPERSCRIPT ||
                      span_value(note, "2", PANGO_ATTR_RISE) > 0);
        gtk_label_select_region(note, 0, -1);
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(note), "clipboard.copy", NULL));
        check_clipboard(w, text);
    } else if (g_str_equal(id, "mixed-report")) {
        preview_label(w, "Morning report");
        preview_label(w, "09:00   4 + 6 = 10\n10:00   7 + 9 = 16");
        check_span(w, "Bee visits", 0, 2, 1);
        WAIT(find(GTK_WIDGET(dialog(w)), GTK_TYPE_PICTURE, NULL));
    } else {
        g_assert_cmpstr(id, ==, "py-multi");
        check_span(w, "width", 1, 2, 1);
    }
}

/* Each code cell has one saved output. R is a rich preview, not a table action. */
static void check_fixture(const char *path, const char *const *expected, guint count)
{
    IocNotebook *book = ioc_notebook_open(path, NULL);
    g_assert_nonnull(book);
    g_autofree char *before = ioc_notebook_serialize(book, NULL);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    guint sample = 0;
    for (guint i = 0; i < ioc_notebook_count(book); i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        if (!ioc_cell_output_count(cell))
            continue;
        g_assert_cmpuint(sample, <, count);
        g_test_message("Checking %s", ioc_cell_id(cell));
        const char *views = expected[sample++];
        GtkWidget *output = g_object_get_data(g_ptr_array_index(w->rows, i), "output");
        WAIT(!ioc_result_pending(gtk_widget_get_first_child(output)));
        GtkWidget *link = find(output, GTK_TYPE_BUTTON, "View Table");
        g_assert_cmpint(link != NULL, ==, *views && *views != 'R');
        GtkDropDown *drop;
        if (link) {
            g_signal_emit_by_name(link, "clicked");
            WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
            g_assert_cmpuint(w->selected, ==, i);
            control(w, GTK_TYPE_COLUMN_VIEW, NULL);
            drop = GTK_DROP_DOWN(control(w, GTK_TYPE_DROP_DOWN, NULL));
        } else {
            ioc_editor_focus(w, i);
            drop = options(w, 1);
        }
        GtkStringList *names = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
        for (guint j = 0; j < g_list_model_get_n_items(G_LIST_MODEL(names)); j++) {
            const char *name = gtk_string_list_get_string(names, j);
            if (g_str_equal(name, "Plain Text") || g_str_equal(name, "Data Resource JSON") ||
                g_str_equal(name, "CSV Source") || g_str_equal(name, "Markdown Source") || g_str_equal(name, "LaTeX Source"))
                continue;
            char code = g_str_equal(name, "Table") ? 'T' : g_str_equal(name, "Table Preview (HTML)") ? 'H' :
                        g_str_equal(name, "CSV Table") ? 'C' : g_str_equal(name, "HTML Preview") ? 'R' : '?';
            g_assert_cmpint(*views, ==, code);
            views++;
            gtk_drop_down_set_selected(drop, j);
            if (code == 'R') {
                check_rich(w, ioc_cell_id(cell));
                select_format(drop, "Plain Text");
                continue;
            }
            GtkColumnView *grid = GTK_COLUMN_VIEW(control(w, GTK_TYPE_COLUMN_VIEW, NULL));
            g_assert_cmpuint(g_list_model_get_n_items(gtk_column_view_get_columns(grid)), >, 0);
            g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(gtk_column_view_get_model(grid))), >, 0);
        }
        g_assert_cmpstr(views, ==, "");
        if (!link) {
            yyjson_val *data = yyjson_obj_get(yyjson_arr_get_first(ioc_cell_outputs(cell)), "data");
            check_text(w, yyjson_get_str(yyjson_obj_get(data, "text/plain")));
        }
        adw_dialog_close(dialog(w));
        WAIT(!dialog(w));
    }
    g_assert_cmpuint(sample, ==, count);
    g_autofree char *after = ioc_notebook_serialize(book, NULL);
    g_assert_true(g_str_equal(before, after));
    g_assert_false(ioc_notebook_is_dirty(book));
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void producers(void)
{
    static const char *const expected[] = {
        "H", "TH", "T", "TH", "TH", "H", "R", "H", "H", "H", "", "C", "C", "TH", "C"
    };
    check_fixture("tests/fixtures/tables.ipynb", expected, G_N_ELEMENTS(expected));
}

static void html(void)
{
    static const char *const expected[] = { "H", "H", "R", "R", "TH", "" };
    check_fixture("tests/fixtures/html.ipynb", expected, G_N_ELEMENTS(expected));
}

static void html_styles(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"original\","
        "\"text/html\":\"<table><tr><td>missing</td><td style='font-style:italic'>missing</td></tr></table>\"}}]");
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "Table Preview (HTML)");
    GtkWidget *view = GTK_WIDGET(table_grid(w));
    WAIT(find(view, GTK_TYPE_LABEL, "missing"));
    GtkWidget *first = find(view, GTK_TYPE_LABEL, "missing");
    g_assert_null(gtk_label_get_attributes(GTK_LABEL(first)));
    GtkWidget *next = gtk_widget_get_next_sibling(gtk_widget_get_parent(first));
    GtkLabel *second = GTK_LABEL(find(next, GTK_TYPE_LABEL, "missing"));
    g_assert_nonnull(second);
    g_assert_cmpint(span_value(second, "missing", PANGO_ATTR_STYLE), ==, PANGO_STYLE_ITALIC);
    select_format(drop, "Plain Text");
    check_text(w, "original");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void html_replacement(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"old\","
        "\"image/png\":\"invalid\",\"text/html\":\"<table><tr><td>old</td></tr></table>\"}}]");
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    GtkWidget *old = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(old));
    GtkWidget *link = find(old, GTK_TYPE_BUTTON, "View Table");
    g_assert_nonnull(link);
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    g_assert_true(ioc_cell_set_execution(cell, NULL, "[{\"output_type\":\"display_data\",\"data\":{"
        "\"text/plain\":\"new\",\"image/png\":\"invalid\",\"text/html\":\"<table><tr><td>new</td></tr></table>\"}}]", NULL));
    g_autoptr(GArray) changes = g_array_new(FALSE, FALSE, sizeof(guint));
    guint index = 0;
    g_array_append_val(changes, index);
    ioc_results_patch(G_OBJECT(card), cell, changes);
    g_assert_true(old == gtk_widget_get_first_child(box(w)));
    g_assert_true(ioc_result_pending(old));
    g_signal_emit_by_name(link, "clicked");
    g_assert_null(dialog(w));
    WAIT(!ioc_result_pending(gtk_widget_get_first_child(box(w))));
    link = find(box(w), GTK_TYPE_BUTTON, "View Table");
    g_assert_nonnull(link);
    g_signal_emit_by_name(link, "clicked");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    GtkWidget *grid = GTK_WIDGET(table_grid(w));
    WAIT(find(grid, GTK_TYPE_LABEL, "new"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void html_fallback(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"<p>Prefix</p><table><tbody>"
        "<tr><td rowspan='2'>A &amp; B</td><td>1</td></tr><tr><td>2</td></tr></tbody></table>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"safe\",\"text/html\":\"<p>Prefix</p><script>bad</script>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"safe\",\"text/html\":\"<p>Prefix</p><p hidden>secret</p>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"safe\",\"text/html\":\"<p>Prefix</p><table>"
        "<tr><td>1</td><td>2</td></tr><tr><td>3</td></tr></table>\"}}]");
    GtkDropDown *drop = options(w, 1);
    for (guint i = 1; i <= 4; i++) {
        choose_output(w, i);
        GtkStringList *names = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
        g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(names)), ==, 1);
        g_assert_cmpstr(gtk_string_list_get_string(names, 0), ==, i == 1 ? "HTML Preview" : "Plain Text");
        if (i == 1) {
            preview_label(w, "Prefix");
            check_span(w, "A & B", 0, 1, 2);
        } else {
            check_text(w, "safe");
            g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_LABEL, "Prefix"));
        }
    }
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void large_bundle(void)
{
    g_autofree char *prefix = g_strnfill(IOC_OUTPUT_PREVIEW_LIMIT - 1, 'a');
    for (guint i = 79; i < IOC_OUTPUT_PREVIEW_LIMIT - 1; i += 80)
        prefix[i] = ' ';
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"text/plain\":[\"%s\",\"λ\",\"%s\",\"done\"],\"application/json\":{\"large\":\"%s\"}}}]", prefix, prefix, prefix);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "JSON");
    g_autofree char *json = g_strdup_printf("{\n  \"large\": \"%s\"\n}", prefix);
    check_text(w, json);
    select_format(drop, "Plain Text");
    g_autofree char *plain = g_strconcat(prefix, "λ", prefix, "done", NULL);
    check_text(w, plain);
    click(w, "Show Inline");
    WAIT(!dialog(w));
    GtkWidget *log = gtk_widget_get_first_child(box(w));
    GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(log));
    g_autofree char *expected = g_strconcat(prefix, "\n[… output truncated …]", NULL);
    g_assert_cmpstr(g_object_get_data(G_OBJECT(view), "log-text"), ==, expected);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void plot(void)
{
    IocWindow *w = open_book("[{\"output_type\":\"display_data\",\"data\":{\"application/vnd.plotly.v1+json\":{"
        "\"data\":[{\"type\":\"surface\",\"z\":[[0,1,2],[3,4,5]]}]},\"text/plain\":\"plot\",\"text/markdown\":\"plot source\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"value\",\"application/json\":true}}]");
    GtkWidget *panel = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(panel));
    GtkWidget *area = find(panel, GTK_TYPE_GL_AREA, NULL);
    if (gdk_display_prepare_gl(gdk_display_get_default(), NULL))
        g_assert_nonnull(area);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "Markdown Source");
    check_text(w, "plot source");
    if (area)
        g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    choose_output(w, 2);
    select_format(drop, "Plain Text");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    g_assert_true(panel == gtk_widget_get_first_child(box(w)));
    g_assert_true(area == find(panel, GTK_TYPE_GL_AREA, NULL));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void replacements(void)
{
    IocWindow *w = open_book(mixed);
    IocCell *cell = ioc_notebook_cell(w->book, 0);
    GtkWidget *card = g_ptr_array_index(w->rows, 0);
    GtkWidget *first = gtk_widget_get_first_child(box(w));
    /* A registered control panel is available for reading, never swapped. */
    g_object_set_data(G_OBJECT(first), "widget-panel", first);
    options(w, 1);
    g_assert_false(gtk_widget_is_visible(button(w, "Show Inline")));
    g_assert_false(ioc_results_present(card, cell, 0, "text/plain", "hidden"));
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_object_set_data(G_OBJECT(first), "widget-panel", NULL);
    select_format(options(w, 1), "Plain Text");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    first = gtk_widget_get_first_child(box(w));
    g_autoptr(GArray) changes = g_array_new(FALSE, FALSE, sizeof(guint));
    guint changed = 1;
    g_array_append_val(changes, changed);
    ioc_results_patch(G_OBJECT(card), cell, changes);
    g_assert_true(first == gtk_widget_get_first_child(box(w)));
    const char *choice;
    g_assert_true(ioc_results_choice(card, 0, &choice));
    g_assert_cmpstr(choice, ==, "text/plain");
    select_format(options(w, 1), "Markdown Source");
    g_autoptr(GtkWidget) stale = g_object_ref(button(w, "Show Inline"));
    g_assert_true(ioc_cell_set_execution(cell, NULL,
        "[{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"new value\"}}]", NULL));
    g_array_index(changes, guint, 0) = 0;
    ioc_results_patch(G_OBJECT(card), cell, changes);
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w));
    g_signal_emit_by_name(stale, "clicked");
    g_assert_true(ioc_results_choice(card, 0, &choice));
    g_assert_null(choice);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(box(w)))), ==, "new value");
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reader_limits(void)
{
    g_autofree char *line = g_strnfill(127, 'a');
    g_autoptr(GString) prefix = g_string_new(NULL);
    for (guint i = 1; i < IOC_OUTPUT_READER_LIMIT / 128; i++)
        g_string_append_printf(prefix, "%s\\n", line);
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%s%s!\"},"
        "{\"output_type\":\"stream\",\"text\":\"%s%s!!\"}]", prefix->str, line, prefix->str, line);
    IocWindow *w = open_book(outputs);
    ioc_presentation_search(w, 1, "!");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(reader_query(w))));
    g_assert_true(gtk_widget_is_visible(control(w, GTK_TYPE_LABEL, "Find unavailable")));
    g_assert_null(find(GTK_WIDGET(dialog(w)), GTK_TYPE_LABEL, "No matches"));
    AdwStatusPage *notice = ADW_STATUS_PAGE(control(w, ADW_TYPE_STATUS_PAGE, NULL));
    g_assert_nonnull(strstr(adw_status_page_get_description(notice), "1 MiB"));
    choose_output(w, 1);
    gtk_editable_set_text(reader_query(w), "!");
    GtkTextView *view = check_match(w, "1 of 1", "!");
    GtkTextIter a, b;
    g_assert_true(gtk_text_buffer_get_selection_bounds(gtk_text_view_get_buffer(view), &a, &b));
    g_assert_cmpint(gtk_text_iter_get_offset(&b), ==, IOC_OUTPUT_READER_LIMIT);
    choose_output(w, 2);
    g_assert_false(gtk_widget_is_sensitive(button(w, "Next")));
    g_assert_false(gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void limits(void)
{
    g_autofree char *large = g_strnfill(IOC_OUTPUT_READER_LIMIT + 1, 'a');
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"stream\",\"text\":\"%s\"},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/html\":\"<script/>\",\"image/svg+xml\":\"<svg/>\"}},"
        "{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"iVBORw0KGgo=\",\"text/plain\":[\"bad\",0]}},"
        "{\"output_type\":\"display_data\",\"data\":{\"application/json\":\"%s\",\"text/markdown\":\"ok\"}}]", large, large);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    for (guint i = 1; i <= 4; i++) {
        choose_output(w, i);
        if (i == 2)
            g_assert_cmpuint(g_list_model_get_n_items(gtk_drop_down_get_model(drop)), ==, 0);
        if (i == 3)
            select_format(drop, "PNG");
        if (i == 4)
            select_format(drop, "JSON");
        g_assert_false(gtk_widget_get_sensitive(button(w, "Save As…")));
        g_assert_false(gtk_widget_is_visible(button(w, "Copy Text")));
        g_assert_false(gtk_widget_get_sensitive(button(w, "Show Inline")));
    }
    select_format(drop, "Markdown Source");
    check_text(w, "ok");
    g_assert_true(gtk_widget_get_sensitive(button(w, "Save As…")));
    gtk_window_destroy(GTK_WINDOW(w));
}

/* Exercise the real in-process chooser on the private GTK display. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS
static GtkWindow *picker(IocWindow *w)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) p = g_list_model_get_item(windows, i);
        if (GTK_IS_FILE_CHOOSER(p) && gtk_window_get_transient_for(p) == GTK_WINDOW(w) &&
            gtk_widget_get_mapped(GTK_WIDGET(p)))
            return g_steal_pointer(&p);
    }
    return NULL;
}

static gboolean target(GtkWindow *p, GFile *file)
{
    g_autoptr(GFile) actual = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(p));
    return actual && g_file_equal(actual, file);
}

static gboolean has_breadcrumb(GtkWidget *widget, const char *name)
{
    if (GTK_IS_TOGGLE_BUTTON(widget) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget))) {
        GtkWidget *label = find(widget, GTK_TYPE_LABEL, NULL);
        if (label && g_str_equal(gtk_label_get_text(GTK_LABEL(label)), name))
            return TRUE;
    }
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
        if (has_breadcrumb(child, name))
            return TRUE;
    return FALSE;
}

static GtkWindow *submit_destination(IocWindow *w, GFile *file)
{
    g_autoptr(GtkWindow) p = NULL;
    WAIT((p = picker(w)));
    /* On GTK 4.24 an absolute name can enable Save before the chooser's
     * initial folder has finished building its breadcrumbs. Closing it then
     * can leave a cancelled path lookup touching a destroyed path bar. */
    g_autoptr(GFile) folder = NULL;
    WAIT((folder = gtk_file_chooser_get_current_folder(GTK_FILE_CHOOSER(p))));
    g_autofree char *name = g_file_get_basename(folder);
    WAIT(has_breadcrumb(GTK_WIDGET(p), name));
    g_autofree char *path = g_file_get_path(file);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(p), path);
    WAIT(target(p, file));
    GtkWidget *save = gtk_window_get_default_widget(p);
    WAIT(gtk_widget_is_sensitive(save));
    g_signal_emit_by_name(save, "clicked");
    return g_steal_pointer(&p);
}
G_GNUC_END_IGNORE_DEPRECATIONS

static void choose_destination(IocWindow *w, GFile *file)
{
    g_autoptr(GtkWindow) p = submit_destination(w, file);
    WAIT(!gtk_widget_get_mapped(GTK_WIDGET(p)));
}

static void save_as(IocWindow *w, const char *path, const void *data, gsize len)
{
    click(w, "Save As…");
    g_autoptr(GFile) file = g_file_new_for_path(path);
    choose_destination(w, file);
    /* Existence only proves rename, not the worker's final verification.
     * Don't remove a published file while that check is still pending. */
    WAIT(ADW_IS_ALERT_DIALOG(dialog(w)) || find(GTK_WIDGET(dialog(w)), GTK_TYPE_LABEL, "Output saved"));
    g_assert_false(ADW_IS_ALERT_DIALOG(dialog(w)));
    g_assert_true(g_file_query_exists(file, NULL));
    g_autofree char *saved = NULL;
    gsize size;
    g_assert_true(g_file_get_contents(path, &saved, &size, NULL));
    g_assert_cmpmem(saved, size, data, len);
    g_assert_cmpint(g_remove(path), ==, 0);
}

static IocWindow *report_book(void)
{
    IocNotebook *book = ioc_notebook_new();
    const char *sources[] = { "outside", "# First section", "left", "gap", "right", "# Next section" };
    for (guint i = 0; i < G_N_ELEMENTS(sources); i++) {
        gboolean heading = sources[i][0] == '#';
        IocCell *cell = i ? ioc_notebook_insert(book, i, heading ? "markdown" : "code") : ioc_notebook_cell(book, 0);
        g_assert_true(ioc_cell_set_source(cell, sources[i], -1, NULL));
        if (!heading) {
            g_autofree char *output = g_strdup_printf("[{\"output_type\":\"stream\",\"name\":\"stdout\","
                                                     "\"text\":\"%s-result\"}]", sources[i]);
            g_assert_true(ioc_cell_set_execution(cell, NULL, output, NULL));
        }
    }
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_autoptr(GtkBitset) set = gtk_bitset_new_empty();
    gtk_bitset_add(set, 0);
    gtk_bitset_add(set, 2);
    gtk_bitset_add(set, 4);
    ioc_editor_select_set(w, set, 0, 4);
    return w;
}

static AdwComboRow *report_combo(IocWindow *w, const char *title)
{
    return ADW_COMBO_ROW(control(w, ADW_TYPE_COMBO_ROW, title));
}

static AdwComboRow *open_report(IocWindow *w)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-report", NULL));
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Export Report");
    return report_combo(w, "Scope");
}

static void report_dialog(void)
{
    IocWindow *w = report_book();
    GtkWidget *menu = find(GTK_WIDGET(w), GTK_TYPE_MENU_BUTTON, "Main Menu (F10)");
    g_assert_nonnull(menu);
    g_assert_true(gtk_menu_button_get_primary(GTK_MENU_BUTTON(menu)));
    GMenuModel *model = gtk_menu_button_get_menu_model(GTK_MENU_BUTTON(menu));
    guint exports = 0;
    for (int i = 0; i < g_menu_model_get_n_items(model); i++) {
        g_autofree char *label = NULL, *action = NULL;
        if (g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_LABEL, "s", &label) && strstr(label, "Export")) {
            g_assert_cmpstr(label, ==, "_Export Report…");
            g_assert_true(g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_ACTION, "s", &action));
            g_assert_cmpstr(action, ==, "win.export-report");
            exports++;
        }
    }
    g_assert_cmpuint(exports, ==, 1);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.commands", NULL));
    GtkWidget *palette = g_object_get_data(G_OBJECT(w), "command-palette");
    GtkWidget *search = find(palette, GTK_TYPE_SEARCH_ENTRY, NULL);
    gtk_editable_set_text(GTK_EDITABLE(search), "export");
    g_assert_nonnull(find(palette, GTK_TYPE_LABEL, "Export HTML Report With Code…"));
    g_assert_nonnull(find(palette, GTK_TYPE_LABEL, "Export HTML Report Without Code…"));
    g_assert_nonnull(find(palette, GTK_TYPE_LABEL, "Export Report…"));
    g_signal_emit_by_name(search, "activate");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-html"));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-slides"));
    g_assert_null(find(GTK_WIDGET(dialog(w)), ADW_TYPE_COMBO_ROW, "Grouping"));
    AdwComboRow *format = report_combo(w, "Format"), *content = report_combo(w, "Content");
    AdwComboRow *scope = report_combo(w, "Scope"), *paper = report_combo(w, "Paper size");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(format)), ==, "PDF");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(content)), ==, "With code");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(paper)), ==, "A4");
    g_assert_cmpuint(adw_combo_row_get_selected(scope), ==, 0);
    adw_combo_row_set_selected(content, 1);
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(content)), ==, "Without code");
    adw_combo_row_set_selected(content, 2);
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(content)), ==, "Results only");
    GtkStringList *scopes = GTK_STRING_LIST(adw_combo_row_get_model(scope));
    g_assert_cmpstr(gtk_string_list_get_string(scopes, 0), ==, "Whole notebook · 6 cells");
    g_assert_cmpstr(gtk_string_list_get_string(scopes, 1), ==, "Selected cells · 3 of 6");
    g_assert_cmpstr(gtk_string_list_get_string(scopes, 2), ==, "Current section · Cells 2–5");
    AdwSpinRow *margin = ADW_SPIN_ROW(control(w, ADW_TYPE_SPIN_ROW, "Margins (mm)"));
    g_assert_cmpfloat(adw_spin_row_get_value(margin), ==, 20);
    g_assert_cmpfloat(gtk_adjustment_get_lower(adw_spin_row_get_adjustment(margin)), ==, 10);
    g_assert_cmpfloat(gtk_adjustment_get_upper(adw_spin_row_get_adjustment(margin)), ==, 35);
    GtkWidget *landscape = control(w, ADW_TYPE_SWITCH_ROW, "Landscape");
    g_assert_false(adw_switch_row_get_active(ADW_SWITCH_ROW(landscape)));
    adw_combo_row_set_selected(format, 1);
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(format)), ==, "HTML");
    g_assert_false(gtk_widget_is_visible(GTK_WIDGET(paper)));
    g_assert_false(gtk_widget_is_visible(landscape));
    g_assert_false(gtk_widget_is_visible(GTK_WIDGET(margin)));
    const char *fields[] = { "Title", "Author" };
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++) {
        GtkWidget *entry = control(w, ADW_TYPE_ENTRY_ROW, fields[i]);
        g_assert_true(gtk_widget_is_visible(entry));
        g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "");
        g_assert_cmpint(adw_entry_row_get_max_length(ADW_ENTRY_ROW(entry)), ==, 128);
    }
    adw_combo_row_set_selected(format, 0);
    g_assert_true(gtk_widget_is_visible(GTK_WIDGET(margin)));
    click(w, "_Cancel");
    WAIT(!dialog(w));
    g_assert_false(w->picker);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 3);
    ioc_editor_focus(w, 0);
    scope = open_report(w);
    g_assert_cmpuint(g_list_model_get_n_items(adw_combo_row_get_model(scope)), ==, 2);
    adw_combo_row_set_selected(scope, 1);
    ioc_editor_focus(w, 2);
    click(w, "_Export…");
    WAIT(!dialog(w));
    g_assert_false(w->picker);
    IocNotebook *empty = ioc_notebook_new();
    g_assert_true(ioc_notebook_remove(empty, 0));
    ioc_editor_reset(w, empty);
    scope = open_report(w);
    g_assert_cmpuint(g_list_model_get_n_items(adw_combo_row_get_model(scope)), ==, 1);
    gtk_window_destroy(GTK_WINDOW(w));
}

static gboolean report_chooser_available(void)
{
    if (g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        return TRUE;
    g_test_skip("Confirming a chooser needs compositor frame timing on GTK 4.24");
    return FALSE;
}

static void report_picker(void)
{
    if (!report_chooser_available())
        return;
    IocNotebook *book = ioc_notebook_open("tests/fixtures/wave-6.ipynb", NULL);
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(!w->build_source && gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-html", NULL));
    g_autoptr(GtkWindow) cancel = NULL;
    WAIT((cancel = picker(w)));
    gtk_window_close(cancel);
    WAIT(!w->picker);
    g_assert_null(dialog(w));
    g_autofree char *dir = g_dir_make_tmp("iocaste-reports-XXXXXX", NULL);
    for (int show = 0; show <= 1; show++) {
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
        g_assert_cmpint(w->reading, ==, !show);
        const char *action = show ? "win.export-html" : "win.export-html-no-code";
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), action, NULL));
        g_autofree char *path = g_build_filename(dir, show ? "with.html" : "without.html", NULL);
        g_autoptr(GFile) file = g_file_new_for_path(path);
        choose_destination(w, file);
        WAIT(!w->picker);
        g_assert_false(ioc_window_needs_save(w));
        g_assert_cmpint(w->phase, ==, IOC_OFF);
        /* Keep the object alive after closing so we can wait for completion,
         * not just rename, before removing the file under verification. */
        g_autoptr(IocWindow) held = g_object_ref(w);
        if (show)
            gtk_window_destroy(GTK_WINDOW(w));
        WAIT(!g_object_get_data(G_OBJECT(held), "ioc-report-export"));
        if (!show)
            g_assert_null(dialog(w));
        g_assert_true(g_file_query_exists(file, NULL));
        g_autofree char *html = NULL;
        g_assert_true(g_file_get_contents(path, &html, NULL, NULL));
        g_assert_cmpint(strstr(html, "from IPython.display import display") != NULL, ==, show);
        g_assert_nonnull(strstr(html, "data:image/png;base64,"));
        g_assert_nonnull(strstr(html, "Weekly total: 21 mm"));
        g_assert_nonnull(strstr(html, "Sun 23:45"));
        g_assert_nonnull(strstr(html, "script-src 'none'"));
        g_assert_cmpint(g_remove(path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static char *finish_report(IocWindow *w, const char *dir, const char *name, gsize *length)
{
    g_autofree char *path = g_build_filename(dir, name, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(w->picker);
    choose_destination(w, file);
    WAIT(!w->picker && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
    g_assert_null(dialog(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, length, NULL));
    g_assert_cmpint(g_remove(path), ==, 0);
    return contents;
}

/* PDF 1.7 can compress the page dictionary. Observe the actual surface
 * dimensions instead of searching for a textual MediaBox in binary data. */
static gint letter_landscape, pdf_renders;
static char *change_during_pdf;
extern cairo_surface_t *__real_cairo_pdf_surface_create_for_stream(cairo_write_func_t, void *, double, double);

cairo_surface_t *__wrap_cairo_pdf_surface_create_for_stream(cairo_write_func_t write, void *data, double w, double h)
{
    g_atomic_int_inc(&pdf_renders);
    g_atomic_int_set(&letter_landscape, w == 792 && h == 612);
    /* Simulate another writer after destination inspection but before publication. */
    char *path = g_atomic_pointer_exchange(&change_during_pdf, NULL);
    if (path)
        g_assert_true(g_file_set_contents(path, "External edit", -1, NULL));
    return __real_cairo_pdf_surface_create_for_stream(write, data, w, h);
}

static void report_scopes(void)
{
    if (!report_chooser_available())
        return;
    IocWindow *w = report_book();
    g_autofree char *dir = g_dir_make_tmp("iocaste-scopes-XXXXXX", NULL);
    adw_combo_row_set_selected(open_report(w), 1);
    adw_combo_row_set_selected(report_combo(w, "Format"), 1);
    gtk_editable_set_text(GTK_EDITABLE(control(w, ADW_TYPE_ENTRY_ROW, "Title")), "\u2003Étude\u2028β  ");
    gtk_editable_set_text(GTK_EDITABLE(control(w, ADW_TYPE_ENTRY_ROW, "Author")), "  Zoë\u00a0");
    click(w, "_Export…");
    /* A pending buffer edit must be flushed at confirmation, not at dialog creation. */
    w->busy = TRUE;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, 2)));
    gtk_text_buffer_set_text(buffer, "latestSource", -1);
    w->busy = FALSE;
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 2))->str, ==, "left");
    g_autofree char *html = finish_report(w, dir, "selected.html", NULL);
    g_assert_nonnull(strstr(html, "Étude β"));
    g_assert_nonnull(strstr(html, "Zoë"));
    g_assert_null(strstr(html, "\u2003Étude"));
    g_assert_null(strstr(html, "Zoë\u00a0"));
    g_assert_nonnull(strstr(html, "latestSource"));
    g_assert_nonnull(strstr(html, "outside-result"));
    g_assert_nonnull(strstr(html, "left-result"));
    g_assert_nonnull(strstr(html, "right-result"));
    g_assert_null(strstr(html, "gap-result"));
    g_assert_null(strstr(html, "First section"));

    adw_combo_row_set_selected(open_report(w), 2);
    adw_combo_row_set_selected(report_combo(w, "Format"), 1);
    adw_combo_row_set_selected(report_combo(w, "Content"), 2);
    click(w, "_Export…");
    g_autofree char *section = finish_report(w, dir, "section.html", NULL);
    g_assert_nonnull(strstr(section, "left-result"));
    g_assert_nonnull(strstr(section, "gap-result"));
    g_assert_nonnull(strstr(section, "right-result"));
    g_assert_null(strstr(section, "outside-result"));
    g_assert_null(strstr(section, "latestSource"));
    g_assert_null(strstr(section, "First section"));
    g_assert_null(strstr(section, "Zoë"));

    g_atomic_int_set(&letter_landscape, FALSE);
    open_report(w);
    adw_combo_row_set_selected(report_combo(w, "Paper size"), 1);
    adw_switch_row_set_active(ADW_SWITCH_ROW(control(w, ADW_TYPE_SWITCH_ROW, "Landscape")), TRUE);
    adw_spin_row_set_value(ADW_SPIN_ROW(control(w, ADW_TYPE_SPIN_ROW, "Margins (mm)")), 35);
    click(w, "_Export…");
    gsize length;
    g_autofree char *pdf = finish_report(w, dir, "whole.pdf", &length);
    g_assert_true(g_str_has_prefix(pdf, "%PDF-"));
    g_assert_cmpuint(length, >, 6);
    g_assert_cmpmem(pdf + length - 6, 5, "%%EOF", 5);
    g_assert_true(g_atomic_int_get(&letter_landscape));
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Broadway cannot reliably accept GTK's native chooser. Substitute just
 * the async path reply for these tests; all other pickers still use GTK. */
static GFile *report_choice;

void gtk_file_dialog_save(GtkFileDialog *dialog, GtkWindow *parent, GCancellable *cancel,
                          GAsyncReadyCallback callback, gpointer data)
{
    if (!report_choice) {
        G_GNUC_EXTENSION typeof(&gtk_file_dialog_save) save = dlsym(RTLD_NEXT, "gtk_file_dialog_save");
        g_assert_nonnull(save);
        save(dialog, parent, cancel, callback, data);
        return;
    }
    g_assert_true(IOC_IS_WINDOW(parent));
    g_autoptr(GTask) task = g_task_new(dialog, cancel, callback, data);
    g_task_set_source_tag(task, &report_choice);
    g_task_return_pointer(task, g_object_ref(report_choice), g_object_unref);
}

GFile *gtk_file_dialog_save_finish(GtkFileDialog *dialog, GAsyncResult *result, GError **error)
{
    if (g_async_result_is_tagged(result, &report_choice)) {
        g_assert_true(g_task_is_valid(result, dialog));
        return g_task_propagate_pointer(G_TASK(result), error);
    }
    G_GNUC_EXTENSION typeof(&gtk_file_dialog_save_finish) finish = dlsym(RTLD_NEXT, "gtk_file_dialog_save_finish");
    g_assert_nonnull(finish);
    return finish(dialog, result, error);
}

static void submit_pdf(IocWindow *w, GFile *file)
{
    g_atomic_int_set(&pdf_renders, 0);
    report_choice = file;
    click(w, "_Export…");
    report_choice = NULL;
    g_assert_true(w->picker);
}

static void choose_pdf(IocWindow *w, GFile *file, guint scope)
{
    adw_combo_row_set_selected(open_report(w), scope);
    submit_pdf(w, file);
}

static void confirm_pdf(IocWindow *w, GFile *file)
{
    WAIT(!w->picker && (ADW_IS_ALERT_DIALOG(dialog(w)) || !g_object_get_data(G_OBJECT(w), "ioc-report-export")));
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog(w)));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    WAIT(gtk_widget_get_mapped(GTK_WIDGET(alert)));
    g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Replace Existing File?");
    g_assert_false(adw_alert_dialog_get_body_use_markup(alert));
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(alert), g_file_peek_path(file)));
    g_assert_cmpint(g_atomic_int_get(&pdf_renders), ==, 0);
    g_assert_cmpstr(adw_alert_dialog_get_default_response(alert), ==, "cancel");
    g_assert_cmpstr(adw_alert_dialog_get_close_response(alert), ==, "cancel");
    g_assert_cmpint(adw_alert_dialog_get_response_appearance(alert, "replace"), ==, ADW_RESPONSE_DESTRUCTIVE);
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
}

static void slide_pdf(void)
{
    IocWindow *w = report_book();
    guint depth = ioc_slide_settings()->depth;
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.commands", NULL));
    GtkWidget *palette = g_object_get_data(G_OBJECT(w), "command-palette");
    GtkWidget *search = find(palette, GTK_TYPE_SEARCH_ENTRY, NULL);
    gtk_editable_set_text(GTK_EDITABLE(search), "export slides");
    g_signal_emit_by_name(search, "activate");
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpstr(adw_dialog_get_title(dialog(w)), ==, "Export Slides as PDF");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
    g_assert_null(find(GTK_WIDGET(dialog(w)), ADW_TYPE_COMBO_ROW, "Scope"));
    g_assert_null(find(GTK_WIDGET(dialog(w)), ADW_TYPE_COMBO_ROW, "Paper size"));
    AdwComboRow *layout = report_combo(w, "Layout"), *code = report_combo(w, "Code");
    AdwComboRow *grouping = report_combo(w, "Grouping"), *levels = report_combo(w, "Heading levels");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(layout)), ==, "Presentation");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(grouping)), ==, "Auto");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(code)), ==, "Auto");
    g_assert_cmpuint(adw_combo_row_get_selected(levels), ==, depth - 1);
    adw_combo_row_set_selected(layout, 1);
    adw_combo_row_set_selected(grouping, 1);
    adw_combo_row_set_selected(levels, depth % 6);
    adw_combo_row_set_selected(code, 1);
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(layout)), ==, "Handout");
    g_assert_cmpstr(gtk_string_object_get_string(adw_combo_row_get_selected_item(code)), ==, "Show");

    g_autofree char *dir = g_dir_make_tmp("iocaste-slides-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "slides.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(g_file_set_contents(path, "Original", -1, NULL));
    submit_pdf(w, file);
    /* An unselected cell is part of the deck. Freeze its pending edit at
     * chooser acceptance, not when the options open or Replace is clicked. */
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, 3)));
    g_autoptr(GString) tall = g_string_new(NULL);
    for (guint i = 0; i < 150; i++)
        g_string_append(tall, "print(1)\n");
    w->busy = TRUE;
    gtk_text_buffer_set_text(buffer, tall->str, -1);
    w->busy = FALSE;
    confirm_pdf(w, file);
    gtk_text_buffer_set_text(buffer, "gap", -1);
    click(w, "_Replace");
    WAIT(!g_object_get_data(G_OBJECT(w), "ioc-report-export") && ADW_IS_ALERT_DIALOG(dialog(w)) &&
         gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(w));
    g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Could Not Export Slides");
    g_assert_false(adw_alert_dialog_get_body_use_markup(alert));
    g_autofree char *body = g_ascii_strdown(adw_alert_dialog_get_body(alert), -1);
    g_assert_nonnull(strstr(body, "slide"));
    g_assert_nonnull(strstr(body, "cell"));
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "Original");
    adw_dialog_close(dialog(w));
    WAIT(!dialog(w));
    g_assert_cmpuint(ioc_slide_settings()->depth, ==, depth);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-slides", NULL));
    WAIT(dialog(w) && gtk_widget_get_mapped(GTK_WIDGET(dialog(w))));
    g_assert_cmpuint(adw_combo_row_get_selected(report_combo(w, "Code")), ==, 0);
    g_assert_cmpuint(adw_combo_row_get_selected(report_combo(w, "Layout")), ==, 0);
    submit_pdf(w, file);
    confirm_pdf(w, file);
    click(w, "_Replace");
    WAIT(!dialog(w) && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
    g_autofree char *pdf = NULL;
    g_assert_true(g_file_get_contents(path, &pdf, NULL, NULL));
    g_assert_true(g_str_has_prefix(pdf, "%PDF-"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_confirmation(void)
{
    IocWindow *w = report_book();
    g_autofree char *dir = g_dir_make_tmp("iocaste-confirm-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "A <B> & C.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GtkBitset) selected = gtk_bitset_copy(w->selection);
    const char old[] = "%PDF-1.7\nold\0report";
    enum { DECLINE, DISMISS, ACCEPT, BEFORE_REPLACE, DURING_RENDER, NEW_DURING_RENDER, CREATE };
    for (int action = DECLINE; action <= CREATE; action++) {
        if (action < NEW_DURING_RENDER)
            g_assert_true(g_file_set_contents_full(path, old, sizeof old, G_FILE_SET_CONTENTS_NONE, 0600, NULL));
        if (action == DURING_RENDER || action == NEW_DURING_RENDER)
            g_atomic_pointer_set(&change_during_pdf, path);
        choose_pdf(w, file, 1);
        if (action < NEW_DURING_RENDER) {
            confirm_pdf(w, file);
            g_autoptr(GBytes) pending = g_file_load_bytes(file, NULL, NULL, NULL);
            g_assert_cmpmem(g_bytes_get_data(pending, NULL), g_bytes_get_size(pending), old, sizeof old);
            if (action == BEFORE_REPLACE)
                g_assert_true(g_file_set_contents(path, "External edit", -1, NULL));
            if (action == DISMISS)
                adw_dialog_close(dialog(w));
            else
                click(w, action == DECLINE ? "_Cancel" : "_Replace");
        }
        WAIT(!w->picker && !dialog(w) && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
        g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
        g_assert_true(gtk_bitset_equals(w->selection, selected));
        g_assert_null(g_atomic_pointer_get(&change_during_pdf));
        g_autofree char *bytes = NULL;
        gsize size;
        g_assert_true(g_file_get_contents(path, &bytes, &size, NULL));
        if (action == DECLINE || action == DISMISS) {
            g_assert_cmpint(g_atomic_int_get(&pdf_renders), ==, 0);
            g_assert_cmpmem(bytes, size, old, sizeof old);
        } else if (action == ACCEPT || action == CREATE) {
            g_assert_cmpint(g_atomic_int_get(&pdf_renders), ==, 1);
            g_assert_cmpuint(size, >, sizeof old);
            g_assert_cmpmem(bytes, 5, "%PDF-", 5);
            g_assert_cmpmem(bytes + size - 6, 5, "%%EOF", 5);
        } else {
            g_assert_cmpmem(bytes, size, "External edit", strlen("External edit"));
        }
        g_assert_cmpint(g_remove(path), ==, 0);
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Save is re-enabled after chooser delivery and capture but before dispatch. */
static void race_chooser(GAction *save, GParamSpec *spec, const char *path)
{
    (void)spec;
    if (g_action_get_enabled(save))
        g_assert_true(g_file_set_contents_full(path, "New arrival", -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL));
}

static void pdf_chooser_race(void)
{
    IocWindow *w = report_book();
    g_autofree char *dir = g_dir_make_tmp("iocaste-arrival-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "report.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    GAction *save = g_action_map_lookup_action(G_ACTION_MAP(w), "save");
    for (int existing = 0; existing <= 1; existing++) {
        if (existing)
            g_assert_true(g_file_set_contents(path, "Original", -1, NULL));
        choose_pdf(w, file, 0);
        g_assert_cmpint(g_file_query_exists(file, NULL), ==, existing);
        gulong handler = g_signal_connect(save, "notify::enabled", G_CALLBACK(race_chooser), path);
        WAIT(!w->picker);
        g_signal_handler_disconnect(save, handler);
        confirm_pdf(w, file);
        g_autofree char *size = g_format_size(strlen("New arrival"));
        g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(w))), size));
        click(w, "_Cancel");
        WAIT(!dialog(w) && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
        g_autofree char *contents = NULL;
        g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
        g_assert_cmpstr(contents, ==, "New arrival");
        g_assert_cmpint(g_remove(path), ==, 0);
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void pdf_pending(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-pending-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "report.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(g_file_set_contents_full(path, "Original", -1, G_FILE_SET_CONTENTS_NONE, 0600, NULL));
    enum { CANCEL, CLOSE_CHECK, CLOSE_PROMPT, SELECTION, SECTION, RESET, CLOSE_WRITING };
    for (int action = CANCEL; action <= CLOSE_WRITING; action++) {
        g_autoptr(IocWindow) w = g_object_ref(report_book());
        choose_pdf(w, file, action == SECTION ? 2 : 1);
        WAIT(!w->picker);
        AdwToast *progress = g_object_get_data(G_OBJECT(w), "ioc-report-export");
        g_assert_nonnull(progress);
        if (action == CANCEL) {
            g_signal_emit_by_name(progress, "button-clicked");
            WAIT(find(GTK_WIDGET(w->overlay), GTK_TYPE_LABEL, "Report export cancelled"));
            g_assert_null(dialog(w));
            g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
        } else if (action != CLOSE_CHECK) {
            confirm_pdf(w, file);
            if (action == SELECTION) {
                g_autoptr(GtkBitset) changed = gtk_bitset_copy(w->selection);
                gtk_bitset_remove(changed, 2);
                gtk_bitset_add(changed, 3);
                ioc_editor_select_set(w, changed, 0, 4);
            } else if (action == SECTION) {
                g_assert_true(ioc_cell_set_source(ioc_notebook_cell(w->book, 5), "Not a heading", -1, NULL));
            } else if (action == RESET) {
                ioc_editor_reset(w, ioc_notebook_snapshot(w->book));
            }
            if (action != CLOSE_PROMPT) {
                click(w, "_Replace");
                if (action == CLOSE_WRITING)
                    g_assert_nonnull(g_object_get_data(G_OBJECT(w), "ioc-report-export"));
                else
                    WAIT(find(GTK_WIDGET(w->overlay), GTK_TYPE_LABEL, "Notebook or selection changed. Export the report again."));
            }
        }
        gtk_window_destroy(GTK_WINDOW(w));
        WAIT(!g_object_get_data(G_OBJECT(w), "ioc-report-export"));
        g_autofree char *contents = NULL;
        g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
        if (action == CLOSE_WRITING)
            g_assert_true(g_str_has_prefix(contents, "%PDF-"));
        else {
            g_assert_cmpint(g_atomic_int_get(&pdf_renders), ==, 0);
            g_assert_cmpstr(contents, ==, "Original");
        }
    }
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static GtkWidget *replace_button(GtkWindow *picker_window, const char *label)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) prompt = g_list_model_get_item(windows, i);
        if (gtk_window_get_transient_for(prompt) == picker_window && gtk_widget_get_mapped(GTK_WIDGET(prompt))) {
            GtkWidget *text = find(GTK_WIDGET(prompt), GTK_TYPE_LABEL, label);
            if (text)
                return gtk_widget_get_ancestor(text, GTK_TYPE_BUTTON);
        }
    }
    return NULL;
}

static void report_replace_pdf(void)
{
    if (!report_chooser_available())
        return;
    IocWindow *w = report_book();
    g_autofree char *dir = g_dir_make_tmp("iocaste-replace-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "report.pdf", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    const char old[] = "%PDF-1.7\nold\0report";
    g_assert_true(g_file_set_contents_full(path, old, sizeof old, G_FILE_SET_CONTENTS_NONE, 0600, NULL));
    enum { CANCEL, REPLACE, CHANGED, APPEARED };
    for (int action = CANCEL; action <= APPEARED; action++) {
        g_atomic_int_set(&pdf_renders, 0);
        if (action == APPEARED)
            g_assert_cmpint(g_remove(path), ==, 0);
        if (action == CHANGED || action == APPEARED)
            g_atomic_pointer_set(&change_during_pdf, path);
        open_report(w);
        click(w, "_Export…");
        g_autoptr(GtkWindow) p = submit_destination(w, file);
        if (action != APPEARED) {
            GtkWidget *response = NULL;
            WAIT((response = replace_button(p, action == CANCEL ? "Cancel" : "Replace")));
            g_assert_true(w->picker);
            g_signal_emit_by_name(response, "clicked");
            if (action == CANCEL) {
                WAIT(!replace_button(p, "Cancel"));
                gtk_window_close(p);
            } else {
                confirm_pdf(w, file);
                click(w, "_Replace");
            }
        }
        WAIT(!w->picker && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
        g_autofree char *bytes = NULL;
        gsize size;
        g_assert_true(g_file_get_contents(path, &bytes, &size, NULL));
        if (action == CANCEL) {
            g_assert_cmpmem(bytes, size, old, sizeof old);
        } else if (action == REPLACE) {
            g_assert_cmpuint(size, >, sizeof old);
            g_assert_cmpmem(bytes, 5, "%PDF-", 5);
            g_assert_cmpmem(bytes + size - 6, 5, "%%EOF", 5);
        } else {
            g_assert_null(g_atomic_pointer_get(&change_during_pdf));
            g_assert_cmpstr(bytes, ==, "External edit");
        }
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void stale_report(void)
{
    if (!report_chooser_available())
        return;
    IocWindow *w = report_book();
    g_autofree char *dir = g_dir_make_tmp("iocaste-stale-report-XXXXXX", NULL);
    g_autoptr(GFile) file = g_file_new_build_filename(dir, "stale.html", NULL);
    const guint scopes[] = { 1, 2, 1, 0 };
    for (guint i = 0; i < G_N_ELEMENTS(scopes); i++) {
        adw_combo_row_set_selected(open_report(w), scopes[i]);
        adw_combo_row_set_selected(report_combo(w, "Format"), 1);
        click(w, "_Export…");
        if (i == 0) {
            /* Same count, bounding span, anchor and active cell. */
            g_autoptr(GtkBitset) changed = gtk_bitset_copy(w->selection);
            gtk_bitset_remove(changed, 2);
            gtk_bitset_add(changed, 3);
            ioc_editor_select_set(w, changed, 0, 4);
        } else if (i == 1) {
            g_assert_true(ioc_cell_set_source(ioc_notebook_cell(w->book, 5), "No heading", -1, NULL));
        } else if (i == 2) {
            /* Same indices, but a different cell at one of them. */
            g_autoptr(GtkBitset) same = gtk_bitset_copy(w->selection);
            g_assert_true(ioc_notebook_move(w->book, 2, 3));
            ioc_editor_reorder(w, 2, 3);
            ioc_editor_select_set(w, same, 0, 4);
        } else {
            IocNotebook *replacement = ioc_notebook_snapshot(w->book);
            ioc_editor_reset(w, replacement);
        }
        choose_destination(w, file);
        WAIT(!w->picker);
        g_assert_null(g_object_get_data(G_OBJECT(w), "ioc-report-export"));
        g_assert_false(g_file_query_exists(file, NULL));
        g_assert_null(dialog(w));
    }
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void cancel_on_ready(GAction *save, GParamSpec *spec, IocWindow *w)
{
    (void)spec;
    if (!g_action_get_enabled(save))
        return;
    AdwToast *progress = g_object_get_data(G_OBJECT(w), "ioc-report-export");
    g_assert_nonnull(progress);
    g_assert_cmpstr(adw_toast_get_button_label(progress), ==, "Cancel");
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-html-no-code"));
    g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-slides"));
    g_signal_emit_by_name(progress, "button-clicked");
}

static void report_cancel(void)
{
    if (!report_chooser_available())
        return;
    g_autofree char *dir = g_dir_make_tmp("iocaste-cancel-report-XXXXXX", NULL);
    g_autoptr(GFile) file = g_file_new_build_filename(dir, "result.html", NULL);
    IocWindow *w = report_book();
    /* Save becomes available again after capture but before worker dispatch. */
    GAction *save = g_action_map_lookup_action(G_ACTION_MAP(w), "save");
    gulong handler = g_signal_connect(save, "notify::enabled", G_CALLBACK(cancel_on_ready), w);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-html", NULL));
    choose_destination(w, file);
    WAIT(!w->picker && !g_object_get_data(G_OBJECT(w), "ioc-report-export"));
    g_signal_handler_disconnect(save, handler);
    g_assert_false(g_file_query_exists(file, NULL));
    WAIT(find(GTK_WIDGET(w->overlay), GTK_TYPE_LABEL, "Report export cancelled"));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.export-html", NULL));
    choose_destination(w, file);
    WAIT(!w->picker);
    AdwToast *progress = g_object_get_data(G_OBJECT(w), "ioc-report-export");
    g_assert_nonnull(progress);
    /* Hold main-context delivery until rename, then cancel before propagation. */
    gint64 deadline = g_get_monotonic_time() + 8 * G_TIME_SPAN_SECOND;
    while (!g_file_query_exists(file, NULL) && g_get_monotonic_time() < deadline)
        g_usleep(500);
    g_assert_true(g_file_query_exists(file, NULL));
    g_signal_emit_by_name(progress, "button-clicked");
    WAIT(find(GTK_WIDGET(w->overlay), GTK_TYPE_LABEL, "HTML report exported"));
    g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(w), "export-report"));
    g_assert_null(dialog(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_true(g_file_delete(file, NULL, NULL));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void save_picker(void)
{
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_test_skip("Confirming a chooser needs compositor frame timing on GTK 4.24");
        return;
    }
    g_autoptr(IocNotebook) fixture = ioc_notebook_open("tests/fixtures/three-results.ipynb", NULL);
    yyjson_val *first = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(fixture, 0)));
    const char *png = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(first, "data"), "image/png"));
    const char *gif = "R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==";
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"image/png\":[\"%.17s\",\"\\n%s\"],\"image/gif\":\"%s\",\"text/plain\":\"a plot\"}}]", png, png + 17, gif);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    g_autofree char *dir = g_dir_make_tmp("iocaste-output-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "result.png", NULL);
    g_autofree char *txt = g_build_filename(dir, "result.txt", NULL);
    select_format(drop, "PNG");
    gsize len;
    g_autofree guint8 *bytes = g_base64_decode(png, &len);
    save_as(w, path, bytes, len);
    select_format(drop, "Plain Text");
    save_as(w, txt, "a plot", 6);
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void media_candidates(void)
{
    const char json[] = "[{\"text/plain\":\"plot\",\"image/png\\u0000extra\":\"x\"},"
        "{\"image/png\":[\"\",\"\"],\"image/jpeg\":[null]},"
        "{\"image/svg+xml\":[],\"image/gif\":[\"R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==\",\"\\u0000tail\"]},"
        "{\"text/latex\":\"x\"}]";
    yyjson_doc *doc = yyjson_read(json, sizeof json - 1, 0);
    g_assert_nonnull(doc);
    yyjson_val *bundles = yyjson_doc_get_root(doc);
    IocBlock block = { .data = yyjson_arr_get(bundles, 0), .text = "plot λ" };
    g_assert_null(ioc_image_result(&block, NULL, NULL, IOC_IMAGE_RESULT));
    g_assert_null(ioc_image_new(yyjson_arr_get(bundles, 3), NULL, "alt", IOC_IMAGE_ATTACHMENT));

    block.data = yyjson_arr_get(bundles, 1);
    g_assert_null(ioc_image_selected(&block, "image/gif"));
    g_assert_null(ioc_image_bytes(block.data, "image/png"));
    g_autoptr(GtkWidget) rejected = g_object_ref_sink(ioc_image_result(&block, NULL, NULL, IOC_IMAGE_RESULT));
    g_assert_false(ioc_result_pending(rejected));
    g_assert_nonnull(find(rejected, GTK_TYPE_LABEL, block.text));

    block.data = yyjson_arr_get(bundles, 2);
    g_assert_null(ioc_image_bytes(block.data, "image/gif"));
    g_autoptr(GtkWidget) failed = g_object_ref_sink(ioc_image_result(&block, NULL, NULL, IOC_IMAGE_RESULT));
    g_assert_true(ioc_result_pending(failed));
    yyjson_doc_free(doc);
    WAIT(!ioc_result_pending(failed));
    g_assert_nonnull(find(failed, GTK_TYPE_LABEL, block.text));
}

static void images(void)
{
    const char *jpeg = "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgICAgMCAgIDAwMDBAYEBAQEBAgGBgUGCQgKCgkICQkKDA8M"
        "CgsOCwkJDRENDg8QEBEQCgwSExIQEw8QEBD/2wBDAQMDAwQDBAgEBAgQCwkLEBAQEBAQEBAQEBAQEBAQEBAQE"
        "BAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBD/wAARCAAFAAcDAREAAhEBAxEB/8QAFAABAAAAAAAA"
        "AAAAAAAAAAAACP/EABQQAQAAAAAAAAAAAAAAAAAAAAD/xAAVAQEBAAAAAAAAAAAAAAAAAAAHCP/EABQRAQAA"
        "AAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/ABucFIP/2Q==";
    g_autofree char *outputs = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{"
        "\"image/gif\":\"R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==\",\"text/plain\":\"plot\","
        "\"image/jpeg\":[\"%.15s\",\"\\n%s\"]}}]", jpeg, jpeg + 15);
    IocWindow *w = open_book(outputs);
    GtkDropDown *drop = options(w, 1);
    select_format(drop, "JPEG");
    g_assert_true(gtk_widget_get_sensitive(button(w, "Save As…")));
    yyjson_val *output = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(w->book, 0)));
    yyjson_val *data = yyjson_obj_get(output, "data");
    g_assert_null(ioc_image_bytes(data, "image/svg+xml"));
    g_autoptr(GBytes) bytes = ioc_image_bytes(data, "image/jpeg");
    g_assert_nonnull(bytes);
    g_autofree char *dir = g_dir_make_tmp("iocaste-images-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "result.jpeg", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_assert_true(ioc_presentation_write(file, "image/jpeg", bytes, NULL));
    g_autofree char *saved = NULL;
    gsize len;
    g_assert_true(g_file_get_contents(path, &saved, &len, NULL));
    g_autofree char *same = g_base64_encode((guint8 *)saved, len);
    g_assert_cmpstr(same, ==, jpeg);
    g_assert_cmpint(g_remove(path), ==, 0);
    click(w, "Show Inline");
    WAIT(!dialog(w));
    GtkWidget *slot = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(slot));
    GtkWidget *child = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_true(GTK_IS_PICTURE(child));
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(gtk_picture_get_paintable(GTK_PICTURE(child))), ==, 7);
    select_format(options(w, 1), "GIF");
    click(w, "Show Inline");
    WAIT(!dialog(w));
    slot = gtk_widget_get_first_child(box(w));
    WAIT(!ioc_result_pending(slot));
    child = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_true(GTK_IS_PICTURE(child));
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(gtk_picture_get_paintable(GTK_PICTURE(child))), ==, 1);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void create_only(void)
{
    g_autofree char *dir = g_dir_make_tmp("iocaste-create-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "output.txt", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GBytes) bytes = g_bytes_new_static("saved", 5);
    g_autoptr(GBytes) more = g_bytes_new_static("changed", 7);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_presentation_write(file, "image/jpeg", bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(ioc_presentation_write(file, "text/html", bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_true(ioc_presentation_write(file, NULL, bytes, NULL));
    g_assert_false(ioc_presentation_write(file, "text/plain", more, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "saved");
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(symlink("missing.txt", path), ==, 0);
    g_assert_false(ioc_presentation_write(file, NULL, bytes, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_assert_true(g_file_test(path, G_FILE_TEST_IS_SYMLINK));
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void stale_picker(void)
{
    IocWindow *w = open_book(mixed);
    options(w, 1);
    click(w, "Save As…");
    g_autoptr(GtkWindow) p = NULL;
    WAIT((p = picker(w)));
    ioc_editor_reset(w, ioc_notebook_new());
    ioc_presentation_update(w, FALSE);
    WAIT(!dialog(w) && !gtk_widget_get_mapped(GTK_WIDGET(p)));
    g_assert_false(enabled(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_log_set_writer_func(broadway_log, NULL, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/presentation/reader", reader);
    g_test_add_func("/presentation/reader-find", reader_find);
    g_test_add_func("/presentation/reader-formats", reader_formats);
    g_test_add_func("/presentation/reader-wave", reader_wave);
    g_test_add_func("/presentation/reader-limits", reader_limits);
    g_test_add_func("/presentation/saved-error", saved_error);
    g_test_add_func("/presentation/committed-error", committed_error);
    g_test_add_func("/presentation/error-targets", error_targets);
    g_test_add_func("/presentation/switching", switching);
    g_test_add_func("/presentation/tables", tables);
    g_test_add_func("/presentation/table-search", table_search);
    g_test_add_func("/presentation/producers", producers);
    g_test_add_func("/presentation/html", html);
    g_test_add_func("/presentation/html-fallback", html_fallback);
    g_test_add_func("/presentation/html-styles", html_styles);
    g_test_add_func("/presentation/html-replacement", html_replacement);
    g_test_add_func("/presentation/snapshot", snapshot);
    g_test_add_func("/presentation/table-size", table_size);
    g_test_add_func("/presentation/large-bundle", large_bundle);
    g_test_add_func("/presentation/plot", plot);
    g_test_add_func("/presentation/replacements", replacements);
    g_test_add_func("/presentation/limits", limits);
    g_test_add_func("/presentation/media-candidates", media_candidates);
    g_test_add_func("/presentation/images", images);
    g_test_add_func("/presentation/save-picker", save_picker);
    g_test_add_func("/presentation/report-dialog", report_dialog);
    g_test_add_func("/presentation/slide-pdf", slide_pdf);
    g_test_add_func("/presentation/report-picker", report_picker);
    g_test_add_func("/presentation/report-scopes", report_scopes);
    g_test_add_func("/presentation/report-replace-pdf", report_replace_pdf);
    g_test_add_func("/presentation/pdf-confirmation", pdf_confirmation);
    g_test_add_func("/presentation/pdf-chooser-race", pdf_chooser_race);
    g_test_add_func("/presentation/pdf-pending", pdf_pending);
    g_test_add_func("/presentation/stale-report", stale_report);
    g_test_add_func("/presentation/report-cancel", report_cancel);
    g_test_add_func("/presentation/create-only", create_only);
    g_test_add_func("/presentation/stale-picker", stale_picker);
    return g_test_run();
}
