#pragma once

#include <gtk/gtk.h>
#include <yyjson.h>

/* An omitted trait is allowed; an explicit JSON null is not. */
static inline gboolean ioc_optional_trait(yyjson_val *state, const char *key, const char *expected)
{
    yyjson_val *v = yyjson_obj_get(state, key);
    return !v || yyjson_equals_str(v, expected);
}

/* Scroll a scale by its current step increment instead of a page. */
void ioc_scale_scroll_by_step(GtkWidget *scale);

typedef enum {
    IOC_CONTROL_VALUE, IOC_CONTROL_INDEX, IOC_CONTROL_CLICK, IOC_CONTROL_SUBMIT
} IocControlEdit;

/* Borrowed JSON literal for a trait edit or the expected value of a text
 * submission. Only clicks have no value. The submit snapshot stays local. */
typedef void (*IocControlChanged)(GtkWidget *control, IocControlEdit edit, const char *value_json, gpointer data);

/* Returns a floating control root. The caller owns data. Both creation and
 * updates borrow the complete model state only until they return. */
GtkWidget *ioc_control_new(yyjson_val *state, IocControlChanged changed, gpointer data);

gboolean ioc_control_valid(yyjson_val *state);
/* A structurally valid selection awaiting a matching option/index patch.
 * These controls can be shown disabled, but cannot send edits. */
gboolean ioc_control_waiting(yyjson_val *state);
/* Allowed user action for a previously validated, ready model. */
gboolean ioc_control_allows(yyjson_val *state, IocControlEdit edit);

/* The current model's continuous_update preference, queried on the control root. */
gboolean ioc_control_continuous(GtkWidget *control);

/* Silent. Invalid or incompatible state leaves the current control untouched.
 * During a slider drag, value-only updates leave the thumb under pointer control. */
gboolean ioc_control_update(GtkWidget *control, yyjson_val *state);
