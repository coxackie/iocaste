#include "animation.h"
#include "control.h"
#include "markdown.h"
#include "nbjson.h"
#include "results.h"
#include "viewer.h"

#include <string.h>

#define WAIT_UNTIL(condition) G_STMT_START { \
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND; \
    while (!(condition)) { \
        if (g_get_monotonic_time() >= deadline) \
            g_error("Timed out waiting for %s", #condition); \
        if (!g_main_context_iteration(NULL, FALSE)) \
            g_usleep(500); \
    } \
} G_STMT_END

static GtkWindow *show(GtkWidget *widget)
{
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *before = gtk_button_new_with_label("Before");
    gtk_box_append(GTK_BOX(box), before);
    gtk_box_append(GTK_BOX(box), widget);
    gtk_window_set_default_size(window, 480, 480);
    gtk_window_set_child(window, box);
    gtk_window_present(window);
    WAIT_UNTIL(gtk_widget_get_width(widget) > 0);
    g_assert_true(gtk_widget_grab_focus(before));
    return window;
}

static void tab_to(GtkWindow *window, GtkWidget *target)
{
    g_assert_true(gtk_widget_child_focus(gtk_window_get_child(window), GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_window_get_focus(window) == target);
}

static void shortcut(GtkWidget *widget, const char *key)
{
    g_assert_true(gtk_widget_is_focus(widget));
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(list, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(controller))
            continue;
        GListModel *keys = G_LIST_MODEL(controller);
        for (guint j = 0; j < g_list_model_get_n_items(keys); j++) {
            g_autoptr(GtkShortcut) binding = g_list_model_get_item(keys, j);
            /* GTK 4.24's native menu trigger has more than two alternatives. */
            g_autofree char *trigger = gtk_shortcut_trigger_to_string(gtk_shortcut_get_trigger(binding));
            g_auto(GStrv) alternatives = g_strsplit(trigger, "|", -1);
            if (g_strv_contains((const char *const *)alternatives, key)) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(binding),
                    GTK_SHORTCUT_ACTION_EXCLUSIVE, widget, gtk_shortcut_get_arguments(binding)));
                return;
            }
        }
    }
    g_error("Missing shortcut %s", key);
}

static void menu(GtkWidget *widget, const char *key)
{
    shortcut(widget, key);
    GtkWidget *popup = gtk_widget_get_first_child(widget);
    g_assert_true(GTK_IS_POPOVER_MENU(popup));
    WAIT_UNTIL(gtk_widget_get_mapped(popup));
    g_assert_true(gtk_widget_is_ancestor(gtk_root_get_focus(gtk_widget_get_root(widget)), popup));
    gtk_popover_popdown(GTK_POPOVER(popup));
    g_assert_true(gtk_widget_is_focus(widget));
}

static void text_menus(void)
{
    g_autofree char *log = g_strnfill(5000, 'a');
    const char *texts[] = { "Visible output", log };
    for (guint i = 0; i < G_N_ELEMENTS(texts); i++) {
        GtkWidget *result = ioc_result_text(texts[i], NULL, "original", NULL);
        GtkWindow *window = show(result);
        GtkWidget *view = result;
        if (i) {
            view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(result));
            gtk_test_accessible_assert_property(view, GTK_ACCESSIBLE_PROPERTY_LABEL, "Scrollable text output");
            g_assert_true(gtk_text_view_get_cursor_visible(GTK_TEXT_VIEW(view)));
            g_assert_false(gtk_text_view_get_accepts_tab(GTK_TEXT_VIEW(view)));
        } else {
            gtk_test_accessible_assert_property(view, GTK_ACCESSIBLE_PROPERTY_LABEL, texts[i]);
        }
        tab_to(window, view);
        gtk_test_accessible_assert_property(view, GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Shift+F10 Menu");
        menu(view, i ? "Menu" : "<Shift>F10");
        g_assert_true(gtk_widget_activate_action(view, "output.copy-plain", NULL));
        g_assert_true(ioc_result_text(texts[i], NULL, NULL, result) == result);
        g_assert_false(gtk_widget_activate_action(view, "output.copy-plain", NULL));
        g_assert_null(gtk_widget_get_tooltip_text(view));
        g_assert_false(gtk_test_accessible_has_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS));
        gtk_window_destroy(window);
    }
}

static void animation(void)
{
    GtkWidget *slot = adw_clamp_new();
    g_autoptr(GArray) frames = g_array_new(FALSE, FALSE, sizeof(IocFrame));
    IocFrame frame = { .delay_ms = 10000 };
    g_array_append_val(frames, frame);
    g_array_append_val(frames, frame);
    ioc_animation_show(ADW_CLAMP(slot), gtk_picture_new(), 320, frames);
    GtkWindow *window = show(slot);
    GtkWidget *row = gtk_widget_get_last_child(adw_clamp_get_child(ADW_CLAMP(slot)));
    GtkWidget *button = gtk_widget_get_first_child(row);
    GtkWidget *scale = gtk_widget_get_next_sibling(button);
    tab_to(window, button);
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Play animation");
    shortcut(button, "space");
    WAIT_UNTIL(g_str_equal(gtk_button_get_label(GTK_BUTTON(button)), "Pause"));
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Pause animation");
    tab_to(window, scale);
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "Frame 1 of 2");
    shortcut(scale, "Right");
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "Frame 2 of 2");
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Play animation");
    gtk_window_destroy(window);
}

static void controls(void)
{
    const char *states = "[{\"_model_module\":\"@jupyter-widgets/controls\",\"_model_name\":\"CheckboxModel\","
                         "\"description\":\"Grid\",\"tooltip\":\"Show grid lines\"},"
                         "{\"_model_module\":\"@jupyter-widgets/controls\",\"_model_name\":\"CheckboxModel\","
                         "\"description\":\"\",\"tooltip\":\"Axes\"},"
                         "{\"_model_module\":\"@jupyter-widgets/controls\",\"_model_name\":\"IntSliderModel\","
                         "\"description\":\"  \",\"tooltip\":\" \"}]";
    g_autoptr(yyjson_doc) doc = yyjson_read(states, strlen(states), 0);
    yyjson_val *models = yyjson_doc_get_root(doc);
    GtkWidget *check = ioc_control_new(yyjson_arr_get(models, 0), NULL, NULL);
    GtkWidget *slider = ioc_control_new(yyjson_arr_get(models, 2), NULL, NULL);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), check);
    gtk_box_append(GTK_BOX(box), slider);
    GtkWindow *window = show(box);
    tab_to(window, check);
    gtk_test_accessible_assert_property(check, GTK_ACCESSIBLE_PROPERTY_LABEL, "Grid");
    gtk_test_accessible_assert_property(check, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Show grid lines");
    g_assert_true(ioc_control_update(check, yyjson_arr_get(models, 1)));
    gtk_test_accessible_assert_property(check, GTK_ACCESSIBLE_PROPERTY_LABEL, "Axes");
    g_assert_false(gtk_test_accessible_has_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION));
    shortcut(check, "space");
    g_assert_true(gtk_check_button_get_active(GTK_CHECK_BUTTON(check)));
    GtkWidget *scale = gtk_widget_get_next_sibling(gtk_widget_get_first_child(slider));
    tab_to(window, scale);
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, "Integer value");
    shortcut(scale, "Right");
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 1);
    gtk_window_destroy(window);
}

static void markdown(void)
{
    g_autoptr(IocNotebook) book = ioc_notebook_new();
    IocCell *cell = ioc_notebook_insert(book, 0, "markdown");
    g_assert_true(ioc_cell_set_source(cell, "## **A** &amp; B\n\n###### Deep\n\nBody\n\n- [x] Done", -1, NULL));
    g_autoptr(GtkWidget) box = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    ioc_markdown_show(GTK_BOX(box), cell);
    GtkWidget *heading = gtk_widget_get_first_child(box);
    gtk_test_accessible_assert_role(heading, GTK_ACCESSIBLE_ROLE_HEADING);
    gtk_test_accessible_assert_property(heading, GTK_ACCESSIBLE_PROPERTY_LEVEL, 2);
    gtk_test_accessible_assert_property(heading, GTK_ACCESSIBLE_PROPERTY_LABEL, "A & B");
    GtkWidget *deep = gtk_widget_get_next_sibling(heading);
    gtk_test_accessible_assert_property(deep, GTK_ACCESSIBLE_PROPERTY_LEVEL, 6);
    gtk_test_accessible_assert_role(gtk_widget_get_next_sibling(deep), GTK_ACCESSIBLE_ROLE_LABEL);
    GtkWidget *marker = gtk_widget_get_first_child(gtk_widget_get_last_child(box));
    gtk_test_accessible_assert_property(marker, GTK_ACCESSIBLE_PROPERTY_LABEL, "Completed task");
}

static gboolean plot_key(GtkWidget *area, guint key, GdkModifierType mods)
{
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(area);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(list, i);
        if (GTK_IS_EVENT_CONTROLLER_KEY(controller)) {
            gboolean handled = FALSE;
            g_signal_emit_by_name(controller, "key-pressed", key, 0u, mods, &handled);
            if (handled)
                return TRUE;
        }
    }
    return FALSE;
}

static void plot(void)
{
    if (!gdk_display_prepare_gl(gdk_display_get_default(), NULL)) {
        g_test_skip("Needs a GL display");
        return;
    }
    const char *json = "{\"data\":[{\"type\":\"surface\",\"z\":[[0,1,2],[3,4,5]]}]}";
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    GtkWidget *panel = ioc_viewer_new(yyjson_doc_get_root(doc), gtk_label_new("fallback"));
    GtkWindow *window = show(panel);
    WAIT_UNTIL(!ioc_result_pending(panel));
    GtkWidget *bar = gtk_widget_get_first_child(panel);
    GtkWidget *area = gtk_widget_get_next_sibling(bar);
    g_assert_true(GTK_IS_GL_AREA(area));
    WAIT_UNTIL(gtk_widget_get_width(area) > 0);
    tab_to(window, gtk_widget_get_last_child(bar));
    tab_to(window, area);
    gtk_test_accessible_assert_role(area, GTK_ACCESSIBLE_ROLE_IMG);
    gtk_test_accessible_assert_property(area, GTK_ACCESSIBLE_PROPERTY_HAS_POPUP, TRUE);
    const char *hint = gtk_widget_get_tooltip_text(area);
    g_assert_nonnull(strstr(hint, "Ctrl+scroll"));
    g_assert_nonnull(strstr(hint, "Escape"));
    gtk_test_accessible_assert_property(area, GTK_ACCESSIBLE_PROPERTY_HELP_TEXT, hint);
    g_assert_false(plot_key(area, GDK_KEY_Up, GDK_ALT_MASK));
    g_assert_false(plot_key(area, GDK_KEY_Tab, 0));
    g_assert_true(plot_key(area, GDK_KEY_Left, 0));
    g_assert_true(plot_key(area, GDK_KEY_Up, GDK_SHIFT_MASK));
    g_assert_true(plot_key(area, GDK_KEY_plus, GDK_SHIFT_MASK));
    g_assert_true(plot_key(area, GDK_KEY_minus, 0));
    g_assert_false(plot_key(area, GDK_KEY_Escape, 0));
    g_assert_true(plot_key(area, GDK_KEY_Home, 0));
    g_assert_true(plot_key(area, GDK_KEY_Page_Down, 0));
    int height;
    gtk_widget_get_size_request(area, NULL, &height);
    g_assert_cmpint(height, >, 340);
    menu(area, "<Shift>F10");
    menu(area, "Menu");
    gtk_window_destroy(window);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    adw_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/rich/text-menus", text_menus);
    g_test_add_func("/rich/animation", animation);
    g_test_add_func("/rich/controls", controls);
    g_test_add_func("/rich/markdown", markdown);
    g_test_add_func("/rich/plot", plot);
    return g_test_run();
}
