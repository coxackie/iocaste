/* Offline N0 replay. Cell numbers here are one-based, as in the toolbar. */
#include "window.h"
#include "nbjson.h"
#include <gtksourceview/gtksource.h>

#include <glib/gstdio.h>
#include <string.h>

static const char edited[] = "max(levels) - min(levels)  # checked";
static IocWindow *w;
static GString *trace;
static guint steps, total, commands, clicks;

#define WAIT(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s at cell %u after %s", #condition, w->selected + 1, trace->str); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

/* One command, button click, entry fill, entry activation or edit attempt;
 * not physical keystrokes. Don't count setup, assertions or disk reload. */
static void step(const char *name)
{
    if (steps++)
        g_string_append(trace, ", ");
    g_string_append(trace, name);
}

static AdwDialog *dialog(void)
{
    return adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
}

static void report(const char *task)
{
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_null(dialog());
    g_print("%s: %u step%s (%s) → %s\n", task, steps, steps == 1 ? "" : "s", trace->str,
            gtk_label_get_text(w->position));
    total += steps;
    g_string_truncate(trace, 0);
    steps = 0;
}

static gboolean enabled(const char *name)
{
    g_assert_true(g_action_group_has_action(G_ACTION_GROUP(w), name));
    return g_action_group_get_action_enabled(G_ACTION_GROUP(w), name);
}

static void action(const char *name)
{
    if (!enabled(name))
        g_error("win.%s disabled at cell %u after %s", name, w->selected + 1, trace->str);
    step(name);
    commands++;
    g_action_group_activate_action(G_ACTION_GROUP(w), name, NULL);
}

/* Resolve these commands from the current mode's Cell Actions menu. */
static void cell_menu(const char *name)
{
    GMenuModel *menu = gtk_menu_button_get_menu_model(w->cell_menu);
    for (int i = 0; i < g_menu_model_get_n_items(menu); i++) {
        g_autofree char *item = NULL;
        if (g_menu_model_get_item_attribute(menu, i, G_MENU_ATTRIBUTE_ACTION, "s", &item) &&
            g_str_has_prefix(item, "win.") && g_str_equal(item + 4, name)) {
            action(name);
            return;
        }
    }
    g_error("Missing Cell Actions item: win.%s", name);
}

static GtkWidget *button(GtkWidget *root, const char *name)
{
    if (GTK_IS_BUTTON(root) && (!g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name) ||
                                !g_strcmp0(gtk_button_get_icon_name(GTK_BUTTON(root)), name)))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = button(c, name);
        if (found)
            return found;
    }
    return NULL;
}

static void click(GtkWidget *root, const char *name)
{
    g_assert_nonnull(name);
    GtkWidget *b = button(root, name);
    if (!b || !gtk_widget_is_visible(b) || !gtk_widget_is_sensitive(b))
        g_error("Button '%s' unavailable at cell %u", name, w->selected + 1);
    step(name);
    clicks++;
    g_signal_emit_by_name(b, "clicked");
}

static GtkWidget *card(guint n)
{
    g_assert_cmpuint(n, <=, w->rows->len);
    return g_ptr_array_index(w->rows, n - 1);
}

static GtkWidget *part(guint n, const char *key)
{
    GtkWidget *widget = g_object_get_data(G_OBJECT(card(n)), key);
    g_assert_nonnull(widget);
    return widget;
}

static void focused(guint n)
{
    g_assert_cmpuint(w->selected + 1, ==, n);
    g_assert_true(gtk_widget_is_visible(card(n)));
    g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), card(n)));
}

static void stream(guint n, const char *text)
{
    GtkWidget *label = gtk_widget_get_first_child(part(n, "output"));
    g_assert_true(GTK_IS_LABEL(label));
    g_assert_true(gtk_widget_is_visible(label));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, text);
    yyjson_val *out = yyjson_arr_get_first(ioc_cell_outputs(ioc_notebook_cell(w->book, n - 1)));
    g_assert_true(yyjson_equals_str(yyjson_obj_get(out, "text"), text));
}

static GtkWidget *entry(GType type, const char *text)
{
    GtkWidget *input = gtk_widget_get_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), type);
    g_assert_nonnull(input);
    step(text);
    gtk_editable_set_text(GTK_EDITABLE(input), text);
    return input;
}

static void heading(const char *title, guint n)
{
    action("outline");
    GtkWidget *search = entry(GTK_TYPE_SEARCH_ENTRY, title);
    GtkWidget *popup = gtk_widget_get_ancestor(search, GTK_TYPE_POPOVER);
    step("Enter");
    g_signal_emit_by_name(search, "activate");
    WAIT(!gtk_widget_get_mapped(popup));
    focused(n);
    report(title);
}

static void station(void)
{
    focused(1);
    heading("Station 08", 79);
    action("outline");
    GtkWidget *popup = gtk_widget_get_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), GTK_TYPE_POPOVER);
    g_assert_nonnull(popup);
    click(popup, "Fold Section");
    WAIT(!gtk_widget_get_mapped(popup) && !w->build_source);
    g_assert_cmpuint(w->rows->len, ==, 100);
    focused(79);
    for (guint n = 80; n <= 89; n++)
        g_assert_false(gtk_widget_get_visible(card(n)));
    report("Fold ten cells");
    action("next");
    focused(90);
    action("previous");
    focused(79);
    g_assert_false(gtk_widget_get_visible(card(87)));
    report("Cross fold and return");

    action("find");
    GtkWidget *query = entry(GTK_TYPE_ENTRY, "S08 peak: 77 cm");
    GtkWidget *bar = gtk_widget_get_parent(gtk_widget_get_parent(query));
    GtkLabel *count = GTK_LABEL(gtk_widget_get_next_sibling(query));
    GtkToggleButton *outputs = GTK_TOGGLE_BUTTON(button(bar, "Outputs"));
    if (!w->reading)
        g_assert_false(gtk_toggle_button_get_active(outputs));
    if (!gtk_toggle_button_get_active(outputs)) {
        WAIT(g_str_equal(gtk_label_get_text(count), "0 matches"));
        click(bar, "Outputs");
    }
    WAIT(g_str_equal(gtk_label_get_text(count), "1 match"));
    action("find-next");
    g_assert_cmpstr(gtk_label_get_text(count), ==, "1 / 1");
    g_assert_cmpuint(w->selected + 1, ==, 87);
    GtkWidget *context = gtk_widget_get_last_child(bar);
    g_assert_true(gtk_widget_is_visible(context));
    const char *match = gtk_label_get_text(GTK_LABEL(context));
    g_assert_nonnull(strstr(match, "Cell 87 · Output block 1"));
    g_assert_nonnull(strstr(match, "read-only"));
    g_assert_nonnull(strstr(match, "S08 peak: 77 cm"));
    stream(87, "S08 peak: 77 cm\n");
    report("Find committed peak through fold");
    if (w->reading) {
        g_assert_false(enabled("replace"));
    } else {
        action("replace");
        g_assert_true(gtk_widget_is_visible(button(bar, "Replace")));
        g_assert_false(gtk_widget_is_sensitive(button(bar, "Replace")));
        g_assert_false(gtk_widget_is_sensitive(button(bar, "Replace All")));
    }
    click(bar, "window-close-symbolic");
    focused(87);
    g_assert_false(ioc_window_needs_save(w));
    report("Check read-only search and close");
}

static void check_source(guint n, const char *expected)
{
    g_autofree char *text = NULL;
    g_object_get(gtk_text_view_get_buffer(GTK_TEXT_VIEW(part(n, "input"))), "text", &text, NULL);
    g_assert_cmpstr(text, ==, expected);
}

static void group(yyjson_val *cells, guint shift)
{
    static const guint order[][5] = {{82, 83, 84, 85, 86}, {85, 82, 83, 84, 86}, {85, 86, 82, 83, 84}};
    g_assert_cmpuint(w->anchor + 1, ==, 82 + shift);
    focused(84 + shift);
    g_autofree char *json = ioc_notebook_serialize(w->book, NULL);
    g_assert_nonnull(json);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    yyjson_val *actual = yyjson_obj_get(yyjson_doc_get_root(doc), "cells");
    for (guint i = 0; i < 5; i++) {
        guint original = order[shift][i];
        yyjson_val *expected = yyjson_arr_get(cells, original - 1);
        if (!yyjson_equals(yyjson_arr_get(actual, 81 + i), expected))
            g_error("Expected intact cell %u at %u after %s", original, 82 + i, trace->str);
        check_source(82 + i, yyjson_get_str(yyjson_obj_get(expected, "source")));
        GtkWidget *row = gtk_widget_get_parent(card(82 + i));
        g_assert_true(gtk_widget_get_prev_sibling(row) == gtk_widget_get_parent(card(81 + i)));
    }
}

static void edit_cells(yyjson_val *cells)
{
    for (int i = 0; i < 5; i++)
        action("previous");
    focused(82);
    report("Position from 87");
    action("extend-down");
    action("extend-down");
    group(cells, 0);
    report("Select 82–84");
    cell_menu("move-down");
    group(cells, 1);
    cell_menu("move-down");
    group(cells, 2);
    report("Move past 85–86");
    action("undo-cells");
    group(cells, 1);
    action("undo-cells");
    group(cells, 0);
    g_assert_false(ioc_window_needs_save(w));
    report("Undo both moves");

    action("next");
    focused(85);
    cell_menu("delete");
    WAIT(dialog());
    click(GTK_WIDGET(dialog()), adw_alert_dialog_get_response_label(ADW_ALERT_DIALOG(dialog()), "delete"));
    WAIT(!dialog());
    g_assert_cmpuint(ioc_notebook_count(w->book), ==, 99);
    focused(85);
    g_assert_cmpstr(ioc_cell_id(ioc_notebook_cell(w->book, 84)), ==, "weekly-086");
    GtkTextView *view = GTK_TEXT_VIEW(part(85, "input"));
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(view)));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    step("append to 86");
    g_assert_true(gtk_text_buffer_insert_interactive(buffer, &end, "  # checked", -1, gtk_text_view_get_editable(view)));
    action("undo-cells");
    focused(85);
    g_assert_cmpuint(ioc_notebook_count(w->book), ==, 100);
    g_assert_true(buffer == gtk_text_view_get_buffer(GTK_TEXT_VIEW(part(86, "input"))));
    g_assert_true(gtk_text_buffer_get_can_undo(buffer));
    g_assert_cmpstr(ioc_cell_source(ioc_notebook_cell(w->book, 85))->str, ==, edited);
    g_assert_true(yyjson_set_str(yyjson_obj_get(yyjson_arr_get(cells, 85), "source"), edited));
    g_assert_true(ioc_window_needs_save(w));
    report("Delete plot, edit neighbor and undo deletion");
}

static void restricted(void)
{
    guint64 revision = ioc_notebook_revision(w->book);
    heading("Station 02", 13);
    action("next");
    focused(14);
    GtkWidget *input = part(14, "input");
    g_assert_false(gtk_widget_is_visible(input));
    click(card(14), "Show Source");
    g_assert_true(gtk_widget_is_focus(input));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
    g_assert_false(enabled("delete"));
    g_assert_false(enabled("cut-cells"));
    step("attempt insert");
    g_signal_emit_by_name(input, "insert-at-cursor", "x");
    check_source(14, ioc_cell_source(ioc_notebook_cell(w->book, 13))->str);
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    report("14: locked source and deletion");
    for (int i = 0; i < 7; i++)
        action("next");
    focused(21);
    g_assert_false(gtk_widget_is_visible(part(21, "output")));
    click(card(21), "Show Outputs");
    stream(21, "S02 peak: 47 cm\n");
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    report("21: reveal hidden output");
}

static void go_to(guint n)
{
    action("go-cell");
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog());
    GtkWidget *field = adw_alert_dialog_get_extra_child(alert);
    WAIT(gtk_widget_get_mapped(field) && gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(w)), field));
    const char *invalid[] = { "0", "101", "8e0", "-1", "", "2.5" };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        gtk_editable_set_text(GTK_EDITABLE(field), invalid[i]);
        g_assert_false(adw_alert_dialog_get_response_enabled(alert, "go"));
    }
    g_autofree char *number = g_strdup_printf("%u", n);
    gtk_editable_set_text(GTK_EDITABLE(field), number);
    g_assert_true(adw_alert_dialog_get_response_enabled(alert, "go"));
    g_signal_emit_by_name(gtk_editable_get_delegate(GTK_EDITABLE(field)), "activate");
    WAIT(!dialog() && w->selected + 1 == n);
    focused(n);
}

static void locations_and_outputs(void)
{
    guint64 revision = ioc_notebook_revision(w->book);
    g_assert_true(enabled("export-html") && enabled("export-html-no-code"));
    g_assert_false(enabled("go-running") || enabled("go-failed") || enabled("history"));
    action("go-edit");
    focused(86);
    go_to(87);
    action("go-back");
    focused(86);
    action("go-back");
    focused(21);
    action("line-numbers");
    g_assert_true(gtk_source_view_get_show_line_numbers(GTK_SOURCE_VIEW(part(21, "input"))));
    cell_menu("toggle-outputs");
    g_assert_false(gtk_widget_is_visible(part(21, "output")));
    cell_menu("output-options");
    g_assert_cmpstr(adw_dialog_get_title(dialog()), ==, "Output Options");
    adw_dialog_close(dialog());
    WAIT(!dialog());
    action("reading");
    g_assert_true(enabled("export-html") && enabled("export-html-no-code"));
    cell_menu("toggle-outputs");
    stream(21, "S02 peak: 47 cm\n");
    go_to(87);
    cell_menu("toggle-outputs");
    g_assert_false(gtk_widget_is_visible(part(87, "output")));
    action("reading");
    stream(87, "S08 peak: 77 cm\n");
    g_assert_false(gtk_widget_is_visible(part(21, "output")));
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    report("Jump, back, last edit and reversible presentation in both modes");
}

/* Like test-residency, keep Broadway's fatal-criticals policy: viewerless
 * Broadway can warn about duplicate frame timings between interactions. */
int main(void)
{
    g_autoptr(GSubprocess) generator = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE, NULL,
        "python3", "-B", "tests/stations.py", NULL);
    g_assert_nonnull(generator);
    g_autofree char *json = NULL;
    g_assert_true(g_subprocess_communicate_utf8(generator, NULL, NULL, &json, NULL, NULL));
    g_assert_true(g_subprocess_get_successful(generator));
    g_autoptr(yyjson_doc) expected = yyjson_read(json, strlen(json), 0);
    g_autofree char *dir = g_dir_make_tmp("iocaste-workflow-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "stations.ipynb", NULL);
    g_assert_true(g_file_set_contents(path, json, -1, NULL));
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(AdwApplication) app = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    trace = g_string_new(NULL);
    w = ioc_window_new(GTK_APPLICATION(app), file);
    WAIT(!w->busy && gtk_widget_get_mapped(GTK_WIDGET(w)));
    g_assert_cmpstr(ioc_notebook_path(w->book), ==, path);
    g_assert_false(w->reading);
    station();
    edit_cells(yyjson_obj_get(yyjson_doc_get_root(expected), "cells"));
    restricted();
    locations_and_outputs();
    action("save");
    WAIT(!w->busy);
    g_assert_false(ioc_window_needs_save(w));
    report("Save");

    /* win.open on a named notebook opens another window. Reload the actual
     * disk file through the same reader and editor reset in this window. */
    IocNotebook *book = ioc_notebook_open(path, NULL);
    g_assert_nonnull(book);
    ioc_editor_reset(w, book);
    g_autoptr(yyjson_doc) actual = yyjson_read_file(path, 0, NULL, NULL);
    g_assert_nonnull(actual);
    g_assert_true(yyjson_equals(yyjson_doc_get_root(expected), yyjson_doc_get_root(actual)));
    g_assert_false(enabled("undo-cells"));
    g_assert_false(enabled("go-back") || enabled("go-edit"));
    g_print("Reopened: entire JSON matches generator except source 86\n");
    action("reading");
    g_assert_true(w->reading);
    g_assert_false(enabled("delete"));
    g_assert_false(enabled("run"));
    report("Enter Reading Mode");
    station();
    check_source(86, edited);
    GtkWidget *input = part(87, "input");
    g_assert_false(gtk_widget_is_visible(input));
    cell_menu("toggle-source");
    g_assert_true(gtk_widget_is_focus(input));
    g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
    click(w->exit_reading, "Exit Reading Mode");
    focused(87);
    g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(input)));
    report("Reveal read-only code and return to editing");
    restricted();
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
    g_string_free(trace, TRUE);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_print("ok /workflow/stations (%u steps: %u direct actions, %u clicks, %u entry/edit steps)\n",
            total, commands, clicks, total - commands - clicks);
    return 0;
}
