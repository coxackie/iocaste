#pragma once

#include "window.h"

void ioc_presentation_setup(IocWindow *self);
void ioc_presentation_update(IocWindow *self, gboolean ready);
/* Original zero-based saved output of the current cell, not a preview block. */
void ioc_presentation_search(IocWindow *self, guint ordinal, const char *query);
/* Live widget records (no card) are not part of the saved cell's outputs. */
GtkWidget *ioc_presentation_table_button(const IocBlock *block, GtkWidget *card);
GtkWidget *ioc_presentation_error_button(GtkWidget *card, guint ordinal);

/* Publish an already prepared representation to a new local file only.
 * NULL MIME denotes a stream or traceback. Safe to call on a worker. */
gboolean ioc_presentation_write(GFile *file, const char *mime, GBytes *bytes, GError **error);
