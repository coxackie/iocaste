#include "range-control.h"
#include "nbjson.h"

#include <math.h>
#include <string.h>

#define MODEL(name) "\"_model_module\":\"@jupyter-widgets/controls\",\"_model_name\":\"" name "Model\""
#define INT MODEL("IntRangeSlider")
#define FLOAT MODEL("FloatRangeSlider")
#define ROWS INT ",\"_view_name\":\"IntRangeSliderView\",\"description\":\"Rows\",\"max\":10,\"step\":1"

typedef struct {
    GtkWidget *root;
    GtkRange *scale[2];
    gboolean integer;
    guint count;
    double last[2];
} Edits;

static void changed(GtkWidget *root, IocControlEdit edit, const char *json, gpointer data)
{
    Edits *edits = data;
    g_assert_true(root == edits->root);
    g_assert_cmpint(edit, ==, IOC_CONTROL_VALUE);
    g_assert_nonnull(json);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    yyjson_val *pair = yyjson_doc_get_root(doc);
    g_assert_cmpuint(yyjson_arr_size(pair), ==, 2);
    for (guint i = 0; i < 2; i++) {
        yyjson_val *v = yyjson_arr_get(pair, i);
        g_assert_true(edits->integer ? yyjson_is_int(v) : yyjson_is_real(v));
        edits->last[i] = yyjson_get_num(v);
    }
    g_assert_cmpfloat(edits->last[0], <=, edits->last[1]);
    edits->count++;
}

static void collect_scales(GtkWidget *widget, Edits *edits, guint *count)
{
    if (GTK_IS_SCALE(widget)) {
        g_assert_cmpuint(*count, <, 2);
        edits->scale[(*count)++] = GTK_RANGE(widget);
    }
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
        collect_scales(child, edits, count);
}

static GtkWidget *create(const char *json, Edits *edits)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_val *state = yyjson_doc_get_root(doc);
    g_assert_true(ioc_range_valid(state));
    g_assert_true(ioc_control_valid(state));
    edits->integer = yyjson_equals_str(yyjson_obj_get(state, "_model_name"), "IntRangeSliderModel");
    GtkWidget *root = ioc_control_new(state, changed, edits);
    g_assert_true(GTK_IS_BOX(root));
    g_assert_true(g_object_is_floating(root));
    g_assert_true(GTK_IS_LABEL(gtk_widget_get_first_child(root)));
    edits->root = g_object_ref_sink(root);
    guint count = 0;
    collect_scales(root, edits, &count);
    g_assert_cmpuint(count, ==, 2);
    g_assert_cmpuint(edits->count, ==, 0);
    return root;
}

static gboolean update(Edits *edits, const char *json)
{
    guint before = edits->count;
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    g_assert_nonnull(doc);
    gboolean ok = ioc_control_update(edits->root, yyjson_doc_get_root(doc));
    g_assert_cmpuint(edits->count, ==, before);
    return ok;
}

static void expect(Edits *edits, guint count, double low, double high)
{
    g_assert_cmpuint(edits->count, ==, count);
    g_assert_cmpfloat(edits->last[0], ==, low);
    g_assert_cmpfloat(edits->last[1], ==, high);
    g_assert_cmpfloat(gtk_range_get_value(edits->scale[0]), ==, low);
    g_assert_cmpfloat(gtk_range_get_value(edits->scale[1]), ==, high);
}

static GtkLabel *readout(GtkRange *scale)
{
    return GTK_LABEL(gtk_widget_get_next_sibling(GTK_WIDGET(scale)));
}

static void rows(void)
{
    Edits a = {0}, b = {0};
    const char *initial = "{" ROWS ",\"value\":[2,8]}";
    g_autoptr(GtkWidget) first = create(initial, &a);
    g_autoptr(GtkWidget) second = create(initial, &b);
    g_assert_true(ioc_control_continuous(first));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(first))), ==, "Rows");
    gtk_test_accessible_assert_property(a.scale[0], GTK_ACCESSIBLE_PROPERTY_LABEL, "Rows: Low");
    gtk_test_accessible_assert_property(a.scale[1], GTK_ACCESSIBLE_PROPERTY_LABEL, "Rows: High");
    for (guint i = 0; i < 2; i++)
        g_assert_true(gtk_widget_get_focusable(GTK_WIDGET(a.scale[i])));
    g_signal_emit_by_name(a.scale[0], "move-slider", GTK_SCROLL_STEP_FORWARD);
    expect(&a, 1, 3, 8);
    g_signal_emit_by_name(a.scale[1], "move-slider", GTK_SCROLL_STEP_BACKWARD);
    expect(&a, 2, 3, 7);
    g_assert_true(update(&b, "{" ROWS ",\"value\":[3,7]}"));
    g_assert_cmpfloat(gtk_range_get_value(b.scale[0]), ==, 3);
    g_assert_cmpfloat(gtk_range_get_value(b.scale[1]), ==, 7);
    gtk_range_set_value(b.scale[1], 6);
    expect(&b, 1, 3, 6);
    g_assert_true(update(&a, "{" ROWS ",\"value\":[3,6]}"));
    for (guint i = 0; i < 40; i++) {
        double low = i % 2 ? 3 : 2, high = i % 2 ? 6 : 7;
        gtk_range_set_value(a.scale[0], low);
        expect(&a, 3 + 2 * i, low, i % 2 ? 7 : 6);
        gtk_range_set_value(a.scale[1], high);
        expect(&a, 4 + 2 * i, low, high);
    }
}

static void signed_domain(void)
{
    Edits e = {0};
    g_autoptr(GtkWidget) root = create("{" INT ",\"min\":-9,\"max\":11,\"step\":2,\"value\":[-5,5]}", &e);
    gboolean handled = FALSE;
    g_signal_emit_by_name(e.scale[0], "change-value", GTK_SCROLL_JUMP, -3.4, &handled);
    g_assert_true(handled);
    expect(&e, 1, -3, 5);
    gtk_range_set_value(e.scale[0], 11);
    expect(&e, 2, 5, 5);
    gtk_range_set_value(e.scale[1], -9);
    expect(&e, 2, 5, 5);
    g_signal_emit_by_name(e.scale[0], "move-slider", GTK_SCROLL_STEP_BACKWARD);
    expect(&e, 3, 3, 5);
    gtk_range_set_value(e.scale[1], -9);
    expect(&e, 4, 3, 3);
    g_assert_true(update(&e, "{" INT ",\"min\":-30,\"max\":-10,\"step\":2,\"value\":[-30,-30]}"));
    gtk_range_set_value(e.scale[1], -10);
    expect(&e, 5, -30, -10);
    gtk_range_set_value(e.scale[0], -10);
    expect(&e, 6, -10, -10);
    g_assert_true(update(&e, "{" INT ",\"min\":-4,\"max\":-4,\"value\":[-4,-4]}"));
    gtk_range_set_value(e.scale[0], 1);
    g_assert_cmpfloat(gtk_range_get_value(e.scale[0]), ==, -4);
    g_assert_cmpfloat(gtk_range_get_value(e.scale[1]), ==, -4);
    g_assert_cmpuint(e.count, ==, 6);

    /* The peer can be between ticks. A clamped readout must not show a
     * step beyond the other endpoint. */
    g_assert_true(update(&e, "{" INT ",\"step\":3,\"value\":[0,5]}"));
    gtk_range_set_value(e.scale[0], 9);
    expect(&e, 7, 5, 5);
    g_assert_cmpstr(gtk_label_get_text(readout(e.scale[0])), ==, "5");
    g_assert_true(update(&e, "{" INT ",\"step\":3,\"value\":[4,9]}"));
    gtk_range_set_value(e.scale[1], 0);
    expect(&e, 8, 4, 4);
    g_assert_cmpstr(gtk_label_get_text(readout(e.scale[1])), ==, "4");
}

static void fractional(void)
{
    Edits e = {0};
    g_autoptr(GtkWidget) root = create("{" FLOAT ",\"_view_name\":\"FloatRangeSliderView\",\"continuous_update\":false,"
                                       "\"max\":10.0,\"step\":0.5,\"value\":[2.0,8e0],\"readout_format\":\".2f\"}", &e);
    g_assert_false(ioc_control_continuous(root));
    gtk_test_accessible_assert_property(e.scale[0], GTK_ACCESSIBLE_PROPERTY_LABEL, "Low");
    gtk_test_accessible_assert_property(e.scale[1], GTK_ACCESSIBLE_PROPERTY_LABEL, "High");
    g_signal_emit_by_name(e.scale[0], "move-slider", GTK_SCROLL_STEP_BACKWARD);
    expect(&e, 1, 1.5, 8);
    gtk_range_set_value(e.scale[1], 6.59);
    expect(&e, 2, 1.5, 6.5);
    g_assert_cmpstr(gtk_label_get_text(readout(e.scale[0])), ==, "1.50");
    g_assert_cmpstr(gtk_label_get_text(readout(e.scale[1])), ==, "6.50");
    g_assert_true(update(&e, "{" FLOAT ",\"min\":-2,\"max\":2,\"value\":[-1.125,1.25],\"step\":null,\"readout_format\":\".3f\"}"));
    gtk_range_set_value(e.scale[0], -1.2345678901234567);
    expect(&e, 3, -1.2345678901234567, 1.25);
    g_assert_cmpstr(gtk_label_get_text(readout(e.scale[0])), ==, "-1.235");
    gtk_range_set_value(e.scale[1], -2);
    expect(&e, 4, -1.2345678901234567, -1.2345678901234567);
    g_assert_true(update(&e, "{" FLOAT ",\"min\":-1,\"max\":1,\"value\":[-0.375,0.5],\"step\":0.25}"));
    gtk_range_set_value(e.scale[1], 0.02);
    expect(&e, 5, -0.375, 0);
}

static void refresh(void)
{
    Edits e = {0};
    g_autoptr(GtkWidget) root = create("{" ROWS ",\"value\":[1,6]}", &e);
    GtkWidget *label = gtk_widget_get_first_child(root);
    g_assert_true(update(&e, "{" INT ",\"description\":\"<b>Δ</b>\",\"tooltip\":\"<tip>\",\"disabled\":true,"
                             "\"orientation\":\"vertical\",\"readout\":false,\"continuous_update\":false,"
                             "\"min\":20,\"max\":40,\"step\":4,\"value\":[24,32]}"));
    g_assert_false(gtk_label_get_use_markup(GTK_LABEL(label)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, "<b>Δ</b>");
    g_assert_false(ioc_range_continuous(root));
    g_assert_false(gtk_widget_is_sensitive(root));
    for (guint i = 0; i < 2; i++) {
        GtkRange *scale = e.scale[i];
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
        g_assert_false(gtk_widget_get_visible(GTK_WIDGET(readout(scale))));
        g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(scale)), ==, "<tip>");
        g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(scale)), ==, GTK_ORIENTATION_VERTICAL);
        g_assert_true(gtk_range_get_inverted(scale));
        g_assert_cmpfloat(gtk_adjustment_get_step_increment(gtk_range_get_adjustment(scale)), ==, 4);
        g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_FORWARD);
        g_assert_cmpfloat(gtk_range_get_value(scale), ==, i ? 32 : 24);
    }
    gtk_test_accessible_assert_property(e.scale[1], GTK_ACCESSIBLE_PROPERTY_LABEL, "<b>Δ</b>: High");
    g_assert_cmpuint(e.count, ==, 0);
    g_assert_true(update(&e, "{" INT ",\"value\":[0,50]}"));
    g_assert_true(ioc_range_continuous(root));
    g_assert_false(gtk_widget_get_visible(label));
    g_assert_true(gtk_widget_get_visible(GTK_WIDGET(readout(e.scale[0]))));
    g_assert_false(gtk_range_get_inverted(e.scale[0]));
    g_signal_emit_by_name(e.scale[0], "move-slider", GTK_SCROLL_STEP_FORWARD);
    expect(&e, 1, 1, 50);
}

static void malformed(void)
{
    const char *bad[] = {
        "null", "[]", "{}", "{" INT "}", "{" INT ",\"value\":1}", "{" INT ",\"value\":[1]}",
        "{" INT ",\"value\":[1,2,3]}", "{" INT ",\"value\":[null,2]}", "{" INT ",\"value\":[1,\"2\"]}",
        "{" INT ",\"value\":[1,2.0]}", "{" INT ",\"value\":[2,1]}", "{" INT ",\"value\":[-1,2]}",
        "{" INT ",\"value\":[1,101],\"description\":\"bad\",\"disabled\":true}",
        "{" INT ",\"value\":[1,3],\"max\":9007199254740992}", "{" INT ",\"value\":[1,2],\"step\":0}",
        "{" INT ",\"value\":[1,3],\"_view_name\":\"IntSliderView\"}", "{" INT ",\"value\":[1,2],\"_view_module_version\":\"3.0.0\"}",
        "{\"_model_name\":\"IntRangeSliderModel\",\"value\":[1,2]}", "{" INT ",\"value\":[1,2],\"description\":\"a\\u0000b\"}",
        "{" INT ",\"value\":[1,2],\"orientation\":\"reversed\"}", "{" INT ",\"value\":[1,2],\"readout_format\":\"%n\"}",
        "{" INT ",\"value\":[1,2],\"continuous_update\":0}", "{" INT ",\"value\":[1,2],\"disabled\":[]}",
        "{" FLOAT ",\"value\":[1,1e9999]}", "{" FLOAT ",\"value\":[true,2]}", "{" FLOAT ",\"value\":[1.2,1.1]}",
        "{" FLOAT ",\"value\":[1,2],\"min\":-1e308,\"max\":1e308}", "{" FLOAT ",\"value\":[1,2],\"step\":1e-300}"
    };
    Edits e = {0};
    g_autoptr(GtkWidget) root = create("{" ROWS ",\"value\":[2,8]}", &e);
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(yyjson_doc) doc = yyjson_read(bad[i], strlen(bad[i]), YYJSON_READ_NUMBER_AS_RAW);
        g_assert_nonnull(doc);
        yyjson_val *state = yyjson_doc_get_root(doc);
        g_assert_false(ioc_range_valid(state));
        g_assert_null(ioc_control_new(state, NULL, NULL));
        g_assert_false(ioc_control_update(root, state));
    }
    const char *other = "{" FLOAT ",\"value\":[1,2]}";
    g_assert_false(update(&e, other));
    g_assert_false(update(&e, "{" MODEL("IntSlider") ",\"value\":3}"));
    g_autoptr(yyjson_doc) doc = yyjson_read(other, strlen(other), 0);
    yyjson_val *state = yyjson_doc_get_root(doc);
    yyjson_val *high = yyjson_arr_get(yyjson_obj_get(state, "value"), 1);
    yyjson_set_real(high, NAN);
    g_assert_false(ioc_range_valid(state));
    yyjson_set_real(high, INFINITY);
    g_assert_false(ioc_range_valid(state));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(root))), ==, "Rows");
    g_assert_cmpfloat(gtk_range_get_value(e.scale[0]), ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(e.scale[1]), ==, 8);
    g_signal_emit_by_name(e.scale[0], "move-slider", GTK_SCROLL_STEP_FORWARD);
    expect(&e, 1, 3, 8);
}

static void identity(void)
{
    const char *json = "{" INT ",\"value\":[1,3]}";
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    yyjson_val *state = yyjson_doc_get_root(doc);
    g_assert_null(ioc_range_new(NULL, NULL, NULL));
    g_assert_false(ioc_range_continuous(NULL));
    g_assert_false(ioc_range_update(NULL, state));
    Edits e = {0};
    GtkWidget *root = create(json, &e);
    g_autoptr(GtkWidget) endpoint = g_object_ref(gtk_widget_get_parent(GTK_WIDGET(e.scale[0])));
    g_assert_false(ioc_range_continuous(endpoint));
    g_assert_false(ioc_range_update(endpoint, state));
    g_assert_false(ioc_range_continuous(GTK_WIDGET(e.scale[1])));
    g_assert_false(ioc_range_update(GTK_WIDGET(e.scale[1]), state));
    g_object_unref(root);
    gtk_range_set_value(e.scale[0], 2);
    g_assert_cmpuint(e.count, ==, 0);
}

typedef struct {
    GtkWidget *window;
    GSubprocess *driver;
    GMainLoop *loop;
    int center, width, y;
} Pointer;

static void pointer_timeout(gpointer action)
{
    g_error("No Broadway acknowledgement for %s", (const char *)action);
}

static void pointer(Pointer *p, const char *action, int x)
{
    GOutputStream *stream = g_subprocess_get_stdin_pipe(p->driver);
    g_assert_true(g_output_stream_printf(stream, NULL, NULL, NULL, "%s %d %d\n", action, x, p->y));
    guint timeout = g_timeout_add_once(5000, pointer_timeout, (gpointer)action);
    g_main_loop_run(p->loop);  /* A key release acknowledges each dispatched pointer event. */
    g_source_remove(timeout);
}

static int press_thumb(Pointer *p, GtkRange *scale)
{
    /* Moving the peer changes the thumb's position. Flush pending layout at
     * the current size; the input-only driver doesn't acknowledge frames. */
    gtk_widget_allocate(p->window, gtk_widget_get_width(p->window), gtk_widget_get_height(p->window), -1, NULL);
    GtkWidget *widget = GTK_WIDGET(scale);
    graphene_point_t origin;
    g_assert_true(gtk_widget_compute_point(widget, p->window, &GRAPHENE_POINT_INIT(0, 0), &origin));
    p->width = gtk_widget_get_width(widget);
    p->center = origin.x + p->width / 2;
    p->y = origin.y + gtk_widget_get_height(widget) / 2;
    int start, end;
    gtk_range_get_slider_range(scale, &start, &end);
    int x = origin.x + (start + end) / 2;
    double before = gtk_range_get_value(scale);
    pointer(p, "move", x);
    pointer(p, "press", x);
    g_assert_cmpfloat(gtk_range_get_value(scale), ==, before);
    return x;
}

static void drag_state(Edits *e, gboolean continuous, int low, int high)
{
    g_autofree char *json = g_strdup_printf("{%s,\"min\":-12,\"max\":12,\"continuous_update\":%s,\"value\":[%d,%d]}",
                                           e->integer ? INT : FLOAT ",\"step\":0.5", continuous ? "true" : "false", low, high);
    g_assert_true(update(e, json));
}

static void drag_refresh(Pointer *p, Edits *e, gboolean continuous)
{
    guint count = e->count;
    drag_state(e, continuous, -4, 4);
    press_thumb(p, e->scale[0]);
    int x = p->center + p->width * (e->integer ? 4 : 3) / 32;
    pointer(p, "move", x);
    double first = e->integer ? -2 : -2.5;
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, first);
    if (continuous)
        expect(e, ++count, first, 4);
    g_assert_cmpuint(e->count, ==, count);
    drag_state(e, continuous, -8, 4);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, first);

    x += p->width / 8;
    pointer(p, "move", x);
    double final = e->integer ? 0 : -0.5;
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, final);
    if (continuous)
        expect(e, ++count, final, 4);
    g_assert_cmpuint(e->count, ==, count);

    /* Supersede the baseline and move the peer after the last motion. The
     * release must pair the held thumb with the new peer, never the old one. */
    drag_state(e, continuous, -6, 6);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, final);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[1]), ==, 6);
    g_assert_cmpstr(gtk_label_get_text(readout(e->scale[0])), ==, e->integer ? "0" : "-0.50");
    pointer(p, "release", x);
    expect(e, count + 1, final, 6);
}

typedef enum { LEFT = -1, CENTER = 0, RIGHT = 1 } Target;

static void drag_to(Pointer *p, Edits *e, guint end, Target target, double low, double high)
{
    guint before = e->count;
    press_thumb(p, e->scale[end]);
    int x = p->center + target * (p->width / 2 + 4);  /* Past the trough, still inside the scale. */
    pointer(p, "move", x);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, low);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[1]), ==, high);
    g_assert_cmpuint(e->count, ==, before + ioc_control_continuous(e->root));
    pointer(p, "release", x);
    expect(e, before + 1, low, high);
}

static void drag_range(Pointer *p, Edits *e, gboolean continuous)
{
    g_test_message("%s range: %s", e->integer ? "Integer" : "Float", continuous ? "continuous" : "release-only");
    drag_refresh(p, e, continuous);
    /* Alternate without resets. Dragging beyond either peer must stop at
     * equality, not swap endpoints or lock the next gesture. */
    drag_to(p, e, 0, RIGHT, 6, 6);
    drag_to(p, e, 1, RIGHT, 6, 12);
    drag_to(p, e, 0, CENTER, 0, 12);
    for (guint i = 0; i < 3; i++) {
        drag_to(p, e, 1, LEFT, 0, 0);
        drag_to(p, e, 0, LEFT, -12, 0);
        drag_to(p, e, 1, RIGHT, -12, 12);
        drag_to(p, e, 0, CENTER, 0, 12);
    }

    /* A peer refresh can also overtake a preview. Do not publish from the
     * refresh, but commit the clamped thumb against the new pair on release. */
    drag_state(e, continuous, -4, 4);
    guint count = e->count;
    press_thumb(p, e->scale[1]);
    int x = p->center - p->width / 4;
    pointer(p, "move", x);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[1]), ==, 0);
    if (continuous)
        expect(e, ++count, -4, 0);
    g_assert_cmpuint(e->count, ==, count);
    drag_state(e, continuous, 2, 8);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, 2);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[1]), ==, 2);
    g_assert_cmpstr(gtk_label_get_text(readout(e->scale[1])), ==, e->integer ? "2" : "2.00");
    pointer(p, "release", x);
    expect(e, count + 1, 2, 2);
    drag_to(p, e, 0, LEFT, -12, 2);

    /* In contrast, just holding the thumb during a crossing refresh isn't
     * an edit. Release must restore the model and the peer's full travel. */
    drag_state(e, continuous, -4, 4);
    count = e->count;
    x = press_thumb(p, e->scale[0]);
    drag_state(e, continuous, -8, -6);
    pointer(p, "release", x);
    g_assert_cmpuint(e->count, ==, count);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[0]), ==, -8);
    g_assert_cmpfloat(gtk_range_get_value(e->scale[1]), ==, -6);
    drag_to(p, e, 1, LEFT, -8, -8);
}

static void slider_drag(void)
{
    /* The Broadway driver targets surface 1, so exercise both models in one window. */
    Edits rows = {0}, interval = {0};
    g_autoptr(GtkWidget) integers = create("{" INT ",\"value\":[0,12]}", &rows);
    g_autoptr(GtkWidget) decimals = create("{" FLOAT ",\"value\":[0,12]}", &interval);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_append(GTK_BOX(box), integers);
    gtk_box_append(GTK_BOX(box), decimals);
    GtkWidget *window = gtk_window_new();
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(window), 520, -1);
    gtk_window_set_child(GTK_WINDOW(window), box);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_swapped(keys, "key-released", G_CALLBACK(g_main_loop_quit), loop);
    gtk_widget_add_controller(window, keys);
    gtk_window_present(GTK_WINDOW(window));
    gtk_test_widget_wait_for_draw(window);
    g_autoptr(GSubprocess) driver = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE, NULL,
                                                    "python3", "-B", "tests/control-pointer.py", NULL);
    g_assert_nonnull(driver);
    Pointer p = { .window = window, .driver = driver, .loop = loop };
    drag_range(&p, &rows, FALSE);
    drag_range(&p, &interval, FALSE);
    drag_range(&p, &rows, TRUE);
    drag_range(&p, &interval, TRUE);

    drag_state(&interval, FALSE, -4, 4);
    guint edits = interval.count;
    for (guint i = 0; i < 2; i++) {
        graphene_rect_t bounds;
        g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(interval.scale[i]), window, &bounds));
        p.y = bounds.origin.y + bounds.size.height / 2;
        pointer(&p, i ? "down" : "up", bounds.origin.x + bounds.size.width / 2);
        expect(&interval, ++edits, -3.5, i ? 3.5 : 4);
    }
    g_assert_true(g_output_stream_close(g_subprocess_get_stdin_pipe(driver), NULL, NULL));
    g_assert_true(g_subprocess_wait_check(driver, NULL, NULL));
    gtk_window_destroy(GTK_WINDOW(window));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("GTK_A11Y", "test", TRUE);
    gtk_init();
    g_test_add_func("/range-control/rows", rows);
    g_test_add_func("/range-control/signed-domain", signed_domain);
    g_test_add_func("/range-control/fractional", fractional);
    g_test_add_func("/range-control/refresh", refresh);
    g_test_add_func("/range-control/malformed", malformed);
    g_test_add_func("/range-control/identity", identity);
    if (g_getenv("IOC_CONTROL_POINTER"))
        g_test_add_func("/range-control/slider-drag", slider_drag);
    return g_test_run();
}
