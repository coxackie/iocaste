#pragma once

#include "notebook.h"
#include <gtk/gtk.h>

/* GTK thread. Replaces the preview using borrowed data; NULL clears it. */
void ioc_markdown_show(GtkBox *preview, const IocCell *cell);
