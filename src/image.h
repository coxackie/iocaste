#pragma once

#include <gtk/gtk.h>
#include "output.h"

typedef enum { IOC_IMAGE_ATTACHMENT, IOC_IMAGE_RESULT, IOC_IMAGE_ALTERNATIVE } IocImageMode;

/* Validate SVG text or decode canonical base64 in place and check the raster signature. */
G_GNUC_INTERNAL gboolean ioc_image_decode_payload(GString *text, const char *type);

/* GTK thread. Borrows all inputs; returns a floating slot, or NULL if the
 * bundle has no supported key. Removing the slot cancels pending work. */
GtkWidget *ioc_image_new(yyjson_val *data, yyjson_val *metadata, const char *fallback, IocImageMode mode);
GtkWidget *ioc_image_result(const IocBlock *block, const char *plain, const char *notice, IocImageMode mode);
/* Start a selected 3D fallback before mapping a staged result. */
gboolean ioc_image_start_alternative(GtkWidget *slot, gboolean notify_parent);
/* A single raster alternative, with the usual sandbox and fallback limits.
 * Original file bytes are separately available without rendering a texture. */
GtkWidget *ioc_image_selected(const IocBlock *block, const char *mime);
GBytes *ioc_image_bytes(yyjson_val *data, const char *mime);
GtkWidget *ioc_display_math(const char *tex);
void ioc_inline_math(GtkOverlay *overlay, guint start, guint len);

/* Once per detached subtree, after construction. Calls ready on the GTK
 * thread (possibly immediately) after its submitted images and math finish.
 * Releasing the subtree cancels notification without retaining any widgets. */
void ioc_image_when_ready(GtkWidget *subtree, void (*ready)(GtkWidget *));
