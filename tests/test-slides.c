#include "window.h"
#include "report.h"
#include "slide-settings.h"
#include "viewer.h"
#include "broadway.h"
#include "gui-wait.h"

#include <epoxy/gl.h>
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

static void next_frame(GtkWidget *screen)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(screen);
    gint64 frame = gdk_frame_clock_get_frame_counter(clock);
    gtk_widget_queue_draw(screen);
    WAIT(gdk_frame_clock_get_frame_counter(clock) > frame);
}

static GtkWidget *launch(IocWindow *w, const char *action)
{
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), action, NULL));
    GtkWidget *screen = presentation(w);
    g_assert_nonnull(screen);
    /* Mapped alone can precede Wayland's first configure. Don't tear down
     * an unconfigured transient while the compositor is still placing it. */
    WAIT(gtk_widget_get_width(screen) > 0 && gtk_widget_get_mapped(screen));
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "wayland")) {
        WAIT(gtk_window_is_fullscreen(GTK_WINDOW(screen)));
        /* The fullscreen notification can precede its allocation. */
        next_frame(screen);
    }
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
#define RAW(meta, text) "{\"cell_type\":\"raw\",\"metadata\":{" meta "},\"source\":\"" text "\"}"
#define CODE(meta, text, out) "{\"cell_type\":\"code\",\"metadata\":{" meta "},\"source\":\"" text "\"," \
                              "\"execution_count\":null,\"outputs\":[" out "]}"
#define OUT(text) "{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":\"" text "\"}"

static GtkWidget *column(GtkWidget *screen)
{
    return adw_clamp_get_child(ADW_CLAMP(locate(screen, ADW_TYPE_CLAMP, NULL)));
}

static GtkWidget *row(GtkWidget *screen, const char *text)
{
    GtkWidget *parent = column(screen);
    GtkWidget *item = locate(parent, GTK_TYPE_LABEL, text);
    g_assert_nonnull(item);
    while (gtk_widget_get_parent(item) != parent)
        item = gtk_widget_get_parent(item);
    return item;
}

static GtkToggleButton *code_toggle(GtkWidget *screen)
{
    GtkWidget *label = locate(screen, GTK_TYPE_LABEL, "Show Code");
    g_assert_nonnull(label);
    return GTK_TOGGLE_BUTTON(gtk_widget_get_ancestor(label, GTK_TYPE_TOGGLE_BUTTON));
}

static GtkWidget *hint(GtkWidget *screen, gboolean above)
{
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    GtkWidget *icon = gtk_widget_get_next_sibling(scroll);
    if (!above)
        icon = gtk_widget_get_next_sibling(icon);
    g_assert_true(GTK_IS_IMAGE(icon));
    g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(icon)), ==, above ? "pan-up-symbolic" : "pan-down-symbolic");
    return icon;
}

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
    WAIT(gtk_widget_get_mapped(hint(screen, FALSE)));
    g_assert_true(press(screen, GDK_KEY_plus, GDK_CONTROL_MASK | GDK_SHIFT_MASK));
    WAIT(scale(screen, "Tall") == automatic + 10);
    g_assert_cmpuint(ioc_slide_settings()->zoom, ==, automatic + 10);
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
    g_assert_cmpuint(ioc_slide_settings()->zoom, ==, 0);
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
    g_assert_cmpuint(ioc_slide_settings()->depth, ==, 3);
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
    g_assert_true(press(screen, GDK_KEY_F6, 0));
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(screen));
    g_assert_true(focus == choice || gtk_widget_is_ancestor(focus, choice));
    g_assert_false(press(screen, GDK_KEY_space, 0));
    g_assert_false(press(screen, GDK_KEY_Down, 0));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    g_assert_true(gtk_widget_is_focus(locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL)));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    WAIT(!presentation(w));
    screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 4"));
    choice = locate(screen, GTK_TYPE_DROP_DOWN, NULL);
    g_assert_cmpuint(gtk_drop_down_get_selected(GTK_DROP_DOWN(choice)), ==, 2);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), 1);
    WAIT(has(screen, "Slide 1 of 3"));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
    WAIT(!presentation(w));
}

static void keyboard(void)
{
    g_autoptr(GString) list = g_string_new(MD(ROLE("slide"), "Start") "," MD(ROLE("fragment"), "Answer"));
    for (guint i = 2; i < 10; i++)
        g_string_append(list, "," MD(ROLE("fragment"), ""));
    IocWindow *w = cells(list->str);
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Step 1 of 10"));
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    GtkWidget *code = GTK_WIDGET(code_toggle(screen));
    GtkWidget *bar = gtk_widget_get_ancestor(code, ADW_TYPE_WRAP_BOX);
    g_assert_nonnull(bar);
    g_assert_cmpint(gtk_accessible_get_accessible_role(GTK_ACCESSIBLE(bar)), ==, GTK_ACCESSIBLE_ROLE_TOOLBAR);
    int minimum, natural, narrow, wide;
    gtk_widget_measure(bar, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, &natural, NULL, NULL);
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, minimum, &narrow, NULL, NULL, NULL);
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, natural, &wide, NULL, NULL, NULL);
    g_assert_cmpint(narrow, >, wide);
    GtkWidget *hint = locate(bar, GTK_TYPE_LABEL, "3D plot · Esc");
    gtk_widget_set_visible(hint, TRUE);
    int focused;
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, natural, &focused, NULL, NULL, NULL);
    g_assert_cmpint(focused, ==, wide);
    gtk_widget_set_visible(hint, FALSE);
    g_assert_true(press(screen, GDK_KEY_F6, 0));
    g_assert_true(gtk_widget_is_focus(code));
    g_assert_false(press(screen, GDK_KEY_space, 0));
    g_assert_false(press(screen, GDK_KEY_Right, 0));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    g_assert_true(gtk_widget_is_focus(scroll));
    g_assert_true(press(screen, GDK_KEY_F6, 0));
    g_assert_true(press(screen, GDK_KEY_F6, 0));
    g_assert_true(gtk_widget_is_focus(scroll));
    g_assert_true(press(screen, GDK_KEY_question, GDK_CONTROL_MASK | GDK_SHIFT_MASK));
    AdwDialog *dialog = adw_window_get_visible_dialog(ADW_WINDOW(screen));
    g_assert_true(ADW_IS_SHORTCUTS_DIALOG(dialog));
    WAIT(has(GTK_WIDGET(dialog), "Next Step"));
    g_assert_false(has(GTK_WIDGET(dialog), "Run Selected Cells"));
    g_assert_false(press(screen, GDK_KEY_F6, 0));
    g_assert_false(press(screen, GDK_KEY_Escape, 0));
    g_assert_false(press(screen, GDK_KEY_Right, 0));
    adw_dialog_close(dialog);
    WAIT(!adw_window_get_visible_dialog(ADW_WINDOW(screen)) && gtk_widget_is_focus(scroll));
    g_assert_false(gtk_widget_get_mapped(row(screen, "Answer")));
    g_assert_true(press(screen, GDK_KEY_b, 0));
    g_assert_false(press(screen, GDK_KEY_question, GDK_CONTROL_MASK));
    g_assert_null(adw_window_get_visible_dialog(ADW_WINDOW(screen)));
    g_assert_false(gtk_widget_get_mapped(scroll));
    g_assert_true(press(screen, GDK_KEY_b, 0));
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    g_assert_true(gtk_widget_get_mapped(row(screen, "Answer")));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    g_assert_true(has(screen, "Step 10 of 10"));
    int last;
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, natural, &last, NULL, NULL, NULL);
    g_assert_cmpint(last, ==, wide);
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    WAIT(!presentation(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void rejected(void)
{
    const char *cases[] = {
        MD(ROLE("notes"), "Private") "," MD(ROLE("skip"), "Private"),
        CODE("", "Private source only", ""),
        MD(ROLE("slide"), " ") "," RAW(ROLE("fragment") ",\"raw_mimetype\":\"text/html\"", "Private"),
        MD(ROLE("future"), "Unknown"), MD("\"slideshow\":true", "Broken"),
        MD("\"slideshow\":{\"slide_type\":\"-\",\"slide_type\":\"notes\"}", "Ambiguous"),
        MD(ROLE("-") "," ROLE("skip"), "Ambiguous"), MD(ROLE("-\\u0000"), "Invalid"),
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        IocWindow *w = cells(cases[i]);
        const char *action = i % 2 ? "win.present-headings" : "win.present";
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), action, NULL));
        g_assert_null(presentation(w));
        AdwDialog *alert = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(w));
        g_assert_true(ADW_IS_ALERT_DIALOG(alert));
        g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(alert)), ==,
                        i < 3 ? "Nothing to Present" : "Cannot Present");
        const char *body = adw_alert_dialog_get_body(ADW_ALERT_DIALOG(alert));
        g_assert_null(strstr(body, "Private"));
        if (i >= 3)
            g_assert_nonnull(strstr(body, "Cell 1"));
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

static char *saved_output(const char *path)
{
    g_autoptr(IocNotebook) book = ioc_notebook_open(path, NULL);
    g_assert_nonnull(book);
    yyjson_val *outputs = ioc_cell_outputs(ioc_notebook_cell(book, 0));
    return yyjson_val_write(yyjson_arr_get_first(outputs), 0, NULL);
}

static void render_plot_pdf(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    const IocSlidePdf slides = { .levels = (const guint[]){0}, .count = 1, .depth = 2 };
    const IocReportOptions options = { .format = IOC_REPORT_PDF, .slides = &slides };
    GError *error = NULL;
    GBytes *bytes = ioc_report_render(data, &options, cancel, &error);
    if (bytes)
        g_task_return_pointer(task, bytes, (GDestroyNotify)g_bytes_unref);
    else
        g_task_return_error(task, error);
}

static void plot_pdf(void)
{
    /* No window, editor preview or live camera. Exercise the worker handoff
     * with GL and the text fallback on the private Broadway display. */
    gboolean gl = gdk_display_prepare_gl(gdk_display_get_default(), NULL);
    for (guint saved = 0; saved < 2; saved++) {
        const char *path = saved ? "tests/fixtures/m3-formats.ipynb" : "tests/fixtures/scene-layout.ipynb";
        g_autoptr(IocNotebook) fixture = ioc_notebook_open(path, NULL);
        g_assert_nonnull(fixture);
        yyjson_val *outputs = ioc_cell_outputs(ioc_notebook_cell(fixture, 0));
        g_autofree char *output = yyjson_val_write(yyjson_arr_get(outputs, saved), 0, NULL);
        g_autofree char *json = g_strdup_printf("{\"nbformat\":4,\"nbformat_minor\":4,\"metadata\":{},\"cells\":["
                                              CODE("", "", "%s") "]}", output);
        g_autoptr(IocNotebook) book = ioc_notebook_parse(json, strlen(json), NULL);
        g_assert_nonnull(book);
        g_autoptr(GTask) task = g_task_new(NULL, NULL, NULL, NULL);
        g_task_set_task_data(task, book, NULL);
        g_task_run_in_thread(task, render_plot_pdf);
        WAIT(g_task_get_completed(task));
        g_autoptr(GError) error = NULL;
        g_autoptr(GBytes) bytes = g_task_propagate_pointer(task, &error);
        g_assert_no_error(error);
        gsize size;
        const char *pdf = g_bytes_get_data(bytes, &size);
        g_assert_cmpint(memmem(pdf, size, "/Width 1600", 11) != NULL, ==, gl && !saved);
        g_assert_cmpint(memmem(pdf, size, "/Width 104", 10) != NULL, ==, saved);
        g_assert_false(ioc_notebook_is_dirty(book));
    }
}

static GtkEventController *plot_controller(GtkWidget *area, GType type)
{
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(area);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(list, i);
        if (G_TYPE_CHECK_INSTANCE_TYPE(c, type))
            return g_steal_pointer(&c);
    }
    g_error("Missing %s", g_type_name(type));
}

static GBytes *plot_pixels(GtkWidget *area)
{
    next_frame(GTK_WIDGET(gtk_widget_get_root(area)));
    g_autoptr(GdkTexture) image = ioc_plot_capture(area, NULL);
    g_assert_nonnull(image);
    g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(image);
    gsize stride;
    return gdk_texture_downloader_download_bytes(download, &stride);
}

static void plot_resolution(GtkWidget *screen, GtkWidget *area)
{
    next_frame(screen);
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(area, screen, &bounds));
    int density = gtk_widget_get_scale_factor(area);
    gtk_gl_area_make_current(GTK_GL_AREA(area));
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    g_test_message("GL %d×%d, displayed %.1f×%.1f at %d×", viewport[2], viewport[3],
                   bounds.size.width, bounds.size.height, density);
    g_assert_cmpfloat_with_epsilon(viewport[2], bounds.size.width * density, density);
    g_assert_cmpfloat_with_epsilon(viewport[3], bounds.size.height * density, density);
}

static void plot_controls(IocWindow *w, GtkWidget *area)
{
    GtkWidget *screen = presentation(w);
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    g_assert_true(gtk_widget_is_focus(scroll));
    GtkWidget *hint = locate(screen, GTK_TYPE_LABEL, "3D plot · Esc");
    g_assert_nonnull(hint);
    g_assert_false(gtk_widget_get_visible(hint));
    g_assert_true(press(screen, GDK_KEY_Tab, 0));
    for (guint i = 0; i < 3 && !gtk_widget_is_focus(area); i++)
        g_assert_true(gtk_widget_child_focus(screen, GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_widget_is_focus(area));
    g_assert_true(gtk_widget_get_visible(hint));

    /* A focus-only redraw must not blank the plot until the camera moves. */
    g_autoptr(GBytes) focused = plot_pixels(area);
    g_autoptr(GtkEventController) keys = plot_controller(area, GTK_TYPE_EVENT_CONTROLLER_KEY);
    const guint local[] = { GDK_KEY_Right, GDK_KEY_Left, GDK_KEY_Down, GDK_KEY_Up, GDK_KEY_Home };
    for (guint i = 0; i < G_N_ELEMENTS(local); i++) {
        g_assert_false(press(screen, local[i], 0));
        gboolean handled = FALSE;
        g_signal_emit_by_name(keys, "key-pressed", local[i], 0u, 0, &handled);
        g_assert_true(handled);
        if (i == 0) {
            g_autoptr(GBytes) rotated = plot_pixels(area);
            g_assert_false(g_bytes_equal(focused, rotated));
        }
    }
    g_autoptr(GBytes) reset = plot_pixels(area);
    g_assert_true(g_bytes_equal(focused, reset));
    g_assert_true(has(screen, "Step 2 of 3"));
    int height = gtk_widget_get_height(area);
    g_assert_true(press(screen, GDK_KEY_Page_Down, 0));
    WAIT(has(screen, "Step 3 of 3"));
    g_assert_true(gtk_widget_is_focus(scroll));
    g_assert_false(gtk_widget_get_visible(hint));
    next_frame(screen);
    g_assert_cmpint(gtk_widget_get_height(area), ==, height);
    g_assert_true(gtk_widget_grab_focus(area));
    g_assert_true(press(screen, GDK_KEY_Page_Up, 0));
    WAIT(has(screen, "Step 2 of 3"));
    next_frame(screen);
    g_assert_cmpint(gtk_widget_get_height(area), ==, height);

    /* Hover alone must leave scrolling to the slide. A stationary primary
     * click starts the plot's drag gesture and opts in to wheel zoom. */
    g_autoptr(GtkEventController) motion = plot_controller(area, GTK_TYPE_EVENT_CONTROLLER_MOTION);
    g_signal_emit_by_name(motion, "enter", 10., 10.);
    g_assert_true(gtk_widget_is_focus(scroll));
    g_autoptr(GtkEventController) wheel = plot_controller(area, GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    gboolean zoomed;
    g_signal_emit_by_name(wheel, "scroll", 0., -1., &zoomed);
    g_assert_false(zoomed);
    g_autoptr(GtkEventController) drag = plot_controller(area, GTK_TYPE_GESTURE_DRAG);
    g_assert_cmpuint(gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(drag)), ==, GDK_BUTTON_PRIMARY);
    g_signal_emit_by_name(drag, "drag-begin", 10., 10.);
    g_signal_emit_by_name(drag, "drag-end", 0., 0.);
    g_assert_true(gtk_widget_is_focus(area));
    g_signal_emit_by_name(wheel, "scroll", 0., -1., &zoomed);
    g_assert_true(zoomed);
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    g_signal_emit_by_name(wheel, "scroll", 0., -1., &zoomed);
    g_assert_false(zoomed);
    g_assert_true(presentation(w) == screen);
    g_assert_false(gtk_widget_get_visible(hint));
    g_assert_true(gtk_widget_is_focus(scroll));
}

static void plot(void)
{
    g_autofree char *scene = saved_output("tests/fixtures/scene-layout.ipynb");
    g_autofree char *slider = saved_output("tests/fixtures/m7-saved.ipynb");
    g_autofree char *list = g_strdup_printf(MD(ROLE("slide"), "Intro") ","
        CODE(ROLE("fragment"), "", "%s,%s") "," MD(ROLE("fragment"), "Details"), scene, slider);
    IocWindow *w = cells(list);
    g_autofree char *before = ioc_notebook_serialize(w->book, NULL);
    guint64 revision = ioc_notebook_revision(w->book);
    if (gdk_display_prepare_gl(gtk_widget_get_display(GTK_WIDGET(w)), NULL)) {
        GtkWidget *editor = NULL;
        WAIT((editor = locate(GTK_WIDGET(w), GTK_TYPE_GL_AREA, NULL)) && gtk_widget_get_height(editor));
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-in", NULL));
        plot_resolution(GTK_WIDGET(w), editor);
        g_assert_cmpint(gtk_widget_get_height(editor), ==, 374);
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-reset", NULL));
        plot_resolution(GTK_WIDGET(w), editor);
        g_assert_cmpint(gtk_widget_get_height(editor), ==, 340);
    }
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Step 1 of 3"));
    GtkWidget *result = row(screen, "Saved slider: 4");
    g_assert_false(gtk_widget_get_mapped(result));
    GtkWidget *area = locate(result, GTK_TYPE_GL_AREA, NULL);
    if (gdk_display_prepare_gl(gtk_widget_get_display(screen), NULL)) {
        g_assert_nonnull(area);  /* Even an unrevealed mesh must already reserve its space. */
        g_assert_false(gtk_widget_grab_focus(area));
        g_assert_false(has(result, "3D preview"));
    }
    g_assert_true(press(screen, GDK_KEY_Page_Down, 0));
    WAIT(has(screen, "Step 2 of 3"));
    g_assert_true(gtk_widget_get_mapped(result));
    g_assert_null(locate(result, GTK_TYPE_SCALE, NULL));
    if (area) {
        WAIT(gtk_widget_get_height(area) > 0);
        g_assert_true(gtk_widget_get_mapped(area));
        g_assert_null(gtk_gl_area_get_error(GTK_GL_AREA(area)));
        g_object_add_weak_pointer(G_OBJECT(area), (gpointer *)&area);
        plot_resolution(screen, area);
        int height = gtk_widget_get_height(area);
        g_assert_true(press(screen, GDK_KEY_plus, GDK_CONTROL_MASK));
        plot_resolution(screen, area);
        g_assert_cmpint(gtk_widget_get_height(area), >, height);
        for (int i = 0; i < 24; i++)
            g_assert_true(press(screen, GDK_KEY_plus, GDK_CONTROL_MASK));
        plot_resolution(screen, area);
        g_assert_cmpint(gtk_widget_get_height(area), ==, 1360);
        g_assert_true(press(screen, GDK_KEY_0, GDK_CONTROL_MASK));
        plot_resolution(screen, area);
        g_assert_cmpint(gtk_widget_get_height(area), ==, height);
        plot_controls(w, area);
        g_assert_true(gtk_widget_grab_focus(area));
        g_assert_true(press(screen, GDK_KEY_b, 0));
        g_assert_false(gtk_widget_get_mapped(area));
        g_assert_true(press(screen, GDK_KEY_b, 0));
        g_assert_true(gtk_widget_get_mapped(area));
        g_assert_true(gtk_widget_is_focus(locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL)));

        /* The slide panel has no editor toolbar or grip to remove on GL loss. */
        g_autoptr(GError) error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "lost GL");
        gtk_gl_area_set_error(GTK_GL_AREA(area), error);
        gboolean rendered;
        g_signal_emit_by_name(area, "render", gtk_gl_area_get_context(GTK_GL_AREA(area)), &rendered);
        WAIT(!area);
    }
    GtkWidget *fallback = locate(result, GTK_TYPE_LABEL, "Standing wave: sin(2x) cos(y)");
    g_assert_nonnull(fallback);
    g_assert_true(gtk_widget_get_mapped(fallback));
    g_assert_true(press(screen, GDK_KEY_Escape, 0));
    WAIT(!presentation(w) && !area);
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    g_assert_cmpuint(ioc_notebook_revision(w->book), ==, revision);
    g_assert_false(ioc_window_needs_save(w));
    g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(after, ==, before);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void alternatives(void)
{
    IocWindow *w = cells(CODE("", "", "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{"
        "\"image/png\":\"invalid\",\"application/vnd.dataresource+json\":{\"schema\":{\"fields\":["
        "{\"name\":\"Distance\",\"type\":\"number\"}]},\"data\":[{\"Distance\":42}]}}}"));
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 1"));
    g_assert_true(has(column(screen), "Distance"));
    g_assert_true(has(column(screen), "42"));
    g_assert_false(has(column(screen), "No static preview"));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void staging(void)
{
    IocWindow *w = cells(MD("", "# First") "," MD("", "# Middle") ","
        MD("", "# Last\\n\\nTwo formulas $x$ and $y$.") ","
        /* A candidate surface rejected by the mesh worker selects a deferred
         * image. Both that and the text fallback must settle before mounting. */
        CODE("", "", "{\"output_type\":\"display_data\",\"metadata\":{},\"data\":{"
            "\"application/vnd.plotly.v1+json\":{\"data\":[{\"type\":\"surface\",\"z\":[[]]}]},"
            "\"image/png\":\"invalid\",\"text/plain\":\"Final fallback\"}}"));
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
    GtkWidget *below = hint(screen, FALSE), *above = hint(screen, TRUE);
    WAIT(gtk_widget_get_mapped(below));
    g_assert_false(gtk_widget_get_mapped(above));
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    double bottom = gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj);
    g_assert_cmpfloat(bottom, >, 0);
    g_assert_true(press(screen, GDK_KEY_Up, 0));
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), >, 0);
    gtk_adjustment_set_value(adj, bottom);
    g_assert_true(gtk_widget_get_mapped(above));
    g_assert_false(gtk_widget_get_mapped(below));
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, bottom);
    g_assert_true(press(screen, GDK_KEY_Up, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), <, bottom);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(screen)) == scroll);
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    gtk_window_destroy(GTK_WINDOW(w));
}

static int texture_width(GtkWidget *picture)
{
    GdkPaintable *image = gtk_picture_get_paintable(GTK_PICTURE(picture));
    return GDK_IS_TEXTURE(image) ? gdk_texture_get_width(GDK_TEXTURE(image)) : 0;
}

static void svg_zoom(void)
{
    IocWindow *w = cells(CODE(ROLE("slide"), "", "{\"output_type\":\"display_data\","
        "\"metadata\":{\"image/svg+xml\":{\"height\":80}},\"data\":{\"text/plain\":\"curve\","
        "\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' width='240' height='120'>"
        "<path d='M0 0L240 120' stroke='red'/></svg>\"}}"));
    GtkWidget *editor = NULL;
    WAIT((editor = locate(GTK_WIDGET(w), GTK_TYPE_PICTURE, NULL)) && gtk_widget_get_width(editor));
    g_assert_cmpint(gtk_widget_get_width(editor), ==, 160);
    for (int i = 0; i < 10; i++)
        g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-in", NULL));
    WAIT(texture_width(editor) >= 320 * gtk_widget_get_scale_factor(editor));
    g_test_message("Zoomed editor SVG: %d px", texture_width(editor));
    g_assert_cmpint(gtk_widget_get_width(editor), ==, 160);
    ioc_slide_settings()->zoom = 200;
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 1"));
    GtkWidget *picture = locate(column(screen), GTK_TYPE_PICTURE, NULL);
    g_assert_nonnull(picture);
    int density = gtk_widget_get_scale_factor(picture);
    g_assert_cmpint(texture_width(picture), >=, 320 * density);
    GdkPaintable *initial = gtk_picture_get_paintable(GTK_PICTURE(picture));
    for (int i = 0; i < 15; i++)
        g_assert_true(press(screen, GDK_KEY_plus, GDK_CONTROL_MASK));
    g_assert_true(gtk_picture_get_paintable(GTK_PICTURE(picture)) == initial);
    WAIT(texture_width(picture) >= 560 * density);
    g_test_message("350%% slide SVG: %d px at %d×", texture_width(picture), density);
    next_frame(screen);
    GtkWidget *slot = gtk_widget_get_parent(picture);
    g_assert_cmpint(adw_clamp_get_maximum_size(ADW_CLAMP(slot)), ==, 160);
    int width = MIN(160, gtk_widget_get_width(slot));
    g_assert_cmpint(gtk_widget_get_width(picture), ==, width);
    g_assert_cmpint(ABS(gtk_widget_get_height(picture) * 2 - width), <=, 1);
    g_assert_cmpstr(gtk_picture_get_alternative_text(GTK_PICTURE(picture)), ==, "curve");
    g_assert_true(press(screen, GDK_KEY_0, GDK_CONTROL_MASK));
    gtk_window_close(GTK_WINDOW(screen));
    WAIT(!presentation(w));
    g_assert_true(gtk_widget_activate_action(GTK_WIDGET(w), "win.zoom-reset", NULL));
    WAIT(texture_width(editor) == 240 * gtk_widget_get_scale_factor(editor));
    g_assert_false(ioc_window_needs_save(w));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void svg_limit(void)
{
    IocWindow *w = cells(CODE(ROLE("slide"), "", "{\"output_type\":\"display_data\",\"data\":{"
        "\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg' width='2500' height='50'>"
        "<path d='M0 0L2500 50' stroke='red'/></svg>\"}}"));
    ioc_slide_settings()->zoom = 400;
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 1"));
    GtkWidget *picture = locate(column(screen), GTK_TYPE_PICTURE, NULL);
    g_assert_nonnull(picture);
    /* 4× exceeds the side limit. Keep the best valid scale, not 1×. */
    g_assert_cmpint(texture_width(picture), ==, 7500);
    g_assert_true(press(screen, GDK_KEY_0, GDK_CONTROL_MASK));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void demo(void)
{
    IocWindow *w = open_book(ioc_notebook_open("docs/slides.ipynb", NULL));
    g_autofree char *before = ioc_notebook_serialize(w->book, NULL);
    ioc_editor_focus(w, 6);  /* A continuation after a note, inside the first reveal. */
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 5"));
    g_assert_true(has(screen, "How tall is the wreck?"));
    g_assert_false(has(screen, "Ask for an estimate"));
    GtkWidget *picture = locate(column(screen), GTK_TYPE_PICTURE, NULL);
    g_assert_nonnull(picture);
    g_assert_nonnull(gtk_picture_get_paintable(GTK_PICTURE(picture)));
    /* The first slide's Markdown attachment is decoded while detached. */
    g_assert_cmpint(texture_width(picture), >=, 900 * gtk_widget_get_scale_factor(picture));
    g_assert_true(gtk_toggle_button_get_active(code_toggle(screen)));
    g_assert_null(locate(screen, GTK_TYPE_DROP_DOWN, NULL));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(has(screen, "Slide 2 of 5 · Step 1 of 3"));
    g_assert_false(has(screen, "Where is the first pulse"));
    GtkWidget *answer = row(screen, "pulse travels");
    g_assert_false(gtk_widget_get_mapped(answer));
    g_assert_true(press(screen, GDK_KEY_space, 0));
    g_assert_true(gtk_widget_get_mapped(answer));
    g_assert_true(press(screen, GDK_KEY_Page_Down, 0));
    g_assert_true(has(screen, "Step 3 of 3"));
    g_assert_true(press(screen, GDK_KEY_Down, GDK_CONTROL_MASK));
    WAIT(has(screen, "Slide 3 of 5 · Step 1 of 2"));
    g_assert_false(gtk_widget_get_mapped(row(screen, "30 m below")));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    g_assert_true(gtk_widget_get_mapped(row(screen, "t = 40 / 1000")));
    g_assert_true(gtk_widget_get_mapped(row(screen, "30 m below")));
    gtk_toggle_button_set_active(code_toggle(screen), FALSE);
    g_assert_false(has(screen, "t = 40 / 1000"));
    WAIT(has(screen, "Slide 3 of 5 · Step 2 of 2"));
    g_assert_false(has(screen, "t = 40 / 1000"));
    g_assert_true(gtk_widget_get_mapped(row(screen, "30 m below")));
    g_assert_true(press(screen, GDK_KEY_Up, GDK_CONTROL_MASK));
    WAIT(has(screen, "Slide 2 of 5 · Step 1 of 3"));
    g_assert_true(press(screen, GDK_KEY_Right, GDK_CONTROL_MASK));
    WAIT(has(screen, "Slide 4 of 5 · Step 1 of 2"));
    g_assert_false(has(screen, "Cross-check"));
    /* Change the requested reveal while the same physical slide is pending. */
    g_assert_true(press(screen, GDK_KEY_End, 0));
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    WAIT(has(screen, "Slide 5 of 5 · Step 1 of 2"));
    g_assert_false(gtk_widget_get_mapped(row(screen, "The echoes now take")));
    g_assert_true(press(screen, GDK_KEY_End, 0));
    WAIT(has(screen, "Slide 5 of 5 · Step 2 of 2"));
    g_assert_true(gtk_widget_get_mapped(row(screen, "The echoes now take")));
    g_assert_true(press(screen, GDK_KEY_Left, GDK_CONTROL_MASK));
    WAIT(has(screen, "Slide 4 of 5 · Step 1 of 2"));
    g_assert_true(press(screen, GDK_KEY_Page_Up, 0));
    WAIT(has(screen, "Slide 3 of 5 · Step 2 of 2"));
    gtk_window_close(GTK_WINDOW(screen));
    WAIT(!presentation(w));

    screen = launch(w, "win.present-here");
    WAIT(has(screen, "Slide 2 of 5 · Step 2 of 3"));
    g_assert_true(gtk_widget_get_mapped(row(screen, "pulse travels")));
    g_assert_true(gtk_toggle_button_get_active(code_toggle(screen)));
    gtk_window_close(GTK_WINDOW(screen));
    WAIT(!presentation(w));
    screen = launch(w, "win.present-headings");
    WAIT(has(screen, "Slide 1 of 5"));
    g_assert_false(gtk_toggle_button_get_active(code_toggle(screen)));
    g_assert_nonnull(locate(screen, GTK_TYPE_DROP_DOWN, NULL));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(has(screen, "Slide 2 of 5"));
    g_assert_false(has(screen, "Step 1 of"));
    g_assert_true(gtk_widget_get_mapped(row(screen, "pulse travels")));
    g_assert_false(has(screen, "Where is the first pulse"));
    g_autofree char *after = ioc_notebook_serialize(w->book, NULL);
    g_assert_cmpstr(after, ==, before);
    g_assert_false(ioc_window_needs_save(w));
    g_assert_cmpint(w->phase, ==, IOC_OFF);
    gtk_window_destroy(GTK_WINDOW(w));
}

static void reveals(void)
{
    IocWindow *w = cells(MD(ROLE("slide"), "") "," MD(ROLE("fragment"), "First reveal") ","
        MD(ROLE("fragment"), " \\n") "," MD(ROLE("fragment"), "Last reveal"));
    GtkWidget *screen = launch(w, "win.present");
    WAIT(has(screen, "Slide 1 of 1 · Step 1 of 4"));
    GtkWidget *first = row(screen, "First reveal"), *last = row(screen, "Last reveal");
    WAIT(gtk_widget_get_height(last) > 0);
    g_assert_false(gtk_widget_get_mapped(first));
    g_assert_false(gtk_widget_get_mapped(last));
    g_assert_false(gtk_widget_get_can_target(last));
    g_assert_false(gtk_widget_get_can_focus(last));
    g_assert_false(gtk_widget_grab_focus(locate(last, GTK_TYPE_LABEL, "Last reveal")));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    g_assert_true(gtk_widget_get_mapped(first));
    g_assert_false(gtk_widget_get_mapped(last));
    graphene_rect_t before, after;
    g_assert_true(gtk_widget_compute_bounds(first, screen, &before));
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    g_assert_true(has(screen, "Step 3 of 4"));
    g_assert_true(gtk_widget_get_mapped(first));
    g_assert_false(gtk_widget_get_mapped(last));
    g_assert_true(press(screen, GDK_KEY_space, 0));
    g_assert_true(gtk_widget_get_mapped(last));
    g_assert_true(gtk_widget_get_can_target(last));
    g_assert_true(gtk_widget_get_can_focus(last));
    next_frame(screen);
    g_assert_true(gtk_widget_compute_bounds(first, screen, &after));
    g_assert_true(graphene_rect_equal(&before, &after));
    g_assert_true(press(screen, GDK_KEY_space, GDK_SHIFT_MASK));
    g_assert_false(gtk_widget_get_mapped(last));
    g_assert_true(press(screen, GDK_KEY_Home, 0));
    g_assert_false(gtk_widget_get_mapped(first));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void visibility(void)
{
    IocWindow *w = cells(MD(ROLE("notes"), "Private notes") "," CODE(ROLE("skip"), "Private", OUT("Private")) ","
        MD(ROLE("fragment"), "Opening") "," RAW("", "<b>literal</b>") ","
        RAW("\"raw_mimetype\":\"text/plain\"", "Plain text") "," RAW("\"raw_mimetype\":\"text/html\"", "Private HTML") ","
        RAW("\"raw_mimetype\":\"text/latex\"", "Private TeX") "," RAW("\"jupyter\":{\"source_hidden\":true}", "Private raw") ","
        RAW("\"format\":\"text/latex\"", "Private target") ","
        MD("\"jupyter\":{\"source_hidden\":true}", "Private Markdown") "," CODE("", "No outputs", "") ","
        CODE("\"jupyter\":{\"source_hidden\":true}", "Private input", OUT("Visible result")) ","
        CODE("\"jupyter\":{\"outputs_hidden\":true}", "Visible input", OUT("Private result")) ","
        MD(ROLE("fragment"), "Later"));
    ioc_editor_focus(w, 4);
    GtkWidget *screen = launch(w, "win.present-here");
    WAIT(has(screen, "Slide 1 of 1 · Step 1 of 2"));
    g_assert_true(has(screen, "Opening"));
    g_assert_true(has(screen, "<b>literal</b>"));
    g_assert_true(has(screen, "Plain text"));
    g_assert_true(has(screen, "No outputs"));
    g_assert_true(has(screen, "Visible result"));
    g_assert_true(has(screen, "Visible input"));
    g_assert_false(has(screen, "Private"));
    g_assert_false(gtk_widget_get_mapped(row(screen, "Later")));
    GtkToggleButton *toggle = code_toggle(screen);
    gtk_toggle_button_set_active(toggle, FALSE);
    gtk_toggle_button_set_active(toggle, TRUE);
    gtk_toggle_button_set_active(toggle, FALSE);
    WAIT(has(screen, "Visible result"));
    g_assert_false(has(screen, "No outputs"));
    g_assert_false(has(screen, "Visible input"));
    g_assert_false(has(screen, "Private"));
    g_assert_true(has(screen, "Plain text"));
    g_assert_false(gtk_widget_get_mapped(row(screen, "Later")));
    gtk_window_destroy(GTK_WINDOW(w));

    w = cells(CODE(ROLE("slide"), "Code only", "") "," MD(ROLE("notes"), "Private"));
    screen = launch(w, "win.present");
    WAIT(has(screen, "Code only"));
    toggle = code_toggle(screen);
    gtk_toggle_button_set_active(toggle, FALSE);
    AdwDialog *dialog = adw_window_get_visible_dialog(ADW_WINDOW(screen));
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog));
    g_assert_cmpstr(adw_alert_dialog_get_heading(ADW_ALERT_DIALOG(dialog)), ==, "Nothing to Present");
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog)), "Results only"));
    g_assert_true(gtk_toggle_button_get_active(toggle));
    g_assert_false(has(screen, "Private"));
    adw_dialog_close(dialog);
    WAIT(!adw_window_get_visible_dialog(ADW_WINDOW(screen)));
    gtk_window_destroy(GTK_WINDOW(w));
}

static void wheel_at_bottom(GtkWidget *scroll)
{
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(scroll);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
        if (!GTK_IS_EVENT_CONTROLLER_SCROLL(c) || gtk_event_controller_get_propagation_phase(c) != GTK_PHASE_BUBBLE)
            continue;
        gboolean handled = FALSE;
        g_signal_emit_by_name(c, "scroll", 0., 1., &handled);
        /* Exercise the return motion, not just the initial wheel event.
         * The adjustment itself stays clamped until the reveal. */
        GdkFrameClock *clock = gtk_widget_get_frame_clock(scroll);
        gint64 frame = gdk_frame_clock_get_frame_counter(clock);
        gdk_frame_clock_begin_updating(clock);
        WAIT(gdk_frame_clock_get_frame_counter(clock) >= frame + 8);
        gdk_frame_clock_end_updating(clock);
        return;
    }
    g_error("Missing vertical scroll controller");
}

static void viewport(void)
{
    g_autoptr(GString) list = g_string_new(MD(ROLE("slide"), "Intro") ","
        "{\"cell_type\":\"raw\",\"metadata\":{" ROLE("fragment") "},\"source\":\"Tall reveal");
    for (guint i = 0; i < 75; i++)
        g_string_append(list, "\\nLine");
    g_string_append(list, "\"}," MD(ROLE("fragment"), "Short reveal") "," MD(ROLE("subslide"), "Next page"));
    IocWindow *w = cells(list->str);
    ioc_slide_settings()->zoom = 160;
    GtkWidget *screen = launch(w, "win.present");
    WAIT(scale(screen, "Intro") == 160);
    g_assert_true(has(screen, "160%"));
    GtkWidget *scroll = locate(screen, GTK_TYPE_SCROLLED_WINDOW, NULL);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    GtkWidget *above = hint(screen, TRUE), *below = hint(screen, FALSE);
    GtkWidget *tall = row(screen, "Tall reveal"), *small = row(screen, "Short reveal");
    g_assert_false(gtk_widget_get_mapped(below));
    g_assert_true(press(screen, GDK_KEY_Down, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, 0);
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    graphene_rect_t bounds;
    WAIT(gtk_widget_compute_bounds(tall, scroll, &bounds) && ABS(bounds.origin.y) < 1.1);
    g_assert_true(gtk_widget_get_mapped(above));
    g_assert_true(gtk_widget_get_mapped(below));
    gtk_adjustment_set_value(adj, 200);
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    double page = gtk_adjustment_get_page_size(adj);
    WAIT(gtk_widget_compute_bounds(small, scroll, &bounds) && ABS(bounds.origin.y + bounds.size.height - page) < 1.1);
    g_assert_false(gtk_widget_get_mapped(below));
    double saved = gtk_adjustment_get_value(adj);
    g_assert_true(press(screen, GDK_KEY_Right, 0));
    WAIT(has(screen, "Next page"));
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    WAIT(has(screen, "Step 3 of 3") && gtk_adjustment_get_value(adj) == saved);
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, 200);

    /* Viewerless Broadway doesn't provide a continuous kinetic frame clock. */
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "wayland")) {
        wheel_at_bottom(scroll);
        g_assert_true(press(screen, GDK_KEY_Right, 0));
        next_frame(screen);
        g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, saved);
        g_assert_true(gtk_scrolled_window_get_kinetic_scrolling(GTK_SCROLLED_WINDOW(scroll)));
        g_assert_true(press(screen, GDK_KEY_Left, 0));
    }
    g_assert_true(press(screen, GDK_KEY_Left, 0));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, 0);
    g_assert_false(gtk_widget_get_mapped(above));
    g_assert_false(gtk_widget_get_mapped(below));
    g_assert_true(press(screen, GDK_KEY_0, GDK_CONTROL_MASK));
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
    g_test_add_func("/slides/keyboard", keyboard);
    g_test_add_func("/slides/zoom", zoom);
    g_test_add_func("/slides/rejected", rejected);
    g_test_add_func("/slides/frozen", frozen);
    g_test_add_func("/slides/plot", plot);
    g_test_add_func("/slides/plot-pdf", plot_pdf);
    g_test_add_func("/slides/long", long_slide);
    g_test_add_func("/slides/staging", staging);
    g_test_add_func("/slides/alternatives", alternatives);
    g_test_add_func("/slides/svg-zoom", svg_zoom);
    g_test_add_func("/slides/svg-limit", svg_limit);
    g_test_add_func("/slides/demo", demo);
    g_test_add_func("/slides/reveals", reveals);
    g_test_add_func("/slides/visibility", visibility);
    g_test_add_func("/slides/viewport", viewport);
    return g_test_run();
}
