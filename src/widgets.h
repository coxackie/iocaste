#pragma once

#include "window.h"

/* One live registry per owned kernel. Saved MIME bundles never attach to it. */
IocWidgets *ioc_widgets_new(IocWindow *window, CylleneSession *session);
void ioc_widgets_free(IocWidgets *widgets);
void ioc_widgets_enable(IocWidgets *widgets, gboolean enabled);
gboolean ioc_widgets_pending(IocWidgets *widgets);
gboolean ioc_widgets_needs_sync(IocWidgets *widgets);
gboolean ioc_widgets_busy(IocWidgets *widgets);
gboolean ioc_widgets_interrupt(IocWidgets *widgets);
GtkWidget *ioc_widgets_view(IocWidgets *widgets, const IocBlock *block);
