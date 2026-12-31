#include "control.h"
#include "test-tools.h"

#include <math.h>
#include <string.h>

#define MODEL(name) "\"_model_module\":\"@jupyter-widgets/controls\",\"_model_name\":\"" name "Model\""
#define INT_SLIDER MODEL("IntSlider") ",\"continuous_update\":false,\"min\":-5,\"max\":11,\"step\":2"
#define CHOICES ",\"_options_labels\":[\"same\",\"same\",\"<x> & π\"]"
#define GRID MODEL("SelectionSlider") ",\"_options_labels\":[\"A\",\"B\",\"C\",\"D\",\"E\"],\"index\":2"

typedef struct {
    GtkWidget *root;
    guint count;
    IocControlEdit edit, previous;
    char last[256];
} Changes;

static void changed(GtkWidget *root, IocControlEdit edit, const char *json, gpointer data)
{
    Changes *changes = data;
    g_assert_true(changes->root == root);
    changes->count++;
    changes->previous = changes->edit;
    changes->edit = edit;
    if (edit == IOC_CONTROL_CLICK) {
        g_assert_null(json);
    } else {
        g_assert_nonnull(json);
        g_strlcpy(changes->last, json, sizeof changes->last);
    }
}

/* Exercise raw notebook numbers on construction and parsed numbers on updates. */
static GtkWidget *create(const char *json, Changes *changes)
{
    yyjson_doc *doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(doc);
    GtkWidget *root = ioc_control_new(yyjson_doc_get_root(doc), changed, changes);
    yyjson_doc_free(doc);
    if (root) {
        changes->root = g_object_ref_sink(root);
        g_assert_cmpuint(changes->count, ==, 0);
    }
    return root;
}

static gboolean update(GtkWidget *root, const char *json)
{
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    g_assert_nonnull(doc);
    gboolean ok = ioc_control_update(root, yyjson_doc_get_root(doc));
    yyjson_doc_free(doc);
    return ok;
}

static void assert_state(const char *json, gboolean valid, gboolean waiting)
{
    const yyjson_read_flag flags[] = { 0, YYJSON_READ_NUMBER_AS_RAW };
    for (guint i = 0; i < G_N_ELEMENTS(flags); i++) {
        yyjson_doc *doc = yyjson_read(json, strlen(json), flags[i]);
        g_assert_nonnull(doc);
        yyjson_val *state = yyjson_doc_get_root(doc);
        g_assert_cmpint(ioc_control_valid(state), ==, valid);
        g_assert_cmpint(ioc_control_waiting(state), ==, waiting);
        yyjson_doc_free(doc);
    }
}

static GtkWidget *input(GtkWidget *root)
{
    g_assert_true(GTK_IS_BOX(root));
    GtkWidget *label = gtk_widget_get_first_child(root);
    g_assert_true(GTK_IS_LABEL(label));
    return gtk_widget_get_next_sibling(label);
}

static void int_slider(void)
{
    Changes changes = {0};
    g_autoptr(GtkWidget) root = create("{" INT_SLIDER ",\"value\":1,\"description\":\"<b>a_b</b>\","
                                      "\"description_allow_html\":true,\"tooltip\":\"<test>\"}", &changes);
    GtkWidget *scale = input(root);
    GtkLabel *label = GTK_LABEL(gtk_widget_get_first_child(root));
    GtkLabel *readout = GTK_LABEL(gtk_widget_get_next_sibling(scale));
    g_assert_true(GTK_IS_SCALE(scale));
    g_assert_false(ioc_control_continuous(root));
    g_assert_false(gtk_label_get_use_markup(label));
    g_assert_cmpstr(gtk_label_get_text(label), ==, "<b>a_b</b>");
    g_assert_cmpstr(gtk_widget_get_tooltip_text(scale), ==, "<test>");
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, "<b>a_b</b>");
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "1");
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 1);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_FORWARD);
    g_assert_cmpuint(changes.count, ==, 1);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "3");
    gboolean handled = FALSE;
    g_signal_emit_by_name(scale, "change-value", GTK_SCROLL_JUMP, 6.8, &handled);
    g_assert_true(handled);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "7");
    g_assert_cmpstr(changes.last, ==, "7");
    gtk_range_set_value(GTK_RANGE(scale), 7.2);
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 7);

    g_assert_false(update(root, "{" INT_SLIDER ",\"value\":12,\"description\":\"bad\"}"));
    g_assert_false(update(root, "{" MODEL("FloatSlider") "}"));
    g_assert_false(ioc_control_continuous(root));
    g_assert_cmpstr(gtk_label_get_text(label), ==, "<b>a_b</b>");
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 7);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":23,\"min\":21,\"max\":30,"
                               "\"orientation\":\"vertical\",\"disabled\":true,\"readout\":false}"));
    g_assert_false(gtk_widget_is_sensitive(scale));
    g_assert_true(ioc_control_continuous(root));
    g_assert_false(gtk_widget_get_visible(GTK_WIDGET(readout)));
    g_assert_false(gtk_widget_get_visible(GTK_WIDGET(label)));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(scale)), ==, GTK_ORIENTATION_VERTICAL);
    g_assert_true(gtk_range_get_inverted(GTK_RANGE(scale)));
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 23);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(gtk_range_get_adjustment(GTK_RANGE(scale))), ==, 1);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_FORWARD);
    g_assert_cmpuint(changes.count, ==, 2);
}

static void slider_keyboard(void)
{
    Changes changes = {0};
    const char *state = "{" MODEL("IntSlider") ",\"value\":50}";
    g_autoptr(GtkWidget) root = create(state, &changes);
    GtkWidget *scale = input(root);
    g_assert_true(ioc_control_continuous(root));
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_FORWARD);
    g_assert_cmpstr(changes.last, ==, "51");

    /* Keyboard edits have no pending pointer release. */
    g_assert_true(update(root, state));
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, 50);
    g_assert_cmpuint(changes.count, ==, 1);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_BACKWARD);
    g_assert_cmpstr(changes.last, ==, "49");
    g_assert_cmpuint(changes.count, ==, 2);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_PAGE_FORWARD);
    g_assert_cmpstr(changes.last, ==, "59");
}

static void float_slider(void)
{
    Changes changes = {0};
    g_autoptr(GtkWidget) root = create("{" MODEL("FloatSlider") ",\"value\":1.0,\"step\":0.25,\"max\":5.0}", &changes);
    GtkRange *scale = GTK_RANGE(input(root));
    GtkLabel *readout = GTK_LABEL(gtk_widget_get_last_child(root));
    g_assert_true(ioc_control_continuous(root));
    g_assert_false(ioc_control_continuous(GTK_WIDGET(scale)));
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "1.00");
    gtk_range_set_value(scale, 2.49);
    g_assert_cmpstr(changes.last, ==, "2.5");
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "2.50");
    g_assert_true(update(root, "{" MODEL("FloatSlider") ",\"step\":null,\"value\":1.25,\"readout_format\":\".3f\"}"));
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "1.250");
    gtk_range_set_value(scale, 1.2345678901234567);
    g_assert_cmpstr(changes.last, ==, "1.2345678901234567");
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "1.235");
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(update(root, "{" MODEL("FloatSlider") ",\"value\":-2,\"min\":-2,\"max\":-2}"));
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, -2);
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(update(root, "{" MODEL("FloatSlider") ",\"value\":1,\"min\":-1,\"max\":1,\"step\":0.1}"));
    gtk_range_set_value(scale, 0.01);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 0);
    g_assert_cmpfloat(g_ascii_strtod(changes.last, NULL), ==, 0);
    g_assert_true(update(root, "{" MODEL("FloatSlider") ",\"value\":1,\"min\":-0.99,\"max\":1,\"step\":0.1}"));
    gtk_range_set_value(scale, 0);
    g_assert_cmpfloat_with_epsilon(gtk_range_get_value(scale), 0.01, 1e-15);
}

static void pointer_timeout(gpointer action)
{
    g_error("No Broadway acknowledgement for %s", (const char *)action);
}

static void pointer(GSubprocess *driver, GMainLoop *loop, const char *action, int x, int y)
{
    GOutputStream *stream = g_subprocess_get_stdin_pipe(driver);
    g_assert_true(g_output_stream_printf(stream, NULL, NULL, NULL, "%s %d %d\n", action, x, y));
    guint timeout = g_timeout_add_once(5000, pointer_timeout, (gpointer)action);
    g_main_loop_run(loop);  /* The driver follows each event with a key release. */
    g_source_remove(timeout);
}

static void slider_drag(void)
{
    Changes changes = {0};
    const char *center = "{" MODEL("IntSlider") ",\"value\":50}";
    g_autoptr(GtkWidget) root = create(center, &changes);
    GtkRange *scale = GTK_RANGE(input(root));
    GtkLabel *readout = GTK_LABEL(gtk_widget_get_last_child(root));
    GtkWidget *window = gtk_window_new();
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(window), 400, 80);
    gtk_window_set_child(GTK_WINDOW(window), root);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(keys, "key-released", G_CALLBACK(g_main_loop_quit), loop);
    gtk_widget_add_controller(window, keys);
    gtk_window_present(GTK_WINDOW(window));
    gtk_test_widget_wait_for_draw(window);
    graphene_rect_t bounds;
    g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(scale), window, &bounds));
    int x = bounds.origin.x + bounds.size.width / 2, y = bounds.origin.y + bounds.size.height / 2;
    g_autofree char *tool = test_tool("control-pointer");
    g_autoptr(GSubprocess) driver = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE, NULL, tool, NULL);
    g_assert_nonnull(driver);

    /* Updates between motions and after the last motion must not move the thumb. */
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x + 60, y);
    double first = gtk_range_get_value(scale);
    g_assert_cmpfloat(first, >, 50);
    g_assert_cmpuint(changes.count, ==, 1);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":15}"));
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, first);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, changes.last);
    g_assert_cmpuint(changes.count, ==, 1);

    pointer(driver, loop, "move", x + 120, y);
    double final = gtk_range_get_value(scale);
    g_assert_cmpfloat(final, >, first);
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":20}"));
    g_assert_cmpuint(changes.count, ==, 2);
    pointer(driver, loop, "release", x + 120, y);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, final);
    g_assert_cmpuint(changes.count, ==, 3);
    g_assert_cmpfloat(g_ascii_strtod(changes.last, NULL), ==, final);

    /* Release-only edits preview locally and send once. */
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":50,\"continuous_update\":false}"));
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 50);
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x - 60, y);
    final = gtk_range_get_value(scale);
    g_assert_cmpfloat(final, <, 50);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":12,\"continuous_update\":false}"));
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, final);
    g_assert_cmpuint(changes.count, ==, 3);
    pointer(driver, loop, "release", x - 60, y);
    g_assert_cmpuint(changes.count, ==, 4);
    g_assert_cmpfloat(g_ascii_strtod(changes.last, NULL), ==, final);

    /* A matching update needs no duplicate final callback. */
    g_assert_true(update(root, center));
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x + 60, y);
    g_assert_cmpuint(changes.count, ==, 5);
    g_autofree char *ack = g_strdup_printf("{" MODEL("IntSlider") ",\"value\":%s}", changes.last);
    g_assert_true(update(root, ack));
    pointer(driver, loop, "release", x + 60, y);
    g_assert_cmpuint(changes.count, ==, 5);

    /* A press without an edit isn't an instruction to overwrite the model. */
    g_assert_true(update(root, center));
    pointer(driver, loop, "press", x, y);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":25}"));
    pointer(driver, loop, "release", x, y);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 25);
    g_assert_cmpuint(changes.count, ==, 5);

    /* Losing sensitivity cancels rather than publishing an outstanding edit. */
    g_assert_true(update(root, center));
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x + 60, y);
    g_assert_cmpuint(changes.count, ==, 6);
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"value\":21}"));
    gtk_widget_set_sensitive(root, FALSE);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 21);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "21");
    pointer(driver, loop, "release", x + 60, y);
    g_assert_cmpuint(changes.count, ==, 6);

    /* A wheel notch is one edit, even when a page exceeds the whole domain. */
    gtk_widget_set_sensitive(root, TRUE);
    changes.count = 0;
    g_assert_true(update(root, "{" MODEL("IntSlider") ",\"min\":1,\"max\":10,\"value\":5,\"continuous_update\":false}"));
    pointer(driver, loop, "up", x, y);
    g_assert_cmpstr(changes.last, ==, "6");
    pointer(driver, loop, "down", x, y);
    g_assert_cmpstr(changes.last, ==, "5");
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(update(root, "{" INT_SLIDER ",\"value\":9}"));
    pointer(driver, loop, "up", x, y);
    pointer(driver, loop, "up", x, y);
    g_assert_cmpstr(changes.last, ==, "11");
    g_assert_cmpuint(changes.count, ==, 3);
    pointer(driver, loop, "down", x, y);
    g_assert_cmpstr(changes.last, ==, "9");

    /* Reuse the first Broadway surface: the driver targets surface ID 1. */
    Changes choices = {0};
    const char *release = "{" GRID ",\"continuous_update\":false}";
    g_autoptr(GtkWidget) grid = create(release, &choices);
    scale = GTK_RANGE(input(grid));
    readout = GTK_LABEL(gtk_widget_get_last_child(grid));
    gtk_window_set_child(GTK_WINDOW(window), grid);
    /* The input-only Broadway driver doesn't acknowledge rendered frames. */
    gtk_widget_allocate(window, gtk_widget_get_width(window), gtk_widget_get_height(window), -1, NULL);
    g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(scale), window, &bounds));
    x = bounds.origin.x + bounds.size.width / 2;
    y = bounds.origin.y + bounds.size.height / 2;
    int step = bounds.size.width / 4;
    pointer(driver, loop, "move", x, y);  /* Pick the new child before pressing. */
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x + step, y);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "D");
    g_assert_true(update(grid, release));
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 3);
    g_assert_cmpuint(choices.count, ==, 0);
    pointer(driver, loop, "release", x + step, y);
    g_assert_cmpuint(choices.count, ==, 1);
    g_assert_cmpint(choices.edit, ==, IOC_CONTROL_INDEX);
    g_assert_cmpstr(choices.last, ==, "3");

    g_assert_true(update(grid, "{" GRID "}"));
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x - step, y);
    g_assert_cmpuint(choices.count, ==, 2);
    g_assert_cmpstr(choices.last, ==, "1");
    pointer(driver, loop, "release", x - step, y);
    g_assert_cmpuint(choices.count, ==, 2);

    /* A same-sized option replacement invalidates an unsent drag. */
    g_assert_true(update(grid, release));
    pointer(driver, loop, "press", x, y);
    pointer(driver, loop, "move", x + step, y);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 3);
    g_assert_true(update(grid, "{" MODEL("SelectionSlider") ",\"_options_labels\":[\"A\",\"B\",\"C\",\"X\",\"E\"],"
                               "\"index\":1,\"continuous_update\":false}"));
    pointer(driver, loop, "release", x + step, y);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "B");
    g_assert_cmpuint(choices.count, ==, 2);

    pointer(driver, loop, "up", x, y);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 2);
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "C");
    g_assert_cmpuint(choices.count, ==, 3);
    g_assert_cmpint(choices.edit, ==, IOC_CONTROL_INDEX);

    g_assert_true(g_output_stream_close(g_subprocess_get_stdin_pipe(driver), NULL, NULL));
    g_assert_true(g_subprocess_wait_check(driver, NULL, NULL));
    gtk_window_destroy(GTK_WINDOW(window));
}

static void buttons(void)
{
    Changes changes = {0};
    g_autoptr(GtkWidget) check = create("{" MODEL("Checkbox") ",\"description\":\"_on\",\"value\":true}", &changes);
    g_assert_false(ioc_control_continuous(check));
    g_assert_cmpstr(gtk_check_button_get_label(GTK_CHECK_BUTTON(check)), ==, "_on");
    g_assert_true(gtk_check_button_get_active(GTK_CHECK_BUTTON(check)));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), FALSE);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "false");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
    g_assert_cmpstr(changes.last, ==, "true");
    g_assert_true(update(check, "{" MODEL("Checkbox") ",\"disabled\":true}"));
    g_assert_false(gtk_check_button_get_active(GTK_CHECK_BUTTON(check)));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
    g_assert_cmpuint(changes.count, ==, 2);

    Changes clicks = {0};
    g_autoptr(GtkWidget) button = create("{" MODEL("Button") ",\"description\":\"<Go>\"}", &clicks);
    g_assert_false(ioc_control_continuous(button));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "<Go>");
    g_signal_emit_by_name(button, "clicked");
    g_signal_emit_by_name(button, "clicked");
    g_assert_cmpint(clicks.edit, ==, IOC_CONTROL_CLICK);
    g_assert_true(update(button, "{" MODEL("Button") ",\"description\":\"Stop\",\"disabled\":true}"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Stop");
    g_signal_emit_by_name(button, "clicked");
    g_assert_cmpuint(clicks.count, ==, 2);
}

static void int_text(void)
{
    Changes changes = {0};
    g_autoptr(GtkWidget) root = create("{" MODEL("BoundedIntText") ",\"_view_name\":\"IntTextView\","
                                      "\"min\":-10,\"max\":10,\"step\":3,\"value\":2}", &changes);
    GtkSpinButton *spin = GTK_SPIN_BUTTON(input(root));
    GtkEditable *entry = GTK_EDITABLE(spin);
    gtk_test_accessible_assert_property(spin, GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, -10.0);
    gtk_test_accessible_assert_property(spin, GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, 10.0);
    gtk_editable_set_text(entry, "-8");
    g_assert_cmpuint(changes.count, ==, 0);
    gtk_spin_button_update(spin);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "-8");
    g_signal_emit_by_name(spin, "change-value", GTK_SCROLL_STEP_UP);
    g_assert_cmpstr(changes.last, ==, "-5");
    gtk_editable_set_text(entry, "99");
    gtk_spin_button_update(spin);
    g_assert_cmpstr(changes.last, ==, "10");
    gtk_editable_set_text(entry, "1.5");
    gtk_spin_button_update(spin);
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "10");
    gtk_spin_button_set_value(spin, 1.5);
    g_assert_cmpfloat(gtk_spin_button_get_value(spin), ==, 10);
    g_assert_true(update(root, "{" MODEL("BoundedIntText") ",\"value\":0,\"disabled\":true}"));
    gtk_spin_button_set_value(spin, 5);
    g_assert_cmpuint(changes.count, ==, 3);

    Changes wide = {0};
    g_autoptr(GtkWidget) integer = create("{" MODEL("IntText") ",\"value\":-9007199254740991}", &wide);
    spin = GTK_SPIN_BUTTON(input(integer));
    gtk_editable_set_text(GTK_EDITABLE(spin), "9007199254740991");
    gtk_spin_button_update(spin);
    g_assert_cmpstr(wide.last, ==, "9007199254740991");
    gtk_editable_set_text(GTK_EDITABLE(spin), "9007199254740993");
    gtk_spin_button_update(spin);
    g_assert_cmpuint(wide.count, ==, 1);
}

static void float_text(void)
{
    Changes changes = {0};
    g_autoptr(GtkWidget) root = create("{" MODEL("BoundedFloatText") ",\"step\":null,\"continuous_update\":true}", &changes);
    GtkSpinButton *spin = GTK_SPIN_BUTTON(input(root));
    GtkEditable *entry = GTK_EDITABLE(spin);
    g_assert_true(ioc_control_continuous(root));
    gtk_editable_set_text(entry, "1.250");
    g_assert_cmpstr(changes.last, ==, "1.25");
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "1.250");
    gtk_spin_button_update(spin);
    const char *invalid[] = { "", "-", "1e", "NaN", "Infinity", "1e999", "1e-999", "0x10", "3.14x" };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        gtk_editable_set_text(entry, invalid[i]);
        gtk_spin_button_update(spin);
        g_assert_cmpfloat(gtk_spin_button_get_value(spin), ==, 1.25);
    }
    g_assert_true(update(root, "{" MODEL("BoundedFloatText") ",\"value\":3.125,\"step\":0.25}"));
    g_assert_cmpuint(changes.count, ==, 1);
    g_assert_false(ioc_control_continuous(root));
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "3.125");
    gtk_spin_button_spin(spin, GTK_SPIN_STEP_FORWARD, 0);
    g_assert_cmpstr(changes.last, ==, "3.375");

    Changes small = {0};
    g_autoptr(GtkWidget) real = create("{" MODEL("FloatText") ",\"step\":null}", &small);
    spin = GTK_SPIN_BUTTON(input(real));
    gtk_editable_set_text(GTK_EDITABLE(spin), "-1.25e-15");
    gtk_spin_button_update(spin);
    g_assert_cmpfloat(g_ascii_strtod(small.last, NULL), ==, -1.25e-15);
    g_assert_cmpuint(small.count, ==, 1);
}

static void dropdown(void)
{
    Changes changes = {0};
    const char *initial = "{" MODEL("Dropdown") CHOICES ",\"index\":2,\"description\":\"ID\"}";
    assert_state(initial, TRUE, FALSE);
    g_autoptr(GtkWidget) root = create(initial, &changes);
    GtkDropDown *drop = GTK_DROP_DOWN(input(root));
    gtk_test_accessible_assert_property(drop, GTK_ACCESSIBLE_PROPERTY_LABEL, "ID");
    g_assert_false(ioc_control_continuous(root));
    GtkStringList *options = GTK_STRING_LIST(gtk_drop_down_get_model(drop));
    g_assert_cmpstr(gtk_string_list_get_string(options, 2), ==, "<x> & π");
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, 2);
    gtk_drop_down_set_selected(drop, 0);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_INDEX);
    g_assert_cmpstr(changes.last, ==, "0");
    gtk_drop_down_set_selected(drop, 1);
    g_assert_cmpstr(changes.last, ==, "1");
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(update(root, "{" MODEL("Dropdown") CHOICES ",\"index\":1,\"disabled\":true}"));
    g_assert_true(options == GTK_STRING_LIST(gtk_drop_down_get_model(drop)));
    gtk_drop_down_set_selected(drop, 0);

    const char *shrink = "{" MODEL("Dropdown") ",\"_options_labels\":[\"only\"],\"index\":1}";
    assert_state(shrink, FALSE, TRUE);
    g_assert_true(update(root, shrink));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(drop)));
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, 1);
    gtk_drop_down_set_selected(drop, 0);
    const char *remap = "{" MODEL("Dropdown") ",\"_options_labels\":[\"only\"],\"index\":0}";
    g_assert_true(update(root, remap));
    g_assert_true(update(root, remap));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(drop)));
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, 0);
    g_assert_true(update(root, "{" MODEL("Dropdown") ",\"_options_labels\":[],\"index\":0}"));
    g_assert_false(gtk_widget_is_sensitive(root));
    const char *empty = "{" MODEL("Dropdown") ",\"_options_labels\":[],\"index\":null}";
    assert_state(empty, TRUE, FALSE);
    g_assert_true(update(root, empty));
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, GTK_INVALID_LIST_POSITION);
    g_assert_true(update(root, "{" MODEL("Dropdown") CHOICES ",\"index\":null}"));
    g_assert_true(gtk_widget_is_sensitive(root));
    /* The null row follows the wire choices, never shifting their indices. */
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, 3);
    g_assert_cmpuint(changes.count, ==, 2);
    gtk_drop_down_set_selected(drop, 1);
    g_assert_cmpstr(changes.last, ==, "1");
    gtk_drop_down_set_selected(drop, 3);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_INDEX);
    g_assert_cmpstr(changes.last, ==, "null");
    g_assert_cmpuint(changes.count, ==, 4);
    g_assert_false(update(root, "{" MODEL("Dropdown") ",\"_options_labels\":[42],\"index\":0}"));
    g_assert_cmpuint(gtk_drop_down_get_selected(drop), ==, 3);
}

static void radios(void)
{
    Changes changes = {0};
    const char *missing = "{" MODEL("RadioButtons") CHOICES ",\"index\":3}";
    assert_state(missing, FALSE, TRUE);
    g_autoptr(GtkWidget) root = create(missing, &changes);
    GtkWidget *box = input(root);
    g_assert_true(GTK_IS_BOX(box));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(box)), ==, GTK_ORIENTATION_VERTICAL);
    GtkCheckButton *first = GTK_CHECK_BUTTON(gtk_widget_get_first_child(box));
    GtkCheckButton *second = GTK_CHECK_BUTTON(gtk_widget_get_next_sibling(GTK_WIDGET(first)));
    GtkCheckButton *last = GTK_CHECK_BUTTON(gtk_widget_get_last_child(box));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(first)));
    gtk_check_button_set_active(first, TRUE);
    const char *none = "{" MODEL("RadioButtons") CHOICES ",\"index\":null,\"description\":\"Fit\","
                       "\"orientation\":\"horizontal\"}";
    assert_state(none, TRUE, FALSE);
    g_assert_true(update(root, none));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(box)), ==, GTK_ORIENTATION_HORIZONTAL);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(first)));
    g_assert_false(gtk_check_button_get_active(first));
    g_assert_cmpstr(gtk_check_button_get_label(last), ==, "<x> & π");
    gtk_test_accessible_assert_property(box, GTK_ACCESSIBLE_PROPERTY_LABEL, "Fit");
    gtk_test_accessible_assert_property(last, GTK_ACCESSIBLE_PROPERTY_LABEL, "<x> & π");
    g_assert_true(gtk_widget_activate(GTK_WIDGET(first)));
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_INDEX);
    g_assert_cmpstr(changes.last, ==, "0");
    g_assert_true(gtk_widget_activate(GTK_WIDGET(second)));
    g_assert_false(gtk_check_button_get_active(first));
    g_assert_true(gtk_check_button_get_active(second));
    g_assert_cmpstr(changes.last, ==, "1");
    g_assert_cmpuint(changes.count, ==, 2);
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(box);
    gboolean handled = FALSE;
    for (guint i = 0; !handled && i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) controller = g_list_model_get_item(controllers, i);
        if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
            g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Delete, 0, 0, &handled);
    }
    g_assert_true(handled);
    g_assert_false(gtk_check_button_get_active(second));
    g_assert_cmpstr(changes.last, ==, "null");
    g_assert_true(update(root, none));
    g_assert_false(gtk_check_button_get_active(second));
    g_assert_true(update(root, "{" MODEL("RadioButtons") ",\"_options_labels\":[\"_new\"],\"index\":0}"));
    g_assert_true(GTK_WIDGET(first) == gtk_widget_get_last_child(box));
    g_assert_true(gtk_check_button_get_active(first));
    g_assert_cmpstr(gtk_check_button_get_label(first), ==, "_new");
    g_assert_true(update(root, "{" MODEL("RadioButtons") ",\"_options_labels\":[],\"index\":null}"));
    g_assert_null(gtk_widget_get_first_child(box));
    g_assert_cmpuint(changes.count, ==, 3);
}

static void selection_slider(void)
{
    Changes changes = {0};
    const char *empty = "{" MODEL("SelectionSlider") ",\"_options_labels\":[],\"index\":0}";
    assert_state(empty, FALSE, TRUE);
    g_autoptr(GtkWidget) root = create(empty, &changes);
    GtkRange *scale = GTK_RANGE(input(root));
    GtkLabel *readout = GTK_LABEL(gtk_widget_get_last_child(root));
    g_assert_true(GTK_IS_SCALE(scale));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "");
    const char *grid = "{" MODEL("SelectionSlider") CHOICES ",\"index\":0,\"description\":\"Grid\","
                       "\"continuous_update\":false}";
    assert_state(grid, TRUE, FALSE);
    g_assert_true(update(root, grid));
    g_assert_false(ioc_control_continuous(root));
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, "Grid");
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_FORWARD);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_INDEX);
    g_assert_cmpstr(changes.last, ==, "1");
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "same");
    gtk_range_set_value(scale, 1.7);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, 2);
    g_assert_cmpstr(changes.last, ==, "2");
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "<x> & π");
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "<x> & π");
    g_assert_true(update(root, "{" MODEL("SelectionSlider") ",\"_options_labels\":[\"Fine\"],\"index\":2}"));
    g_assert_false(gtk_widget_is_sensitive(root));
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "");
    g_assert_true(update(root, "{" MODEL("SelectionSlider") ",\"_options_labels\":[\"Fine\"],\"index\":0,"
                               "\"orientation\":\"vertical\",\"readout\":false}"));
    g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(scale)), ==, GTK_ORIENTATION_VERTICAL);
    g_assert_true(gtk_range_get_inverted(scale));
    g_assert_true(ioc_control_continuous(root));
    g_assert_cmpstr(gtk_label_get_text(readout), ==, "Fine");
    g_assert_false(gtk_widget_get_visible(GTK_WIDGET(readout)));
    g_assert_true(update(root, "{" GRID ",\"disabled\":true}"));
    gtk_range_set_value(scale, 3);
    g_assert_cmpuint(changes.count, ==, 2);
}

static void entry_continuous(void)
{
    Changes changes = {0};
    const char *initial = "{" MODEL("Text") ",\"value\":\"y\",\"placeholder\":\"<π> & _\",\"description\":\"label\"}";
    assert_state(initial, TRUE, FALSE);
    g_autoptr(GtkWidget) root = create(initial, &changes);
    GtkEditable *entry = GTK_EDITABLE(input(root));
    g_assert_true(GTK_IS_ENTRY(entry));
    g_assert_true(ioc_control_continuous(root));
    g_assert_cmpstr(gtk_entry_get_placeholder_text(GTK_ENTRY(entry)), ==, "<π> & _");
    gtk_test_accessible_assert_property(entry, GTK_ACCESSIBLE_PROPERTY_LABEL, "label");
    gtk_editable_set_text(entry, "Δ <&> \"\\");
    g_assert_cmpuint(changes.count, ==, 1);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "\"Δ <&> \\\"\\\\\"");
    gtk_editable_set_text(entry, "");
    g_assert_cmpstr(changes.last, ==, "\"\"");
    g_assert_cmpuint(changes.count, ==, 2);

    GtkEditable *delegate = gtk_editable_get_delegate(entry);
    g_signal_emit_by_name(delegate, "preedit-changed", "あ");
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpuint(changes.count, ==, 2);
    g_signal_emit_by_name(delegate, "preedit-changed", "");
    gtk_editable_set_text(entry, "あΔπx");
    g_assert_cmpuint(changes.count, ==, 3);
    g_assert_cmpstr(changes.last, ==, "\"あΔπx\"");
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_SUBMIT);
    g_assert_cmpstr(changes.last, ==, "\"あΔπx\"");
    g_assert_cmpuint(changes.count, ==, 4);

    gtk_editable_select_region(entry, 4, 1);
    g_assert_true(update(root, "{" MODEL("Text") ",\"value\":\"あΔπx\"}"));
    int start, end;
    g_assert_true(gtk_editable_get_selection_bounds(entry, &start, &end));
    g_assert_cmpint(start, ==, 1);
    g_assert_cmpint(end, ==, 4);
    g_assert_cmpint(gtk_editable_get_position(delegate), ==, 1);
    g_assert_true(update(root, "{" MODEL("Text") ",\"value\":\"πΔ\"}"));
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "πΔ");
    g_assert_true(gtk_editable_get_selection_bounds(entry, &start, &end));
    g_assert_cmpint(start, ==, 1);
    g_assert_cmpint(end, ==, 2);
    g_assert_cmpint(gtk_editable_get_position(delegate), ==, 1);
    g_assert_false(update(root, "{" MODEL("Text") ",\"value\":false}"));
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "πΔ");
    g_assert_true(update(root, "{" MODEL("Text") ",\"value\":\"πΔ\",\"disabled\":true}"));
    gtk_editable_set_text(entry, "no");
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpuint(changes.count, ==, 4);
}

static void entry_commit(void)
{
    Changes changes = {0};
    const char *manual = "{" MODEL("Text") ",\"continuous_update\":false,\"value\":\"y\"}";
    g_autoptr(GtkWidget) root = create(manual, &changes);
    GtkWidget *entry = input(root);
    g_assert_false(ioc_control_continuous(root));
    GtkWidget *window = gtk_window_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget *other = gtk_button_new();
    gtk_box_append(GTK_BOX(box), root);
    gtk_box_append(GTK_BOX(box), other);
    gtk_window_set_child(GTK_WINDOW(window), box);
    gtk_window_present(GTK_WINDOW(window));
    gtk_test_widget_wait_for_draw(window);
    g_assert_true(gtk_widget_grab_focus(entry));
    gtk_editable_set_text(GTK_EDITABLE(entry), "π");
    g_assert_true(update(root, manual));
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "π");
    g_assert_cmpuint(changes.count, ==, 0);
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_cmpint(changes.previous, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "\"π\"");
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_SUBMIT);
    g_assert_true(gtk_widget_grab_focus(other));
    g_assert_cmpuint(changes.count, ==, 2);
    g_assert_true(gtk_widget_grab_focus(entry));
    g_signal_emit_by_name(entry, "activate");
    g_assert_cmpuint(changes.count, ==, 3);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_SUBMIT);
    gtk_editable_set_text(GTK_EDITABLE(entry), "blur");
    g_assert_cmpuint(changes.count, ==, 3);
    g_assert_true(gtk_widget_grab_focus(other));
    g_assert_cmpuint(changes.count, ==, 4);
    g_assert_cmpint(changes.edit, ==, IOC_CONTROL_VALUE);
    g_assert_cmpstr(changes.last, ==, "\"blur\"");
    g_assert_true(gtk_widget_grab_focus(entry));
    gtk_editable_set_text(GTK_EDITABLE(entry), "draft");
    g_assert_true(update(root, "{" MODEL("Text") ",\"continuous_update\":false,\"value\":\"new\",\"disabled\":true}"));
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "new");
    g_assert_true(gtk_widget_grab_focus(other));
    g_assert_cmpuint(changes.count, ==, 4);
    gtk_window_destroy(GTK_WINDOW(window));
}

static void limits(void)
{
    g_autofree char *large = g_strnfill(4095, 'a');
    g_autofree char *label = g_strdup_printf("{" MODEL("Dropdown") ",\"_options_labels\":[\"%sπ\"],\"index\":0}", large);
    assert_state(label, FALSE, FALSE);
    g_autofree char *value = g_strdup_printf("{" MODEL("Text") ",\"value\":\"%sπ\"}", large);
    assert_state(value, FALSE, FALSE);
    g_autofree char *placeholder = g_strdup_printf("{" MODEL("Text") ",\"placeholder\":\"%sπ\"}", large);
    assert_state(placeholder, FALSE, FALSE);
    Changes changes = {0};
    g_autoptr(GtkWidget) root = create("{" MODEL("Text") ",\"value\":\"x\"}", &changes);
    GtkEditable *entry = GTK_EDITABLE(input(root));
    int position = 1;
    gtk_editable_insert_text(entry, large, -1, &position);
    g_assert_cmpuint(strlen(gtk_editable_get_text(entry)), ==, 4096);
    g_assert_cmpuint(changes.count, ==, 1);
    gtk_editable_insert_text(entry, "π", -1, &position);
    g_assert_cmpuint(strlen(gtk_editable_get_text(entry)), ==, 4096);
    g_assert_cmpuint(changes.count, ==, 1);

    g_assert_true(update(root, "{" MODEL("Text") ",\"value\":\"old\",\"continuous_update\":false}"));
    gtk_editable_set_text(entry, "draft");
    position = 5;
    gtk_editable_insert_text(entry, large, -1, &position);
    g_assert_cmpstr(gtk_editable_get_text(entry), ==, "draft");
    g_assert_cmpuint(changes.count, ==, 1);

    g_autoptr(GString) labels = g_string_new(NULL);
    for (guint i = 0; i < 1025; i++) {
        g_string_append(labels, i ? ",\"\"" : "\"\"");
        if (i == 64) {
            g_autofree char *radios = g_strdup_printf("{" MODEL("RadioButtons") ",\"_options_labels\":[%s],\"index\":0}",
                                                      labels->str);
            assert_state(radios, FALSE, FALSE);
        }
    }
    g_autofree char *many = g_strdup_printf("{" MODEL("Dropdown") ",\"_options_labels\":[%s],\"index\":0}", labels->str);
    assert_state(many, FALSE, FALSE);
    g_string_truncate(labels, 0);
    for (guint i = 0; i < 9; i++)
        g_string_append_printf(labels, "%s\"%s\"", i ? "," : "", large);
    g_autofree char *total = g_strdup_printf("{" MODEL("SelectionSlider") ",\"_options_labels\":[%s],\"index\":9}",
                                            labels->str);
    assert_state(total, FALSE, FALSE);
}

static void malformed(void)
{
    const char *bad[] = {
        "null", "[]", "{}", "{\"_model_name\":\"IntSliderModel\"}",
        "{" MODEL("SelectionRangeSlider") "}", "{" MODEL("Button") ",\"_model_module_version\":\"3.0.0\"}",
        "{" MODEL("Button") ",\"_view_module\":null}", "{" MODEL("Button") ",\"_view_module_version\":2}",
        "{" MODEL("Checkbox") ",\"value\":1}", "{" MODEL("Button") ",\"description\":\"x\\u0000y\"}",
        "{" MODEL("Button") ",\"disabled\":null}", "{" MODEL("IntSlider") ",\"max\":9007199254740993}",
        "{" MODEL("IntSlider") ",\"min\":-9007199254740992}", "{" MODEL("IntSlider") ",\"value\":1.0}",
        "{" MODEL("IntText") ",\"value\":18446744073709551615}", "{" MODEL("IntText") ",\"step\":null}",
        "{" MODEL("IntSlider") ",\"step\":0}", "{" MODEL("FloatSlider") ",\"step\":-0.1}",
        "{" MODEL("FloatSlider") ",\"continuous_update\":1}", "{" MODEL("FloatSlider") ",\"readout_format\":\"%n\"}",
        "{" MODEL("FloatSlider") ",\"min\":-1e308,\"max\":1e308}", "{" MODEL("FloatSlider") ",\"step\":1e-300}",
        "{" MODEL("BoundedFloatText") ",\"value\":101}", "{" MODEL("BoundedIntText") ",\"min\":1,\"max\":0}",
        "{" MODEL("Dropdown") ",\"index\":0}", "{" MODEL("Dropdown") CHOICES "}",
        "{" MODEL("Dropdown") CHOICES ",\"index\":-1}", "{" MODEL("Dropdown") CHOICES ",\"index\":0.0}",
        "{" MODEL("Dropdown") CHOICES ",\"index\":1e0}", "{" MODEL("Dropdown") CHOICES ",\"index\":true}",
        "{" MODEL("Dropdown") CHOICES ",\"index\":18446744073709551615}",
        "{" MODEL("Dropdown") ",\"_options_labels\":[\"a\\u0000b\"],\"index\":1}",
        "{" MODEL("Dropdown") ",\"_options_labels\":[null],\"index\":null}",
        "{" MODEL("RadioButtons") ",\"_options_labels\":{},\"index\":0}",
        "{" MODEL("RadioButtons") CHOICES ",\"index\":4,\"orientation\":\"diagonal\"}",
        "{" MODEL("SelectionSlider") CHOICES ",\"index\":null}",
        "{" MODEL("SelectionSlider") CHOICES ",\"index\":4,\"continuous_update\":1}",
        "{" MODEL("SelectionSlider") ",\"_options_labels\":[],\"index\":0,\"readout\":null}",
        "{" MODEL("Text") ",\"placeholder\":42}", "{" MODEL("Text") ",\"value\":false}",
        "{" MODEL("Text") ",\"value\":\"x\\u0000y\"}", "{" MODEL("Text") ",\"value\":\"x\\ny\"}",
        "{" MODEL("Text") ",\"continuous_update\":null}", "{" MODEL("Text") ",\"_view_name\":\"PasswordView\"}",
    };
    Changes changes = {0};
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        assert_state(bad[i], FALSE, FALSE);
        g_assert_null(create(bad[i], &changes));
    }
    g_assert_null(create("{" MODEL("FloatText") ",\"value\":1e9999}", &changes));
    const char *json = "{" MODEL("FloatText") ",\"value\":0}";
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    yyjson_val *state = yyjson_doc_get_root(doc);
    yyjson_val *value = yyjson_obj_get(state, "value");
    yyjson_set_real(value, NAN);
    g_assert_null(ioc_control_new(state, NULL, NULL));
    yyjson_set_real(value, INFINITY);
    g_assert_null(ioc_control_new(state, NULL, NULL));
    yyjson_doc_free(doc);
    g_assert_false(ioc_control_valid(NULL));
    g_assert_false(ioc_control_waiting(NULL));
    g_assert_null(ioc_control_new(NULL, NULL, NULL));
    g_assert_false(ioc_control_update(NULL, NULL));
    g_assert_false(ioc_control_continuous(NULL));
}

static void detached(void)
{
    Changes changes = {0};
    GtkWidget *root = create("{" INT_SLIDER "}", &changes);
    g_autoptr(GtkWidget) scale = g_object_ref(input(root));
    g_object_unref(root);
    gtk_range_set_value(GTK_RANGE(scale), 5);
    g_assert_cmpuint(changes.count, ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    gtk_init();
    g_test_add_func("/control/int-slider", int_slider);
    g_test_add_func("/control/float-slider", float_slider);
    g_test_add_func("/control/slider-keyboard", slider_keyboard);
    g_test_add_func("/control/buttons", buttons);
    g_test_add_func("/control/int-text", int_text);
    g_test_add_func("/control/float-text", float_text);
    g_test_add_func("/control/dropdown", dropdown);
    g_test_add_func("/control/radios", radios);
    g_test_add_func("/control/selection-slider", selection_slider);
    g_test_add_func("/control/entry-continuous", entry_continuous);
    g_test_add_func("/control/limits", limits);
    g_test_add_func("/control/malformed", malformed);
    g_test_add_func("/control/detached", detached);
    if (g_getenv("IOC_CONTROL_POINTER"))
        g_test_add_func("/control/slider-drag", slider_drag);
    g_test_add_func("/control/entry-commit", entry_commit);
    return g_test_run();
}
