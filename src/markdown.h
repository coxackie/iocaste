#pragma once

#include "notebook.h"
#include <gtk/gtk.h>

/* Decode one md4c MD_TEXT_ENTITY token; zero means keep the spelling literal. */
G_GNUC_INTERNAL gunichar ioc_markdown_entity(const char *text, gsize len);

/* GTK thread. Replaces the preview using borrowed data; NULL clears it. */
void ioc_markdown_show(GtkBox *preview, const IocCell *cell);
