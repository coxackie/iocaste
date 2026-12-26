#pragma once

#include "control.h"

/* IntRangeSlider and FloatRangeSlider use a single ordered value pair. */
gboolean ioc_range_valid(yyjson_val *state);
GtkWidget *ioc_range_new(yyjson_val *state, IocControlChanged changed, gpointer data);
gboolean ioc_range_update(GtkWidget *root, yyjson_val *state);
gboolean ioc_range_continuous(GtkWidget *root);
