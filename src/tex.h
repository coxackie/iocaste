#pragma once

#include "tex-format.h"
#include <adwaita.h>

/* Worker: returns owned ARGB32 pixels or NULL. Cancellation discards the
 * result; an already launched sandbox drains under its own five-second limit. */
GBytes *ioc_tex_render(const GString *tex, gboolean display, int em, IocTexSize *size, GCancellable *cancel);
/* Print measures once at IOC_TEX_PRINT_EM. Multiply size by scale for pixels. */
GBytes *ioc_tex_render_print(const GString *tex, gboolean display, gsize pixels_left,
                             IocTexSize *size, guint *scale, GCancellable *cancel);

/* GTK thread: one label/overlay per paragraph, or a clamp for a display. */
GtkWidget *ioc_tex_overlay(GtkLabel *label);
/* Borrows the original TeX and takes ownership of optional exact text/plain. */
void ioc_tex_show(GtkWidget *slot, GdkTexture *texture, const char *tex, char *plain, guint start, IocTexSize size);
