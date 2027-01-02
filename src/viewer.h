#pragma once

#include <gtk/gtk.h>
#include <yyjson.h>

/* Takes the unparented ordinary MIME widget. Returns it or a preview panel
 * containing it. No references to the borrowed figure survive this call. */
GtkWidget *ioc_viewer_new(yyjson_val *plot, GtkWidget *original);
/* As above, without editor controls. Notify the detached column once the
 * mesh or its image fallback has been selected, possibly synchronously. */
GtkWidget *ioc_viewer_slide(yyjson_val *plot, GtkWidget *original, GtkWidget *column, void (*settled)(GtkWidget *));
/* Before first layout, carry user adjustments between two valid 3D panels. */
void ioc_viewer_inherit(GtkWidget *panel, GtkWidget *previous);

/* Use the same pixel limits for the GL target and its PNG snapshot. */
#define IOC_PLOT_MAX_SIDE 8192
#define IOC_PLOT_MAX_PIXELS 16777216

enum { IOC_STILL_WIDTH = 1600, IOC_STILL_HEIGHT = 680 };

/* Borrow an immutable figure on the export worker. The GTK thread must
 * service the default context; its owner can also call directly. Returns
 * a new 1600×680 memory texture at the initial view, or NULL on failure,
 * cancellation or a two-second worker wait timeout. No window is needed. */
GdkTexture *ioc_viewer_still(yyjson_val *plot, GCancellable *cancel);

/* Capture on the GTK thread. The returned image is independent of the viewer. */
GdkTexture *ioc_plot_capture(GtkWidget *area, GError **error);
gboolean ioc_plot_write_png(GdkTexture *image, GFile *file, GError **error);
void ioc_plot_export(GtkWidget *area);
