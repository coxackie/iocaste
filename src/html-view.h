#pragma once

#include <gtk/gtk.h>
#include "html.h"

/* Both functions borrow the parsed content. */
GtkWidget *ioc_html_view_new(const GPtrArray *blocks);
void ioc_html_style_label(GtkLabel *label, const GArray *runs, guint limit);
