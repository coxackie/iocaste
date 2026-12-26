#include "control.h"
#include "range-control.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <string.h>

/* GTK adjustments store doubles. Beyond this interval adjacent integers are
 * no longer distinguishable, even if the JSON parser retained all the bits. */
#define MAX_INTEGER 9007199254740991.0
#define MODULE "@jupyter-widgets/controls"

#define MAX_TEXT_BYTES 4096
#define MAX_OPTIONS 1024
#define MAX_RADIOS 64
#define MAX_OPTION_BYTES (32 * 1024)

typedef enum { SLIDER, SPIN, CHECK, BUTTON, DROPDOWN, ENTRY, RADIO, SELECTION_SLIDER } Kind;

typedef struct {
    const char *name, *view;
    Kind kind;
    gboolean integer, unbounded;
} Model;

static const Model models[] = {
    { "IntSliderModel", "IntSliderView", SLIDER, TRUE, FALSE },
    { "FloatSliderModel", "FloatSliderView", SLIDER, FALSE, FALSE },
    { "BoundedIntTextModel", "IntTextView", SPIN, TRUE, FALSE },
    { "BoundedFloatTextModel", "FloatTextView", SPIN, FALSE, FALSE },
    { "IntTextModel", "IntTextView", SPIN, TRUE, TRUE },
    { "FloatTextModel", "FloatTextView", SPIN, FALSE, TRUE },
    { "CheckboxModel", "CheckboxView", CHECK, FALSE, FALSE },
    { "ButtonModel", "ButtonView", BUTTON, FALSE, FALSE },
    { "DropdownModel", "DropdownView", DROPDOWN, FALSE, FALSE },
    { "TextModel", "TextView", ENTRY, FALSE, FALSE },
    { "RadioButtonsModel", "RadioButtonsView", RADIO, FALSE, FALSE },
    { "SelectionSliderModel", "SelectionSliderView", SELECTION_SLIDER, TRUE, FALSE },
};

typedef struct {
    double min, max, step, value;
    gboolean continuous, vertical, readout;
    char format[8];
} Numbers;

typedef struct {
    const Model *model;
    const char *description, *tooltip, *value, *placeholder;
    yyjson_val *options;
    guint index;
    gboolean disabled, active, waiting;
    Numbers numbers;
} State;

typedef struct {
    const Model *model;
    IocControlChanged changed;
    gpointer data;
    GtkWidget *input;
    GtkLabel *label, *readout;
    GtkAdjustment *adjustment;
    GtkStringList *options;
    guint count, index;
    char *value, *draft;
    Numbers numbers;
    gboolean updating, blocked, typing, preedit, drag_edited;
    guint button;
    GdkEventSequence *touch;
} Control;

static Control *control_of(GtkWidget *root)
{
    return root ? g_object_get_data(G_OBJECT(root), "ioc-control-private") : NULL;
}

static void control_free(gpointer data)
{
    Control *c = data;
    g_clear_object(&c->options);
    g_free(c->value);
    g_free(c->draft);
    g_free(c);
}

static gboolean matches(yyjson_val *state, const char *key, const char *expected)
{
    yyjson_val *v = yyjson_obj_get(state, key);
    return !v || yyjson_equals_str(v, expected);
}

static const char *text(yyjson_val *value, const char *fallback)
{
    if (!value)
        return fallback;
    const char *s = yyjson_get_str(value);
    size_t len = yyjson_get_len(value);
    return s && len <= MAX_TEXT_BYTES && g_utf8_validate(s, len, NULL) ? s : NULL;
}

static gboolean single_line(const char *s)
{
    return s && !strpbrk(s, "\r\n") && !strstr(s, "\u0085") && !strstr(s, "\u2028") && !strstr(s, "\u2029");
}

static gboolean flag(yyjson_val *state, const char *key, gboolean fallback, gboolean *out)
{
    yyjson_val *v = yyjson_obj_get(state, key);
    *out = v ? yyjson_get_bool(v) : fallback;
    return !v || yyjson_is_bool(v);
}

static gboolean number(yyjson_val *v, gboolean integer, double fallback, double *out)
{
    if (!v) {
        *out = fallback;
        return TRUE;
    }
    yyjson_val parsed;
    const char *raw = yyjson_get_raw(v);
    if (raw) {
        if (yyjson_get_len(v) > 128 || yyjson_read_number(raw, &parsed, 0, NULL, NULL) != raw + yyjson_get_len(v))
            return FALSE;
        v = &parsed;
    }
    if (!yyjson_is_num(v) || (integer && !yyjson_is_int(v)))
        return FALSE;
    *out = yyjson_get_num(v);
    return isfinite(*out) && (!yyjson_is_int(v) || fabs(*out) <= MAX_INTEGER);
}

/* Only construct formats for a small numeric subset of d3-format. Never
 * interpret a producer string as a printf format. */
static gboolean readout_format(const char *s, Numbers *n)
{
    if (!s)
        return FALSE;
    if (strcmp(s, "d") == 0) {
        g_strlcpy(n->format, "%.0f", sizeof n->format);
        return TRUE;
    }
    if (*s++ != '.' || !g_ascii_isdigit(*s))
        return FALSE;
    unsigned precision = 0;
    while (g_ascii_isdigit(*s)) {
        precision = 10 * precision + (*s++ - '0');
        if (precision > 20)
            return FALSE;
    }
    if (!*s || s[1] || !strchr("feg", *s))
        return FALSE;
    g_snprintf(n->format, sizeof n->format, "%%.%u%c", precision, *s);
    return TRUE;
}

static gboolean orientation(yyjson_val *state, gboolean vertical, Numbers *n)
{
    yyjson_val *v = yyjson_obj_get(state, "orientation");
    n->vertical = v ? yyjson_equals_str(v, "vertical") : vertical;
    return !v || n->vertical || yyjson_equals_str(v, "horizontal");
}

static gboolean parse_numbers(yyjson_val *state, const Model *model, Numbers *n)
{
    gboolean integer = model->integer, slider = model->kind == SLIDER;
    if (model->unbounded) {
        n->max = integer ? MAX_INTEGER : DBL_MAX;
        n->min = -n->max;
    } else if (!number(yyjson_obj_get(state, "min"), integer, 0, &n->min) ||
               !number(yyjson_obj_get(state, "max"), integer, 100, &n->max) ||
               !isfinite(n->max - n->min)) {
        return FALSE;
    }
    if (!number(yyjson_obj_get(state, "value"), integer, 0, &n->value) ||
        n->value < n->min || n->value > n->max ||
        !flag(state, "continuous_update", slider, &n->continuous))
        return FALSE;

    yyjson_val *step = yyjson_obj_get(state, "step");
    if (!integer && yyjson_is_null(step))
        n->step = 0;  /* Any floating value; keyboard increment chosen separately. */
    else if (!number(step, integer, !integer && slider ? 0.1 : 1, &n->step) || n->step <= 0)
        return FALSE;
    if (!slider)
        return TRUE;
    if (n->step && n->min < n->max &&
        (n->min + n->step == n->min || n->max - n->step == n->max ||
         (n->max - n->min) / n->step > MAX_INTEGER))
        return FALSE;
    return orientation(state, FALSE, n) && flag(state, "readout", TRUE, &n->readout) &&
           readout_format(text(yyjson_obj_get(state, "readout_format"), integer ? "d" : ".2f"), n);
}

static gboolean parse_selection(yyjson_val *state, State *out)
{
    Kind kind = out->model->kind;
    out->options = yyjson_obj_get(state, "_options_labels");
    size_t count = yyjson_arr_size(out->options);
    if (!yyjson_is_arr(out->options) || count > (kind == RADIO ? MAX_RADIOS : MAX_OPTIONS))
        return FALSE;
    size_t i, len, bytes = 0;
    yyjson_val *label;
    yyjson_arr_foreach(out->options, i, len, label) {
        if (!text(label, NULL) || (bytes += yyjson_get_len(label)) > MAX_OPTION_BYTES)
            return FALSE;
    }

    /* Producers can replace the labels before sending a matching index.
     * Never turn a stale index or a null selection into the first choice. */
    yyjson_val *index = yyjson_obj_get(state, "index");
    out->index = GTK_INVALID_LIST_POSITION;
    if (yyjson_is_null(index)) {
        if (kind == SELECTION_SLIDER)
            return FALSE;
    } else {
        double value;
        if (!index || !number(index, TRUE, 0, &value) || value < 0)
            return FALSE;
        out->waiting = value >= count;
        if (!out->waiting)
            out->index = (guint)value;
    }
    Numbers *n = &out->numbers;
    if (kind == RADIO)
        return orientation(state, TRUE, n);
    if (kind == DROPDOWN)
        return TRUE;
    n->step = 1;
    if (!out->waiting) {
        n->max = count - 1;
        n->value = out->index;
    }
    return orientation(state, FALSE, n) && flag(state, "readout", TRUE, &n->readout) &&
           flag(state, "continuous_update", TRUE, &n->continuous);
}

static gboolean parse_state(yyjson_val *state, State *out)
{
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    for (guint i = 0; i < G_N_ELEMENTS(models); i++) {
        if (yyjson_equals_str(name, models[i].name)) {
            out->model = &models[i];
            break;
        }
    }
    if (!out->model || !yyjson_equals_str(yyjson_obj_get(state, "_model_module"), MODULE) ||
        !matches(state, "_model_module_version", "2.0.0") || !matches(state, "_view_module", MODULE) ||
        !matches(state, "_view_module_version", "2.0.0") || !matches(state, "_view_name", out->model->view))
        return FALSE;
    out->description = text(yyjson_obj_get(state, "description"), "");
    yyjson_val *tip = yyjson_obj_get(state, "tooltip");
    if (tip && !yyjson_is_null(tip) && !(out->tooltip = text(tip, NULL)))
        return FALSE;
    if (!out->description || !flag(state, "disabled", FALSE, &out->disabled))
        return FALSE;
    switch (out->model->kind) {
    case BUTTON:
        return TRUE;
    case CHECK:
        return flag(state, "value", FALSE, &out->active);
    case ENTRY:
        out->value = text(yyjson_obj_get(state, "value"), "");
        out->placeholder = text(yyjson_obj_get(state, "placeholder"), "");
        return single_line(out->value) && single_line(out->placeholder) &&
               flag(state, "continuous_update", TRUE, &out->numbers.continuous);
    case DROPDOWN:
    case RADIO:
    case SELECTION_SLIDER:
        return parse_selection(state, out);
    default:
        return parse_numbers(state, out->model, &out->numbers);
    }
}

static gboolean range_model(yyjson_val *state)
{
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    return yyjson_equals_str(name, "IntRangeSliderModel") || yyjson_equals_str(name, "FloatRangeSliderModel");
}

gboolean ioc_control_valid(yyjson_val *state)
{
    if (range_model(state))
        return ioc_range_valid(state);
    State s = {0};
    return parse_state(state, &s) && !s.waiting;
}

gboolean ioc_control_waiting(yyjson_val *state)
{
    State s = {0};
    return parse_state(state, &s) && s.waiting;
}

gboolean ioc_control_allows(yyjson_val *state, IocControlEdit edit)
{
    if (yyjson_is_true(yyjson_obj_get(state, "disabled")))
        return FALSE;
    if (range_model(state))
        return edit == IOC_CONTROL_VALUE;
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    for (guint i = 0; i < G_N_ELEMENTS(models); i++) {
        if (!yyjson_equals_str(name, models[i].name))
            continue;
        switch (models[i].kind) {
        case DROPDOWN:
        case RADIO:
        case SELECTION_SLIDER:
            return edit == IOC_CONTROL_INDEX;
        case BUTTON:
            return edit == IOC_CONTROL_CLICK;
        case ENTRY:
            return edit == IOC_CONTROL_VALUE || edit == IOC_CONTROL_SUBMIT;
        default:
            return edit == IOC_CONTROL_VALUE;
        }
    }
    return FALSE;
}

gboolean ioc_control_continuous(GtkWidget *control)
{
    Control *c = control_of(control);
    return c ? c->numbers.continuous : ioc_range_continuous(control);
}

static gboolean enabled(Control *c)
{
    return !c->updating && !c->blocked && gtk_widget_is_sensitive(c->input);
}

static void clicked(GtkButton *button, GtkWidget *root)
{
    (void)button;
    Control *c = control_of(root);
    if (enabled(c) && c->changed)
        c->changed(root, IOC_CONTROL_CLICK, NULL, c->data);
}

static void toggled(GtkCheckButton *check, GtkWidget *root)
{
    Control *c = control_of(root);
    if (enabled(c) && c->changed)
        c->changed(root, IOC_CONTROL_VALUE, gtk_check_button_get_active(check) ? "true" : "false", c->data);
}

static gboolean literal(Control *c, double value, char buf[40])
{
    yyjson_val v = {0};
    if (!isfinite(value) || value < c->numbers.min || value > c->numbers.max)
        return FALSE;
    if (c->model->integer) {
        if (trunc(value) != value)
            return FALSE;
        yyjson_set_sint(&v, (gint64)value);
    } else {
        yyjson_set_real(&v, value);
    }
    return yyjson_write_number(&v, buf) != NULL;
}

static void commit(GtkWidget *root)
{
    Control *c = control_of(root);
    double value = gtk_adjustment_get_value(c->adjustment);
    char buf[40];
    if (!enabled(c) || value == c->numbers.value)
        return;
    if (!literal(c, value, buf)) {
        /* A direct adjustment edit can bypass the spin button's input parser. */
        gtk_adjustment_set_value(c->adjustment, c->numbers.value);
        return;
    }
    c->numbers.value = value;
    if (c->changed)
        c->changed(root, c->model->kind == SELECTION_SLIDER ? IOC_CONTROL_INDEX : IOC_CONTROL_VALUE, buf, c->data);
}

static void preview(Control *c, double value)
{
    if (c->model->kind == SELECTION_SLIDER) {
        const char *label = "";
        if (c->index != GTK_INVALID_LIST_POSITION && value >= 0 && value < c->count)
            label = gtk_string_list_get_string(c->options, (guint)value);
        gtk_label_set_text(c->readout, label);
        gtk_accessible_update_property(GTK_ACCESSIBLE(c->input), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, label, -1);
        return;
    }
    char buf[DBL_MAX_10_EXP + 32];
    g_ascii_formatd(buf, sizeof buf, c->numbers.format, value);
    gtk_label_set_text(c->readout, buf);
}

static double slider_value(const Numbers *n, double value)
{
    if (!n->step || value <= n->min || value >= n->max)
        return CLAMP(value, n->min, n->max);
    long double ticks = roundl(((long double)value - n->min) / n->step);
    double snapped = fmal(ticks, n->step, n->min);
    /* Decimal steps can leave a residual at zero (e.g. -1 + 10 × 0.1).
     * Keep genuine tiny steps and off-centre grids distinct. */
    if (n->min < 0 && n->max > 0 && fabs(snapped) <= DBL_EPSILON * -n->min && fabs(snapped) < n->step / 2)
        return 0;
    return CLAMP(snapped, n->min, n->max);
}

static gboolean pointer_down(const Control *c)
{
    return c->button || c->touch;
}

static void value_changed(GtkWidget *input, GtkWidget *root)
{
    Control *c = control_of(root);
    if (!enabled(c))
        return;
    if (GTK_IS_SCALE(input)) {
        double v = gtk_adjustment_get_value(c->adjustment);
        double snapped = slider_value(&c->numbers, v);
        if (snapped != v) {
            c->updating = TRUE;
            gtk_adjustment_set_value(c->adjustment, snapped);
            c->updating = FALSE;
        }
        preview(c, snapped);
        if (pointer_down(c)) {
            c->drag_edited = TRUE;
            if (!c->numbers.continuous)
                return;
        }
    }
    commit(root);
}

static gboolean scroll_steps(GtkEventControllerScroll *controller, double dx, double dy, GtkRange *range)
{
    (void)controller;
    GtkAdjustment *adjustment = gtk_range_get_adjustment(range);
    double steps = fabs(dy) >= fabs(dx) ? -dy : dx;
    if (gtk_widget_is_sensitive(GTK_WIDGET(range)))
        gtk_range_set_value(range, gtk_range_get_value(range) + steps * gtk_adjustment_get_step_increment(adjustment));
    return GDK_EVENT_STOP;
}

void ioc_scale_scroll_by_step(GtkWidget *scale)
{
    /* GtkRange normally scrolls a whole page per notch. Let GTK accumulate
     * high-resolution scroll input, but reserve page increments for the keyboard. */
    GtkEventController *scroll = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
    gtk_event_controller_set_propagation_phase(scroll, GTK_PHASE_CAPTURE);
    g_signal_connect_object(scroll, "scroll", G_CALLBACK(scroll_steps), scale, 0);
    gtk_widget_add_controller(scale, scroll);
}

/* GtkRange animates keyboard steps and trough clicks by default. Apply the
 * requested position synchronously so those frames never become edits. */
static gboolean move_slider(GtkRange *range, GtkScrollType scroll, double value, GtkWidget *root)
{
    (void)scroll;
    Control *c = control_of(root);
    if (enabled(c) && isfinite(value))
        gtk_range_set_value(range, slider_value(&c->numbers, value));
    return TRUE;
}

static void end_drag(GtkWidget *root, gboolean released)
{
    Control *c = control_of(root);
    if (!pointer_down(c))
        return;
    gboolean edited = c->drag_edited;
    c->button = 0;
    c->touch = NULL;
    c->drag_edited = FALSE;
    if (c->updating)
        return;
    if (released && edited) {
        /* A model update can supersede the last continuous edit before release.
         * commit() only sends if the thumb still differs from that baseline. */
        commit(root);
    } else if (gtk_adjustment_get_value(c->adjustment) != c->numbers.value) {
        c->updating = TRUE;
        gtk_adjustment_set_value(c->adjustment, c->numbers.value);
        preview(c, c->numbers.value);
        c->updating = FALSE;
    }
}

static void cancel_drag(GtkWidget *input, GtkWidget *root)
{
    (void)input;
    end_drag(root, FALSE);
}

static void sensitivity_changed(GtkWidget *input, GtkStateFlags previous, GtkWidget *root)
{
    (void)previous;
    if (!gtk_widget_is_sensitive(input))
        cancel_drag(input, root);
}

/* Observe before GtkRange claims the sequence (and before a trough press
 * changes the value). A competing click/drag gesture can be denied mid-drag. */
static gboolean slider_event(GtkEventControllerLegacy *controller, GdkEvent *event, GtkWidget *root)
{
    (void)controller;
    Control *c = control_of(root);
    switch (gdk_event_get_event_type(event)) {
    case GDK_BUTTON_PRESS:
        if (enabled(c) && !pointer_down(c))
            c->button = gdk_button_event_get_button(event);
        break;
    case GDK_BUTTON_RELEASE:
        if (c->button == gdk_button_event_get_button(event))
            end_drag(root, TRUE);
        break;
    case GDK_TOUCH_BEGIN:
        if (enabled(c) && !pointer_down(c))
            c->touch = gdk_event_get_event_sequence(event);
        break;
    case GDK_TOUCH_END:
    case GDK_TOUCH_CANCEL:
        if (c->touch && c->touch == gdk_event_get_event_sequence(event))
            end_drag(root, gdk_event_get_event_type(event) == GDK_TOUCH_END);
        break;
    case GDK_GRAB_BROKEN:
        end_drag(root, FALSE);
        break;
    default:
        break;
    }
    return GDK_EVENT_PROPAGATE;
}

/* GtkSpinButton's default parser accepts partial input and non-finite values.
 * Steps are increments, not a constraint on explicitly typed numbers. */
static gboolean typed_value(Control *c, double *value)
{
    const char *s = gtk_editable_get_text(GTK_EDITABLE(c->input));
    const char *allowed = c->model->integer ? "+-0123456789" : "+-0123456789.eE";
    if (!*s || strlen(s) > 128 || s[strspn(s, allowed)])
        return FALSE;
    char *end;
    errno = 0;
    double v = g_ascii_strtod(s, &end);
    if (*end || !isfinite(v) || (v == 0 && errno == ERANGE) || (c->model->integer && fabs(v) > MAX_INTEGER))
        return FALSE;
    *value = CLAMP(v, c->numbers.min, c->numbers.max);
    return TRUE;
}

static int spin_input(GtkSpinButton *spin, double *value, GtkWidget *root)
{
    Control *c = control_of(root);
    if (!enabled(c) || !typed_value(c, value))
        *value = c->numbers.value;
    /* GtkSpinButton.set_value ignores differences below an absolute epsilon. */
    gtk_adjustment_set_value(c->adjustment, *value);
    *value = gtk_spin_button_get_value(spin);
    return TRUE;
}

static gboolean spin_output(GtkSpinButton *spin, GtkWidget *root)
{
    Control *c = control_of(root);
    char buf[40];
    if ((!c->typing || c->updating) && literal(c, gtk_spin_button_get_value(spin), buf) &&
        strcmp(gtk_editable_get_text(GTK_EDITABLE(spin)), buf) != 0)
        gtk_editable_set_text(GTK_EDITABLE(spin), buf);
    return TRUE;
}

static void typing(GtkEditable *editable, GtkWidget *root)
{
    (void)editable;
    Control *c = control_of(root);
    double value;
    if (enabled(c) && c->numbers.continuous && typed_value(c, &value)) {
        c->typing = TRUE;  /* Preserve the cursor and unfinished decimal/exponent. */
        gtk_adjustment_set_value(c->adjustment, value);
        c->typing = FALSE;
    }
}

static void commit_entry(GtkWidget *root, gboolean submit)
{
    Control *c = control_of(root);
    if (!enabled(c) || c->preedit || !c->changed)
        return;
    const char *value = gtk_editable_get_text(GTK_EDITABLE(c->input));
    gboolean modified = !g_str_equal(c->value, value);
    if (!modified && !submit)
        return;
    yyjson_val v = {0};
    if (strlen(value) > MAX_TEXT_BYTES || !single_line(value) || !yyjson_set_str(&v, value))
        return;
    g_autofree char *json = yyjson_val_write(&v, 0, NULL);
    if (!json)
        return;
    if (modified) {
        g_set_str(&c->value, value);
        g_clear_pointer(&c->draft, g_free);
        c->changed(root, IOC_CONTROL_VALUE, json, c->data);
    }
    if (submit && enabled(c))
        c->changed(root, IOC_CONTROL_SUBMIT, json, c->data);
}

static void entry_changed(GtkEditable *entry, GParamSpec *property, GtkWidget *root)
{
    (void)property;
    Control *c = control_of(root);
    if (!enabled(c))
        return;
    const char *value = gtk_editable_get_text(entry);
    if (strlen(value) > MAX_TEXT_BYTES || !single_line(value)) {
        c->updating = TRUE;
        gtk_editable_set_text(entry, c->draft ? c->draft : c->value);
        c->updating = FALSE;
    } else if (c->numbers.continuous) {
        commit_entry(root, FALSE);
    } else {
        /* Rejecting an over-limit paste must not discard an uncommitted edit. */
        g_set_str(&c->draft, value);
    }
}

static void preedit_changed(GtkText *text, const char *preedit, GtkWidget *root)
{
    (void)text;
    Control *c = control_of(root);
    c->preedit = *preedit != 0;
    if (!c->preedit && c->numbers.continuous)
        commit_entry(root, FALSE);
}

static void entry_activate(GtkEntry *entry, GtkWidget *root)
{
    (void)entry;
    commit_entry(root, TRUE);
}

static void entry_leave(GtkEventControllerFocus *focus, GtkWidget *root)
{
    (void)focus;
    commit_entry(root, FALSE);
}

static void apply_entry(Control *c, const State *s, gboolean keep_draft)
{
    GtkEditable *entry = GTK_EDITABLE(c->input);
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), s->placeholder);
    if (keep_draft && g_strcmp0(c->value, s->value) == 0)
        return;
    g_clear_pointer(&c->draft, g_free);
    g_set_str(&c->value, s->value);
    if (g_str_equal(gtk_editable_get_text(entry), s->value))
        return;

    /* An echo must not cancel composition. For an actual replacement, retain
     * both ends of the selection in characters, including its direction. */
    GtkEditable *text = gtk_editable_get_delegate(entry);
    int caret = gtk_editable_get_position(text), anchor = caret, start, end;
    if (gtk_editable_get_selection_bounds(text, &start, &end))
        anchor = caret == start ? end : start;
    int length = g_utf8_strlen(s->value, -1);
    gtk_entry_reset_im_context(GTK_ENTRY(entry));
    c->preedit = FALSE;
    gtk_editable_set_text(entry, s->value);
    gtk_editable_select_region(text, MIN(anchor, length), MIN(caret, length));
}

static void select_index(GtkWidget *root, guint index)
{
    Control *c = control_of(root);
    if (!enabled(c) || index == c->index || (index != GTK_INVALID_LIST_POSITION && index >= c->count))
        return;
    c->index = index;
    char buf[16];
    if (index != GTK_INVALID_LIST_POSITION)
        g_snprintf(buf, sizeof buf, "%u", index);
    if (c->changed)
        c->changed(root, IOC_CONTROL_INDEX, index == GTK_INVALID_LIST_POSITION ? "null" : buf, c->data);
}

static void dropdown_selected(GtkDropDown *dropdown, GParamSpec *property, GtkWidget *root)
{
    (void)property;
    guint index = gtk_drop_down_get_selected(dropdown);
    select_index(root, index == control_of(root)->count ? GTK_INVALID_LIST_POSITION : index);
}

static void radio_toggled(GtkCheckButton *button, GtkWidget *root)
{
    Control *c = control_of(root);
    GtkWidget *child = GTK_WIDGET(button);
    if (!enabled(c) || gtk_widget_get_parent(child) != c->input)
        return;
    if (!gtk_check_button_get_active(button)) {
        /* Group changes first deactivate the old button. A lone choice,
         * however, is an ordinary toggle and can be cleared directly. */
        if (c->count == 1)
            select_index(root, GTK_INVALID_LIST_POSITION);
        return;
    }
    guint index = 0;
    while ((child = gtk_widget_get_prev_sibling(child)))
        index++;
    select_index(root, index);
}

static gboolean clear_selection(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkWidget *root)
{
    (void)keys;
    (void)code;
    Control *c = control_of(root);
    if (key != GDK_KEY_Delete || (state & gtk_accelerator_get_default_mod_mask()) || !enabled(c))
        return GDK_EVENT_PROPAGATE;
    if (c->model->kind == DROPDOWN) {
        gtk_drop_down_set_selected(GTK_DROP_DOWN(c->input), c->count);
    } else {
        c->updating = TRUE;
        for (GtkWidget *b = gtk_widget_get_first_child(c->input); b; b = gtk_widget_get_next_sibling(b))
            gtk_check_button_set_active(GTK_CHECK_BUTTON(b), FALSE);
        c->updating = FALSE;
        select_index(root, GTK_INVALID_LIST_POSITION);
    }
    return GDK_EVENT_STOP;
}

static gboolean replace_options(Control *c, yyjson_val *options)
{
    size_t i, len;
    yyjson_val *label;
    if (c->options && yyjson_arr_size(options) == c->count) {
        yyjson_arr_foreach(options, i, len, label) {
            if (!yyjson_equals_str(label, gtk_string_list_get_string(c->options, i)))
                break;
        }
        if (i == len)
            return FALSE;
    }
    g_clear_object(&c->options);
    c->options = gtk_string_list_new(NULL);
    c->count = yyjson_arr_size(options);
    yyjson_arr_foreach(options, i, len, label)
        gtk_string_list_append(c->options, yyjson_get_str(label));
    /* GtkDropDown autoselects an item in a nonempty model, even when set
     * to GTK_INVALID_LIST_POSITION. Keep the null row AFTER all wire indices. */
    if (c->model->kind == DROPDOWN && c->count)
        gtk_string_list_append(c->options, "No selection");
    return TRUE;
}

static const char *nonblank(const char *text)
{
    for (const char *p = text; p && *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return text;
    return NULL;
}

static void apply_radios(GtkWidget *root, Control *c, const State *s)
{
    GtkOrientation axis = s->numbers.vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
    gtk_orientable_set_orientation(GTK_ORIENTABLE(c->input), axis);
    GtkWidget *child = gtk_widget_get_first_child(c->input);
    for (guint i = 0; i < c->count; i++) {
        if (!child) {
            child = gtk_check_button_new();
            if (i) {
                GtkWidget *first = gtk_widget_get_first_child(c->input);
                gtk_check_button_set_group(GTK_CHECK_BUTTON(child), GTK_CHECK_BUTTON(first));
            }
            gtk_box_append(GTK_BOX(c->input), child);
            g_signal_connect_object(child, "toggled", G_CALLBACK(radio_toggled), root, 0);
        }
        const char *label = gtk_string_list_get_string(c->options, i);
        gtk_check_button_set_label(GTK_CHECK_BUTTON(child), label);
        char fallback[32];
        g_snprintf(fallback, sizeof fallback, "Option %u", i + 1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(child), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       nonblank(label) ? label : fallback, -1);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(child), s->index == i);
        child = gtk_widget_get_next_sibling(child);
    }
    while (child) {
        GtkWidget *next = gtk_widget_get_next_sibling(child);
        gtk_check_button_set_group(GTK_CHECK_BUTTON(child), NULL);
        gtk_box_remove(GTK_BOX(c->input), child);
        child = next;
    }
}

static void describe_control(Control *c, const State *s)
{
    const char *tip = nonblank(s->tooltip);
    const char *label = nonblank(s->description);
    const char *hint = NULL;
    const char *fallback = c->model->integer ? "Integer value" : "Decimal value";
    switch (c->model->kind) {
    case SLIDER:
    case SELECTION_SLIDER:
        hint = "Use the mouse wheel or arrow keys to adjust the value";
        if (c->model->kind == SELECTION_SLIDER)
            fallback = "Notebook choice";
        break;
    case SPIN:
        hint = "Use Up or Down to adjust, or type a value and press Enter";
        break;
    case ENTRY:
        hint = "Press Enter to submit";
        fallback = "Notebook text";
        break;
    case DROPDOWN:
    case RADIO:
        hint = "Use the arrow keys to choose, or Delete to clear";
        fallback = "Notebook choice";
        break;
    case BUTTON:
        fallback = "Notebook action";
        break;
    case CHECK:
        fallback = "Notebook option";
        break;
    }
    if (!label)
        label = tip ? tip : fallback;
    gtk_widget_set_tooltip_text(c->input, tip ? tip : hint);
    gtk_accessible_update_property(GTK_ACCESSIBLE(c->input), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    const char *description = tip && !g_str_equal(label, tip) ? tip : hint;
    if (description)
        gtk_accessible_update_property(GTK_ACCESSIBLE(c->input), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
    else
        gtk_accessible_reset_property(GTK_ACCESSIBLE(c->input), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION);
}

static void apply_adjustment(GtkWidget *root, Control *c, const State *s, gboolean options_changed)
{
    /* The adjustment owns the live preview; numbers.value is the latest
     * committed/model value. Don't reconfigure GtkRange under a held pointer
     * unless the update changes how positions map to values or ends the edit. */
    const Numbers *n = &s->numbers;
    gboolean keep_thumb = pointer_down(c) && !c->blocked && !options_changed &&
                          n->continuous == c->numbers.continuous && n->vertical == c->numbers.vertical &&
                          n->min == c->numbers.min && n->max == c->numbers.max && n->step == c->numbers.step;
    c->numbers = *n;
    if (!keep_thumb) {
        c->drag_edited = FALSE;
        double step = n->step;
        if (!step)
            step = c->readout && n->max > n->min ? (n->max - n->min) / 10 : 1;
        double page = step > DBL_MAX / 10 ? step : 10 * step;
        gtk_adjustment_configure(c->adjustment, n->value, n->min, n->max, step, page, 0);
    }
    if (c->readout) {
        GtkOrientation axis = n->vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
        gtk_orientable_set_orientation(GTK_ORIENTABLE(root), axis);
        gtk_orientable_set_orientation(GTK_ORIENTABLE(c->input), axis);
        gtk_range_set_inverted(GTK_RANGE(c->input), n->vertical);
        gtk_widget_set_size_request(c->input, n->vertical ? -1 : 140, n->vertical ? 140 : -1);
        gtk_widget_set_hexpand(c->input, !n->vertical);
        gtk_widget_set_visible(GTK_WIDGET(c->readout), n->readout);
        preview(c, gtk_adjustment_get_value(c->adjustment));
    } else {
        spin_output(GTK_SPIN_BUTTON(c->input), root);
    }
}

static void apply(GtkWidget *root, Control *c, const State *s)
{
    c->updating = TRUE;
    gboolean options_changed = s->options && replace_options(c, s->options);
    gboolean keep_draft = !c->blocked && !s->disabled && !c->numbers.continuous && !s->numbers.continuous;
    c->index = s->index;
    c->blocked = s->disabled || s->waiting;
    gtk_widget_set_sensitive(root, !c->blocked);
    if (c->label) {
        gtk_label_set_text(c->label, s->description);
        gtk_widget_set_visible(GTK_WIDGET(c->label), *s->description != 0);
    }
    switch (c->model->kind) {
    case BUTTON:
        gtk_button_set_label(GTK_BUTTON(root), s->description);
        break;
    case CHECK:
        gtk_check_button_set_label(GTK_CHECK_BUTTON(root), s->description);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(root), s->active);
        break;
    case ENTRY:
        c->numbers = s->numbers;
        apply_entry(c, s, keep_draft);
        break;
    case DROPDOWN:
        if (options_changed)
            gtk_drop_down_set_model(GTK_DROP_DOWN(c->input), G_LIST_MODEL(c->options));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(c->input), s->index == GTK_INVALID_LIST_POSITION ? c->count : s->index);
        break;
    case RADIO:
        apply_radios(root, c, s);
        break;
    default:
        apply_adjustment(root, c, s, options_changed);
        break;
    }
    /* GtkCheckButton resets its accessible name even for an empty visible label. */
    describe_control(c, s);
    c->updating = FALSE;
}

static void new_entry(GtkWidget *root, Control *c)
{
    c->input = gtk_entry_new();
    gtk_widget_set_hexpand(c->input, TRUE);
    /* Let GTK handle IME and Enter. The text notification, unlike a pair
     * of delete/insert signals, sees an entire replacement as one edit. */
    GtkEditable *text = gtk_editable_get_delegate(GTK_EDITABLE(c->input));
    g_signal_connect_object(text, "preedit-changed", G_CALLBACK(preedit_changed), root, 0);
    g_signal_connect_object(c->input, "notify::text", G_CALLBACK(entry_changed), root, 0);
    g_signal_connect_object(c->input, "activate", G_CALLBACK(entry_activate), root, 0);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect_object(focus, "leave", G_CALLBACK(entry_leave), root, 0);
    gtk_widget_add_controller(c->input, focus);
}

static void new_choice(GtkWidget *root, Control *c)
{
    if (c->model->kind == DROPDOWN) {
        c->input = gtk_drop_down_new(NULL, NULL);
        g_signal_connect_object(c->input, "notify::selected", G_CALLBACK(dropdown_selected), root, 0);
    } else {
        c->input = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    }
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect_object(keys, "key-pressed", G_CALLBACK(clear_selection), root, 0);
    gtk_widget_add_controller(c->input, keys);
}

GtkWidget *ioc_control_new(yyjson_val *state, IocControlChanged changed, gpointer data)
{
    if (range_model(state))
        return ioc_range_new(state, changed, data);
    State s = {0};
    if (!parse_state(state, &s))
        return NULL;
    Control *c = g_new0(Control, 1);
    c->model = s.model;
    c->changed = changed;
    c->data = data;
    GtkWidget *root;
    if (s.model->kind == BUTTON) {
        root = c->input = gtk_button_new();
        g_signal_connect_object(root, "clicked", G_CALLBACK(clicked), root, 0);
    } else if (s.model->kind == CHECK) {
        root = c->input = gtk_check_button_new();
        g_signal_connect_object(root, "toggled", G_CALLBACK(toggled), root, 0);
    } else {
        root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        c->label = GTK_LABEL(gtk_label_new(NULL));
        gtk_box_append(GTK_BOX(root), GTK_WIDGET(c->label));
        if (s.model->kind == ENTRY) {
            new_entry(root, c);
        } else if (s.model->kind == DROPDOWN || s.model->kind == RADIO) {
            new_choice(root, c);
        } else if (s.model->kind == SLIDER || s.model->kind == SELECTION_SLIDER) {
            c->adjustment = gtk_adjustment_new(0, 0, 100, 1, 10, 0);
            c->input = gtk_scale_new(GTK_ORIENTATION_HORIZONTAL, c->adjustment);
            ioc_scale_scroll_by_step(c->input);
            gtk_scale_set_draw_value(GTK_SCALE(c->input), FALSE);
            c->readout = GTK_LABEL(gtk_label_new(NULL));
            if (s.model->kind == SELECTION_SLIDER) {
                gtk_label_set_ellipsize(c->readout, PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(c->readout, 32);
            }
            GtkEventController *events = gtk_event_controller_legacy_new();
            gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
            g_signal_connect_object(events, "event", G_CALLBACK(slider_event), root, 0);
            gtk_widget_add_controller(c->input, events);
            g_signal_connect_object(c->input, "unmap", G_CALLBACK(cancel_drag), root, 0);
            g_signal_connect_object(c->input, "state-flags-changed", G_CALLBACK(sensitivity_changed), root, 0);
            g_signal_connect_object(c->input, "change-value", G_CALLBACK(move_slider), root, 0);
        } else {
            c->adjustment = gtk_adjustment_new(0, 0, 100, 1, 10, 0);
            c->input = gtk_spin_button_new(c->adjustment, 0, s.model->integer ? 0 : 8);
            gtk_editable_set_width_chars(GTK_EDITABLE(c->input), 12);
            g_signal_connect_object(c->input, "input", G_CALLBACK(spin_input), root, 0);
            g_signal_connect_object(c->input, "output", G_CALLBACK(spin_output), root, 0);
            g_signal_connect_object(c->input, "changed", G_CALLBACK(typing), root, 0);
        }
        gtk_box_append(GTK_BOX(root), c->input);
        if (c->readout)
            gtk_box_append(GTK_BOX(root), GTK_WIDGET(c->readout));
        if (c->adjustment)
            g_signal_connect_object(c->input, "value-changed", G_CALLBACK(value_changed), root, 0);
    }
    g_object_set_data_full(G_OBJECT(root), "ioc-control-private", c, control_free);
    apply(root, c, &s);
    return root;
}

gboolean ioc_control_update(GtkWidget *control, yyjson_val *state)
{
    Control *c = control_of(control);
    if (!c)
        return ioc_range_update(control, state);
    State s = {0};
    if (!parse_state(state, &s) || c->model != s.model)
        return FALSE;
    apply(control, c, &s);
    return TRUE;
}
