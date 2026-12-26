#include "range-control.h"
#include "nbjson.h"

typedef struct {
    gboolean integer;
    double value[2];
} Pair;

typedef struct {
    GtkWidget *endpoint[2];
    GtkRange *scale[2];
    Pair pair;
    gboolean updating;
    IocControlChanged changed;
    gpointer data;
} Range;

static Range *range_of(GtkWidget *root)
{
    return root ? g_object_get_data(G_OBJECT(root), "ioc-range-private") : NULL;
}

/* Project only scalar traits. In particular, neither a second model name nor
 * an unrelated nested trait can enter the recursive control dispatch. */
static yyjson_doc *scalar_state(yyjson_val *state, Pair *pair)
{
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    yyjson_val *view = yyjson_obj_get(state, "_view_name");
    yyjson_val *values = yyjson_obj_get(state, "value");
    pair->integer = yyjson_equals_str(name, "IntRangeSliderModel");
    if ((!pair->integer && !yyjson_equals_str(name, "FloatRangeSliderModel")) ||
        (view && !yyjson_equals_str(view, pair->integer ? "IntRangeSliderView" : "FloatRangeSliderView")) ||
        yyjson_arr_size(values) != 2)
        return NULL;

    static const char *const keys[] = {
        "_model_module", "_model_module_version", "_view_module", "_view_module_version",
        "description", "tooltip", "disabled", "min", "max", "step", "orientation",
        "readout", "readout_format", "continuous_update"
    };
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *obj = yyjson_mut_obj(doc);
    if (!yyjson_mut_obj_add_str(doc, obj, "_model_name", pair->integer ? "IntSliderModel" : "FloatSliderModel") ||
        !yyjson_mut_obj_add_sint(doc, obj, "value", 0))
        return NULL;
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        yyjson_val *v = yyjson_obj_get(state, keys[i]);
        if (v && (yyjson_is_ctn(v) || !yyjson_mut_obj_add_val(doc, obj, keys[i], yyjson_val_mut_copy(doc, v))))
            return NULL;
    }
    if (!yyjson_obj_get(state, "description") && !yyjson_mut_obj_add_str(doc, obj, "description", ""))
        return NULL;

    /* Validate both ends against the original domain before touching either
     * widget. Only the private scalar copy's number slot is changed. */
    g_autoptr(yyjson_doc) scalar = yyjson_mut_val_imut_copy(obj, NULL);
    yyjson_val *slider = yyjson_doc_get_root(scalar);
    yyjson_val *value = yyjson_obj_get(slider, "value");
    if (!value)
        return NULL;
    for (guint i = 0; i < 2; i++) {
        yyjson_val *v = yyjson_arr_get(values, i);
        const char *raw = yyjson_get_raw(v);
        if (raw) {
            if (yyjson_get_len(v) > 128 || yyjson_read_number(raw, value, 0, NULL, NULL) != raw + yyjson_get_len(v))
                return NULL;
        } else if (yyjson_is_num(v)) {
            *value = *v;
        } else {
            return NULL;
        }
        if (!ioc_control_valid(slider))
            return NULL;
        pair->value[i] = yyjson_get_num(value);
    }
    return pair->value[0] <= pair->value[1] ? g_steal_pointer(&scalar) : NULL;
}

gboolean ioc_range_valid(yyjson_val *state)
{
    Pair pair;
    g_autoptr(yyjson_doc) scalar = scalar_state(state, &pair);
    return scalar != NULL;
}

gboolean ioc_range_continuous(GtkWidget *root)
{
    Range *r = range_of(root);
    return r && ioc_control_continuous(r->endpoint[0]);
}

/* GTK can clamp a snapped tick to an off-grid peer. At equality the peer
 * already has the precise readout for the actual thumb position. */
static void sync_readout(GtkRange *scale, GtkRange *peer)
{
    if (gtk_range_get_value(scale) == gtk_range_get_value(peer)) {
        GtkLabel *readout = GTK_LABEL(gtk_widget_get_next_sibling(GTK_WIDGET(scale)));
        GtkLabel *other = GTK_LABEL(gtk_widget_get_next_sibling(GTK_WIDGET(peer)));
        gtk_label_set_text(readout, gtk_label_get_text(other));
    }
}

static void set_limits(Range *r, guint i, double min, double max)
{
    GtkRange *scale = r->scale[i];
    double value = gtk_range_get_value(scale);
    if (value >= min && value <= max) {
        gtk_range_set_range(scale, min, max);
        return;
    }

    /* A peer refresh overtook a held thumb. GTK emits value-changed when it
     * clamps, but the scalar must keep its drag flag and model baseline until
     * release. Block only its handler, not GTK's own adjustment tracking. */
    guint signal = g_signal_lookup("value-changed", GTK_TYPE_RANGE);
    GSignalMatchType match = G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA;
    g_signal_handlers_block_matched(scale, match, signal, 0, NULL, NULL, r->endpoint[i]);
    gtk_range_set_range(scale, min, max);
    g_signal_handlers_unblock_matched(scale, match, signal, 0, NULL, NULL, r->endpoint[i]);
    sync_readout(scale, r->scale[1 - i]);
}

/* Narrow GTK's travel, not the scalar model: both ends must snap to the
 * original min + n * step, even when a producer supplies an off-grid low.
 * A release-only preview must not let the other end cross the committed pair. */
static void constrain(Range *r)
{
    GtkAdjustment *low = gtk_range_get_adjustment(r->scale[0]);
    GtkAdjustment *high = gtk_range_get_adjustment(r->scale[1]);
    double upper = CLAMP(gtk_adjustment_get_value(high), r->pair.value[0], r->pair.value[1]);
    double lower = CLAMP(gtk_adjustment_get_value(low), r->pair.value[0], r->pair.value[1]);
    r->updating = TRUE;
    if (gtk_adjustment_get_upper(low) != upper)
        set_limits(r, 0, gtk_adjustment_get_lower(low), upper);
    if (gtk_adjustment_get_lower(high) != lower)
        set_limits(r, 1, lower, gtk_adjustment_get_upper(high));
    r->updating = FALSE;
}

static void preview_changed(GtkRange *scale, GtkWidget *root)
{
    Range *r = range_of(root);
    if (r->updating)
        return;
    /* A cancelled or unedited drag can restore a thumb without a commit. */
    constrain(r);
    sync_readout(scale, scale == r->scale[0] ? r->scale[1] : r->scale[0]);
}

static void endpoint_changed(GtkWidget *endpoint, IocControlEdit edit, const char *json, gpointer data)
{
    (void)data;
    (void)json;
    GtkWidget *root = gtk_widget_get_parent(endpoint);
    Range *r = range_of(root);
    if (!r || r->updating || edit != IOC_CONTROL_VALUE || !gtk_widget_is_sensitive(root))
        return;
    guint i = endpoint == r->endpoint[1];
    if (endpoint != r->endpoint[i])
        return;
    double value = gtk_range_get_value(r->scale[i]);
    if (value == r->pair.value[i] || (i ? value < r->pair.value[0] : value > r->pair.value[1]))
        return;
    r->pair.value[i] = value;
    constrain(r);
    if (!r->changed)
        return;
    g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *array;
    if (r->pair.integer) {
        gint64 values[] = { (gint64)r->pair.value[0], (gint64)r->pair.value[1] };
        array = yyjson_mut_arr_with_sint(doc, values, 2);
    } else {
        array = yyjson_mut_arr_with_real(doc, r->pair.value, 2);
    }
    g_autofree char *literal = yyjson_mut_val_write(array, 0, NULL);
    if (literal)
        r->changed(root, IOC_CONTROL_VALUE, literal, r->data);
}

static gboolean apply(GtkWidget *root, Range *r, yyjson_val *slider, Pair pair)
{
    yyjson_val *description = yyjson_obj_get(slider, "description");
    const char *text = yyjson_get_str(description);
    yyjson_val *value = yyjson_obj_get(slider, "value");
    gboolean vertical = yyjson_equals_str(yyjson_obj_get(slider, "orientation"), "vertical");
    r->updating = TRUE;
    r->pair = pair;
    for (guint i = 0; i < 2; i++) {
        const char *end = i ? "High" : "Low";
        yyjson_set_str(description, end);
        if (pair.integer)
            yyjson_set_sint(value, (gint64)pair.value[i]);
        else
            yyjson_set_real(value, pair.value[i]);
        if (!r->endpoint[i]) {
            GtkWidget *child = ioc_control_new(slider, endpoint_changed, NULL);
            if (!child)
                return FALSE;
            r->endpoint[i] = child;
            gtk_box_append(GTK_BOX(root), child);
            r->scale[i] = GTK_RANGE(gtk_widget_get_next_sibling(gtk_widget_get_first_child(child)));
            g_signal_connect_object(r->scale[i], "value-changed", G_CALLBACK(preview_changed), root, 0);
        } else if (!ioc_control_update(r->endpoint[i], slider)) {
            r->updating = FALSE;
            return FALSE;
        }
        g_autofree char *label = *text ? g_strdup_printf("%s: %s", text, end) : g_strdup(end);
        gtk_accessible_update_property(GTK_ACCESSIBLE(r->scale[i]), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    }
    GtkWidget *label = gtk_widget_get_first_child(root);
    gtk_label_set_text(GTK_LABEL(label), text);
    gtk_widget_set_visible(label, *text != 0);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(root), vertical ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_sensitive(root, !yyjson_is_true(yyjson_obj_get(slider, "disabled")));
    constrain(r);
    return TRUE;
}

GtkWidget *ioc_range_new(yyjson_val *state, IocControlChanged changed, gpointer data)
{
    Pair pair;
    g_autoptr(yyjson_doc) scalar = scalar_state(state, &pair);
    if (!scalar)
        return NULL;
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_box_append(GTK_BOX(root), label);
    Range *r = g_new0(Range, 1);
    r->changed = changed;
    r->data = data;
    g_object_set_data_full(G_OBJECT(root), "ioc-range-private", r, g_free);
    if (!apply(root, r, yyjson_doc_get_root(scalar), pair)) {
        g_object_unref(g_object_ref_sink(root));
        return NULL;
    }
    return root;
}

gboolean ioc_range_update(GtkWidget *root, yyjson_val *state)
{
    Range *r = range_of(root);
    if (!r)
        return FALSE;
    Pair pair;
    g_autoptr(yyjson_doc) scalar = scalar_state(state, &pair);
    return scalar && pair.integer == r->pair.integer && apply(root, r, yyjson_doc_get_root(scalar), pair);
}
