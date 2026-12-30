#include "window.h"
#include "results.h"
#include "gui-wait.h"

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 8, #condition)

static GtkWindow *open_window(void)
{
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_default_size(window, 480, 320);
    gtk_window_set_child(window, gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    gtk_window_present(window);
    return window;
}

static GtkWidget *show(GtkWindow *window, IocOutput *out, const char *type, const char *data)
{
    g_autofree char *content = g_strdup_printf("{\"transient\":{\"display_id\":\"m\"},\"data\":{%s}}", data);
    g_assert_true(ioc_output_push(out, type, content, NULL));
    GtkWidget *card = gtk_window_get_child(window);
    ioc_results_show(card, NULL, out);
    return g_object_get_data(G_OBJECT(card), "output");
}

static GtkWidget *ready(GtkWidget *box)
{
    GtkWidget *slot = gtk_widget_get_last_child(box);
    WAIT_UNTIL(!ioc_result_pending(slot));
    GtkWidget *child = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_nonnull(child);
    if (GTK_IS_SCROLLED_WINDOW(child)) {
        GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
        child = gtk_viewport_get_child(GTK_VIEWPORT(view));
    }
    WAIT_UNTIL(gtk_widget_get_mapped(child) && gtk_widget_get_width(child) > 0);
    return child;
}

/* Read synchronously so a staged replacement can't commit mid-assertion. */
static void check_clipboard(GtkWidget *widget, const char *expected)
{
    GdkClipboard *clipboard = gtk_widget_get_clipboard(widget);
    g_auto(GValue) value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(gdk_clipboard_get_content(clipboard), &value, NULL));
    g_assert_cmpstr(g_value_get_string(&value), ==, expected);
}

static void shortcut(GtkWidget *picture, const char *trigger)
{
    g_assert_true(gtk_widget_grab_focus(picture));
    g_autoptr(GtkShortcutTrigger) wanted = gtk_shortcut_trigger_parse_string(trigger);
    g_autoptr(GListModel) list = gtk_widget_observe_controllers(picture);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(list, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(controller))
            continue;
        GListModel *keys = G_LIST_MODEL(controller);
        for (guint j = 0; j < g_list_model_get_n_items(keys); j++) {
            g_autoptr(GtkShortcut) key = g_list_model_get_item(keys, j);
            if (gtk_shortcut_trigger_equal(gtk_shortcut_get_trigger(key), wanted)) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(key),
                    GTK_SHORTCUT_ACTION_EXCLUSIVE, picture, gtk_shortcut_get_arguments(key)));
                return;
            }
        }
    }
    g_error("Missing shortcut %s", trigger);
}

static GtkWidget *popup(GtkWidget *picture, gboolean keyboard, int count)
{
    g_assert_true(GTK_IS_PICTURE(picture));
    if (keyboard) {
        shortcut(picture, "Menu|<Shift>F10");
    } else {
        g_autoptr(GListModel) list = gtk_widget_observe_controllers(picture);
        for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
            g_autoptr(GtkEventController) click = g_list_model_get_item(list, i);
            if (GTK_IS_GESTURE_CLICK(click) &&
                gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(click)) == GDK_BUTTON_SECONDARY) {
                g_signal_emit_by_name(click, "pressed", 1, 3., 4.);
                break;
            }
        }
    }
    GtkWidget *menu = gtk_widget_get_first_child(picture);
    g_assert_true(GTK_IS_POPOVER_MENU(menu));
    WAIT_UNTIL(gtk_widget_get_mapped(menu));
    GdkRectangle rect;
    g_assert_true(gtk_popover_get_pointing_to(GTK_POPOVER(menu), &rect));
    if (keyboard) {
        GtkWidget *view = gtk_widget_get_parent(picture);
        graphene_point_t point;
        g_assert_true(gtk_widget_compute_point(picture, view, &GRAPHENE_POINT_INIT(rect.x, rect.y), &point));
        g_assert_cmpfloat_with_epsilon(point.x, gtk_widget_get_width(view) / 2., 1.);
    } else {
        g_assert_cmpint(rect.x, ==, 3);
    }
    GMenuModel *model = gtk_popover_menu_get_menu_model(GTK_POPOVER_MENU(menu));
    g_assert_cmpint(g_menu_model_get_n_items(model), ==, count);
    return menu;
}

static void copy_item(GtkWidget *menu, int index, const char *label, const char *text)
{
    GMenuModel *model = gtk_popover_menu_get_menu_model(GTK_POPOVER_MENU(menu));
    g_autofree char *name = NULL, *action = NULL;
    g_assert_true(g_menu_model_get_item_attribute(model, index, G_MENU_ATTRIBUTE_LABEL, "s", &name));
    g_assert_cmpstr(name, ==, label);
    g_assert_true(g_menu_model_get_item_attribute(model, index, G_MENU_ATTRIBUTE_ACTION, "s", &action));
    gtk_popover_popdown(GTK_POPOVER(menu));
    g_assert_true(gtk_widget_is_focus(gtk_widget_get_parent(menu)));
    g_assert_true(gtk_widget_activate_action(menu, action, NULL));
    check_clipboard(menu, text);
}

static void exact(void)
{
    GtkWindow *window = open_window();
    g_autoptr(IocOutput) out = ioc_output_new();
    GtkWidget *box = show(window, out, "execute_result",
        "\"image/png\":\"?\",\"text/latex\":[\"  \\t\\\\[\",\"x_i^2 < y\\\\]\\n\"],"
        "\"text/plain\":[\"<b>π</b> &amp;\\r\\n\",\"\\u001b[31mred\\u001b[0m  \"],"
        "\"text/html\":\"<i>ignore me</i>\",\"application/json\":{\"source\":\"not code\"}");
    g_clear_pointer(&out, ioc_output_free);
    GtkWidget *picture = ready(box);
    const char *tex = "  \t\\[x_i^2 < y\\]\n";
    copy_item(popup(picture, FALSE, 2), 0, "Copy LaTeX", tex);
    copy_item(popup(picture, TRUE, 2), 1, "Copy Plain Text", "<b>π</b> &amp;\r\n\033[31mred\033[0m  ");
    shortcut(picture, "<Control>c");
    check_clipboard(picture, tex);
    gtk_window_destroy(window);
}

static void wide(void)
{
    GtkWindow *window = open_window();
    g_autoptr(IocOutput) out = ioc_output_new();
    const char *tex = "a_1+b_1+c_1+d_1+e_1+f_1+g_1+h_1+i_1+j_1+k_1+l_1+m_1+"
                      "n_1+o_1+p_1+q_1+r_1+s_1+t_1+u_1+v_1+w_1+x_1+y_1+z_1";
    g_autofree char *data = g_strdup_printf("\"text/latex\":\"%s\",\"text/plain\":\"sum\"", tex);
    GtkWidget *picture = ready(show(window, out, "display_data", data));
    GtkWidget *view = gtk_widget_get_parent(picture);
    GtkAdjustment *pan = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
    double end = gtk_adjustment_get_upper(pan) - gtk_adjustment_get_page_size(pan);
    g_assert_cmpfloat(end, >, 0);
    gtk_adjustment_set_value(pan, end);
    graphene_point_t origin;
    WAIT_UNTIL(gtk_widget_compute_point(picture, view, &GRAPHENE_POINT_INIT(0, 0), &origin) && origin.x < 0);
    copy_item(popup(picture, TRUE, 2), 1, "Copy Plain Text", "sum");
    shortcut(picture, "<Control>c");
    check_clipboard(picture, tex);
    g_assert_cmpfloat(gtk_adjustment_get_value(pan), ==, end);
    gtk_window_destroy(window);
}

static void alternatives(void)
{
    GtkWindow *window = open_window();
    g_autoptr(IocOutput) out = ioc_output_new();
    GtkWidget *box = show(window, out, "display_data", "\"text/latex\":\"\\\\unknown{x}\",\"text/plain\":\"<i>literal</i>\"");
    GtkWidget *fallback = ready(box);
    g_assert_true(gtk_label_get_selectable(GTK_LABEL(fallback)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(fallback)), ==, "<i>literal</i>");
    g_assert_false(gtk_widget_activate_action(fallback, "math.copy-latex", NULL));
    show(window, out, "display_data", "\"text/latex\":\"x\",\"image/svg+xml\":"
         "\"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='12'/>\"");
    GtkWidget *image = ready(box);
    g_assert_true(GTK_IS_PICTURE(image));
    g_assert_false(gtk_widget_activate_action(image, "math.copy-latex", NULL));

    g_autofree char *large = g_strnfill(64 * 1024, 'a');
    g_autofree char *over = g_strdup_printf("\"text/plain\":[\"%s\",\"!\"]", large);
    const char *missing[] = { "\"text/html\":\"<b>not plain</b>\"", "\"text/plain\":[\"x\",3,\"y\"]",
                              "\"text/plain\":\"x\\u0000y\"", over };
    GtkWidget *picture = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(missing); i++) {
        g_autofree char *data = g_strconcat("\"text/latex\":\"$$x$$\",", missing[i], NULL);
        show(window, out, "display_data", data);
        picture = ready(box);
        g_assert_true(gtk_widget_activate_action(picture, "math.copy-latex", NULL));
        g_assert_false(gtk_widget_activate_action(picture, "math.copy-plain", NULL));
    }
    /* The preview budget is exhausted, but the exact sibling still fits. */
    g_autofree char *limit = g_strdup_printf("\"text/latex\":\"x\",\"text/plain\":\"%s\"", large);
    show(window, out, "display_data", limit);
    GtkWidget *both = ready(box);
    copy_item(popup(picture, TRUE, 1), 0, "Copy LaTeX", "$$x$$");
    copy_item(popup(both, FALSE, 2), 1, "Copy Plain Text", large);
    gtk_window_destroy(window);
}

static void replacements(void)
{
    GtkWindow *window = open_window();
    g_autoptr(IocOutput) out = ioc_output_new();
    GtkWidget *box = show(window, out, "display_data", "\"text/latex\":\"x\",\"text/plain\":\"first\"");
    g_autoptr(GtkWidget) old = g_object_ref(ready(box));
    show(window, out, "update_display_data", "\"text/latex\":\"y\",\"text/plain\":\"discarded\"");
    show(window, out, "update_display_data", "\"text/latex\":\"$z$\",\"text/plain\":\"last\"");
    g_assert_true(ioc_result_pending(gtk_widget_get_first_child(box)));
    g_assert_true(gtk_widget_activate_action(old, "math.copy-plain", NULL));
    check_clipboard(old, "first");
    WAIT_UNTIL(!ioc_result_pending(gtk_widget_get_first_child(box)));
    GtkWidget *current = ready(box);
    g_assert_false(gtk_widget_get_mapped(old));
    copy_item(popup(current, TRUE, 2), 1, "Copy Plain Text", "last");
    gtk_widget_activate_action(old, "math.copy-latex", NULL);
    check_clipboard(current, "last");
    copy_item(popup(current, FALSE, 2), 0, "Copy LaTeX", "$z$");
    g_autoptr(GtkWidget) menu = g_object_ref(popup(current, TRUE, 2));
    show(window, out, "update_display_data", "\"text/latex\":\"w\"");
    g_assert_true(ioc_output_push(out, "clear_output", "{}", NULL));
    ioc_results_show(gtk_window_get_child(window), NULL, out);
    g_assert_null(gtk_widget_get_first_child(box));
    g_assert_null(gtk_widget_get_parent(menu));
    check_clipboard(GTK_WIDGET(window), "$z$");
    gtk_window_destroy(window);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    adw_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    g_test_add_func("/math-copy/exact", exact);
    g_test_add_func("/math-copy/wide", wide);
    g_test_add_func("/math-copy/alternatives", alternatives);
    g_test_add_func("/math-copy/replacements", replacements);
    return g_test_run();
}
