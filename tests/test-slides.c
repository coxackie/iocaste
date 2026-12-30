#include "window.h"
#include "broadway.h"
#include "gui-wait.h"

#include <string.h>

static GtkApplication *app;
#define WAIT(condition) GUI_WAIT(condition, 8, #condition)

static IocWindow *open_book(IocNotebook *book)
{
    g_assert_nonnull(book);
    IocWindow *w = ioc_window_new_for_book(app, book);
    WAIT(gtk_widget_get_width(w->scroll) > 0 && !w->build_source);
    return w;
}

static IocWindow *cells(const char *list)
{
    g_autofree char *json = g_strconcat("{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":[", list, "]}", NULL);
    return open_book(ioc_notebook_parse(json, strlen(json), NULL));
}

static GtkWidget *locate(GtkWidget *root, GType type, const char *text)
{
    if (g_type_is_a(G_OBJECT_TYPE(root), type) && (!text || strstr(gtk_label_get_text(GTK_LABEL(root)), text)))
        return root;
    for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *found = locate(child, type, text);
        if (found)
            return found;
    }
    return NULL;
}

#define has(root, text) (locate(root, GTK_TYPE_LABEL, text) != NULL)

static GtkWidget *presentation(IocWindow *w)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) window = g_list_model_get_item(windows, i);
        if (gtk_window_get_transient_for(window) == GTK_WINDOW(w) &&
            !g_strcmp0(gtk_window_get_title(window), "Presentation"))
            return GTK_WIDGET(window);
    }
    return NULL;
}

static GtkWidget *launch(IocWindow *w, const char *action)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), action, NULL));
    GtkWidget *screen = presentation(w);
    g_assert_nonnull(screen);
    /* Mapped alone can precede Wayland's first configure. Don't tear down
     * an unconfigured transient while the compositor is still placing it. */
    WAIT(gtk_widget_get_width(screen) > 0 && gtk_widget_get_mapped(screen));
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "wayland"))
        WAIT(gtk_window_is_fullscreen(GTK_WINDOW(screen)));
    WAIT(gtk_widget_get_opacity(adw_window_get_content(ADW_WINDOW(screen))) == 1);
    g_assert_true(gtk_window_get_modal(GTK_WINDOW(screen)));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    return screen;
}

static gboolean press(GtkWidget *screen, guint key, GdkModifierType modifiers)
{
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(screen);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(list, i);
        if (!g_strcmp0(gtk_event_controller_get_name(c), "iocaste-slides")) {
            gboolean handled = FALSE;
            g_signal_emit_by_name(c, "key-pressed", key, 0u, modifiers, &handled);
            return handled;
        }
    }
    g_error("Missing slide keys");
}

static void science(void)
{
    IocWindow *w = open_book(ioc_notebook_open("docs/report.ipynb", NULL));
    ioc_editor_select_range(w, 2, 3);
    g_autofree char *before = ioc_notebook_serialize(w->book, NULL);
    guint64 revision = ioc_notebook_revision(w->book);
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 3"));
    g_assert_true(has(screen, "Free fall, frame by frame"));
    g_assert_false(has(screen, "Distance from release"));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(has(screen, "Total fall in 500 ms: 122.5 cm"));
    g_assert_false(has(screen, "def fall_cm"));
    g_assert_true(has(screen, "Slide 2 of 3"));
    WAIT(has(screen, "Each dot marks a flash"));
    g_assert_true(press(screen, GDK_KEY_space, 0));
    WAIT(has(screen, "Gap (cm)"));
    GtkWidget *grid = locate(screen, GTK_TYPE_GRID, NULL);
    g_assert_nonnull(grid);
    WAIT(gtk_widget_get_height(grid) > 0);
    g_assert_true(has(screen, "Slide 3 of 3"));
    g_assert_true(has(screen, "44.1"));
    g_assert_true(press(screen, GDK_KEY_space, GDK_SHIFT_MASK));
    WAIT(has(screen, "Slide 2 of 3"));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    WAIT(!presentation(w));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.reading", NULL));
    screen = launch(w, "win.present-here");
    WAIT(has(screen, "Slide 2 of 3"));
    gtk_window_close(GTK_WINDOW(screen));
    WAIT(!presentation(w));
    g_assert_true(w->reading);
    g_assert_cmpuint(w->selected, ==, 3);
    g_assert_cmpuint(w->anchor, ==, 2);
    g_assert_cmpuint(gtk_bitset_get_size(w->selection), ==, 2);
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    g_assert_false(ioc_window_needs_save(w));
    g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(before, ==, after);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

#define MD(meta, text) "{\"cell_type\":\"markdown\",\"metadata\":{" meta "},\"source\":\"" text "\"}"
#define ROLE(role) "\"slideshow\":{\"slide_type\":\"" role "\"}"

static guint scale(GtkWidget *screen, const char *heading)
{
    GtkWidget *label = locate(screen, GTK_TYPE_LABEL, heading);
    graphene_point_t top, bottom;
    if (!label || !gtk_widget_get_height(label) ||
        !gtk_widget_compute_point(label, screen, &GRAPHENE_POINT_INIT(0, 0), &top) ||
        !gtk_widget_compute_point(label, screen, &GRAPHENE_POINT_INIT(0, 100), &bottom))
        return 0;
    return bottom.y - top.y + .5f;
}

static void zoom(void)
{
    g_autoptr(GString) list = g_string_new(MD("", "# Short") "," MD("", "# Tall") ","
        "{\"cell_type\":\"raw\",\"metadata\":{},\"source\":\"");
    for (guint i = 0; i < 60; i++)
        g_string_append(list, "More text\\n");
    g_string_append(list, "\"}");
    IocWindow *w = cells(list->str);
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-in", NULL));
    GtkWidget *screen = launch(w, "win.present");
    gboolean broadway = !g_strcmp0(g_getenv("GDK_BACKEND"), "broadway");
    if (broadway) {
        /* Broadway caps default sizes at its 1024 px monitor width, but
         * honors the minimum content width when simulating a projector. */
        gtk_window_unfullscreen(GTK_WINDOW(screen));
        gtk_widget_set_size_request(adw_window_get_content(ADW_WINDOW(screen)), 1920, -1);
        WAIT(gtk_widget_get_width(screen) == 1920 && scale(screen, "Short") == 180);
    }
    int width = gtk_widget_get_width(screen);
    WAIT(scale(screen, "Short") >= 150);
    guint automatic = scale(screen, "Short");
    g_test_message("Presentation width %d, automatic zoom %u%%", width, automatic);
    if (width == 1920) {
        g_assert_cmpuint(automatic, ==, 180);
        GtkWidget *column = adw_clamp_get_child(ADW_CLAMP(locate(screen, ADW_TYPE_CLAMP, NULL)));
        double fill = gtk_widget_get_width(column) * (double)automatic / width;
        g_test_message("Usable slide width %.1f%%", fill);
        g_assert_cmpfloat(fill, >=, 85);
        g_assert_cmpfloat(fill, <=, 90);
    }
    GtkWidget *label = locate(screen, GTK_TYPE_LABEL, "Auto");
    g_assert_nonnull(label);
    GtkWidget *reset = gtk_widget_get_ancestor(label, GTK_TYPE_BUTTON);
    GtkWidget *minus = gtk_widget_get_prev_sibling(reset), *plus = gtk_widget_get_next_sibling(reset);
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(scale(screen, "Tall") == automatic);
    WAIT(gtk_widget_get_mapped(locate(screen, GTK_TYPE_LABEL, "Scroll for more")));
    g_assert_true(press(screen, GDK_KEY_plus, GDK_CONTROL_MASK | GDK_SHIFT_MASK));
    WAIT(scale(screen, "Tall") == automatic + 10);
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    WAIT(scale(screen, "Short") == automatic + 10);
    g_autofree char *percent = g_strdup_printf("%u%%", automatic + 10);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(reset)), ==, percent);
    g_signal_emit_by_name(minus, "clicked");
    WAIT(scale(screen, "Short") == automatic);
    g_signal_emit_by_name(plus, "clicked");
    WAIT(scale(screen, "Short") == automatic + 10);
    g_assert_true(press(screen, GDK_KEY_0, GDK_CONTROL_MASK));
    WAIT(scale(screen, "Short") == automatic && has(screen, "Auto"));
    for (guint i = 0; i < 40; i++)
        g_assert_true(press(screen, GDK_KEY_minus, GDK_CONTROL_MASK));
    WAIT(scale(screen, "Short") == 50);
    g_assert_false(gtk_widget_is_sensitive(minus));
    for (guint i = 0; i < 40; i++)
        g_assert_true(press(screen, GDK_KEY_equal, GDK_CONTROL_MASK));
    WAIT(scale(screen, "Short") == 400);
    g_assert_false(gtk_widget_is_sensitive(plus));
    if (broadway) {
        gtk_widget_set_size_request(adw_window_get_content(ADW_WINDOW(screen)), 1100, -1);
        gtk_window_set_default_size(GTK_WINDOW(screen), 1100, 750);
        WAIT(gtk_widget_get_width(screen) == 1100);
        g_assert_cmpuint(scale(screen, "Short"), ==, 400);
        automatic = 150;
    }
    g_signal_emit_by_name(reset, "clicked");
    WAIT(scale(screen, "Short") == automatic && has(screen, "Auto"));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    WAIT(!presentation(w));
    g_assert_cmpuint(w->zoom, ==, 110);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void headings(void)
{
    IocWindow *w = cells(MD(ROLE("skip"), "# Hidden title") "," MD("", "Preface") ","
        MD(ROLE("-"), "Main\\n====\\n\\n### One cell") "," MD("", "```\\n# Not a heading\\n```") ","
        MD(ROLE("notes"), "# Hidden speaker") "," MD("", "### Detail") ","
        MD("\"jupyter\":{\"source_hidden\":true}", "# Hidden source") ","
        "{\"cell_type\":\"code\",\"metadata\":{\"jupyter\":{\"outputs_hidden\":true}},\"source\":\"Hidden code\","
        "\"execution_count\":1,\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"Hidden output\"}]},"
        MD("", "Conclusion\\n---"));
    ioc_editor_focus(w, 4);
    GtkWidget *screen = launch(w, "win.present-here");
    WAIT(has(screen, "Slide 2 of 3"));
    g_assert_true(has(screen, "Detail"));
    g_assert_true(has(screen, "Main"));
    g_assert_true(has(screen, "Not a heading"));
    g_assert_false(has(screen, "Hidden"));
    GtkWidget *choice = locate(screen, GTK_TYPE_DROP_DOWN, NULL);
    g_assert_nonnull(choice);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), 2);
    WAIT(has(screen, "Slide 2 of 4"));
    g_assert_false(has(screen, "Detail"));
    g_assert_true(press(screen, GDK_KEY_Page_Down, 0));
    WAIT(has(screen, "Detail"));
    g_assert_false(has(screen, "Hidden"));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    WAIT(has(screen, "Conclusion"));
    g_assert_true(press(screen, GDK_KEY_Page_Up, 0));
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    WAIT(has(screen, "Preface"));
    g_assert_false(has(screen, "Hidden"));
    GtkWidget *label = locate(screen, GTK_TYPE_LABEL, "Preface");
    g_assert_true(press(screen, GDK_KEY_b, 0));
    g_assert_false(gtk_widget_get_mapped(label));
    g_assert_true(press(screen, GDK_KEY_space, 0));
    g_assert_true(gtk_widget_get_mapped(label));
    g_assert_true(press(screen, GDK_KEY_w, 0));
    g_assert_false(gtk_widget_get_mapped(label));
    g_assert_true(press(screen, GDK_KEY_w, 0));
    g_assert_true(gtk_widget_get_mapped(label));
    g_assert_false(press(screen, GDK_KEY_Return, GDK_CONTROL_MASK));
    gtk_window_set_focus(GTK_WINDOW(screen), choice);
    g_assert_false(press(screen, GDK_KEY_space, 0));
    g_assert_false(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
    WAIT(!presentation(w));
}

static void rejected(void)
{
    const char *cases[] = {
        MD(ROLE("notes"), "Private") "," MD(ROLE("skip"), "Private"),
        MD("", "First") "," MD(ROLE("fragment"), "Later"),
        MD(ROLE("slide"), "Explicit"), MD(ROLE("subslide"), "Vertical"),
        MD(ROLE("future"), "Unknown"), MD("\"slideshow\":true", "Broken"),
        MD("\"slideshow\":{\"slide_type\":\"-\",\"slide_type\":\"notes\"}", "Ambiguous"),
        MD(ROLE("-") "," ROLE("skip"), "Ambiguous"), MD(ROLE("-\\u0000"), "Invalid"),
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        IocWindow *w = cells(cases[i]);
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.present", NULL));
        g_assert_null(presentation(w));
        AdwDialog *alert = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
        g_assert_true(ADW_IS_ALERT_DIALOG(alert));
        g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(alert)), ==,
                        i ? "Cannot Present by Headings" : "Nothing to Present");
        g_assert_false(ioc_window_needs_save(w));
        adw_dialog_close(alert);
        WAIT(!adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w)));
        gtk_window_destroy(GTK_WINDOW(w));
    }
}

static void frozen(void)
{
    IocWindow *w = cells(MD("", "# First") "," MD("", "# Before") ","
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"secret()\",\"execution_count\":3,\"outputs\":["
        "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{\"application/vnd.jupyter.widget-view+json\":{"
        "\"version_major\":2,\"version_minor\":0,\"model_id\":\"stale\"},\"text/plain\":\"Saved result\"}}]}");
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ioc_editor_input(w, 1)));
    gtk_text_buffer_set_text(buffer, "# Unsaved", -1);
    GtkWidget *screen = launch(w, "win.present");
    g_assert_true(ioc_window_needs_save(w));
    gtk_text_buffer_set_text(buffer, "After", -1);
    g_assert_true(ioc_cell_set_execution(ioc_notebook_cell(w->book, 2), NULL, "[]", NULL));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    WAIT(has(screen, "Saved result"));
    g_assert_true(has(screen, "Unsaved"));
    g_assert_false(has(screen, "Before"));
    g_assert_false(has(screen, "After"));
    g_assert_false(has(screen, "secret()"));
    g_assert_null(locate(screen, GTK_TYPE_SCALE, NULL));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void staging(void)
{
    IocWindow *w = cells(MD("", "# First") "," MD("", "# Middle") ","
        MD("", "# Last\\n\\nTwo formulas $x$ and $y$.") ","
        "{\"cell_type\":\"code\",\"metadata\":{},\"source\":\"\",\"execution_count\":1,\"outputs\":["
        "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{\"image/png\":\"invalid\",\"text/plain\":\"Final fallback\"}}]}");
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 3"));
    /* Jump past the next slide. No decoder can deliver on the main context
     * until we yield, even if a worker has already finished. */
    g_assert_true(press(screen, GDK_KEY_End, 0));
    g_assert_true(has(screen, "First"));
    g_assert_true(has(screen, "Slide 1 of 3"));
    g_assert_false(has(screen, "Last"));
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    WAIT(has(screen, "Middle"));
    g_assert_true(has(screen, "Slide 2 of 3"));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(has(screen, "Last"));
    g_assert_true(has(screen, "Final fallback"));
    GtkWidget *label = locate(screen, GTK_TYPE_LABEL, "Two formulas");
    g_assert_nonnull(label);
    guint formulas = 0;
    for (GtkWidget *c = gtk_widget_get_next_sibling(label); c; c = gtk_widget_get_next_sibling(c))
        formulas += GTK_IS_PICTURE(c);
    g_assert_cmpuint(formulas, ==, 2);
    g_assert_true(has(screen, "Slide 3 of 3"));
    g_assert_false(has(screen, "Middle"));
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    WAIT(has(screen, "First"));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    g_assert_true(press(screen, GDK_KEY_b, 0));
    WAIT(has(screen, "Last"));
    g_assert_false(gtk_widget_get_mapped(locate(screen, GTK_TYPE_LABEL, "Last")));
    g_assert_true(press(screen, GDK_KEY_b, 0));
    g_assert_true(gtk_widget_get_mapped(locate(screen, GTK_TYPE_LABEL, "Last")));
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void long_slide(void)
{
    IocNotebook *book = ioc_notebook_new();
    for (guint i = 1; i <= 90; i++) {
        IocCell *cell = ioc_notebook_insert(book, i, "raw");
        g_assert_true(ioc_cell_set_source(cell, i == 90 ? "Last raw cell" : "Raw contents", -1, NULL));
    }
    IocWindow *w = open_book(book);
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 1"));
    g_assert_true(has(screen, "Last raw cell"));
    GtkWidget *hint = locate(screen, GTK_TYPE_LABEL, "Scroll for more");
    g_assert_nonnull(hint);
    WAIT(gtk_widget_get_mapped(hint));
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    double bottom = gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj);
    g_assert_cmpfloat(bottom, >, 0);
    g_assert_true(press(screen, GDK_KEY_Up, 0));
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), >, 0);
    gtk_adjustment_set_value(adj, bottom);
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, bottom);
    g_assert_true(press(screen, GDK_KEY_Up, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), <, bottom);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(screen)) == scroll);
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    gtk_window_destroy(GTK_WINDOW(w));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway")) {
        g_setenv("GSK_RENDERER", "cairo", TRUE);
        g_log_set_writer_func(broadway_log, NULL, NULL);
    }
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/slides/science", science);
    g_test_add_func("/slides/headings", headings);
    g_test_add_func("/slides/zoom", zoom);
    g_test_add_func("/slides/rejected", rejected);
    g_test_add_func("/slides/frozen", frozen);
    g_test_add_func("/slides/long", long_slide);
    g_test_add_func("/slides/staging", staging);
    return g_test_run();
}
