#pragma once

#include <gtk/gtk.h>
#include <yyjson.h>

/* Takes the unparented ordinary MIME widget. Returns it or a preview panel
 * containing it. No references to the borrowed figure survive this call. */
GtkWidget *ioc_viewer_new(yyjson_val *plot, GtkWidget *original);
/* Before first layout, carry user adjustments between two valid 3D panels. */
void ioc_viewer_inherit(GtkWidget *panel, GtkWidget *previous);

/* Capture on the GTK thread. The returned image is independent of the viewer. */
GdkTexture *ioc_plot_capture(GtkWidget *area, GError **error);
gboolean ioc_plot_write_png(GdkTexture *image, GFile *file, GError **error);
void ioc_plot_export(GtkWidget *area);
