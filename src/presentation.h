#pragma once

#include "window.h"

void ioc_presentation_setup(IocWindow *self);
void ioc_presentation_update(IocWindow *self, gboolean ready);

/* Publish an already prepared representation to a new local file only.
 * NULL MIME denotes a stream or traceback. Safe to call on a worker. */
gboolean ioc_presentation_write(GFile *file, const char *mime, GBytes *bytes, GError **error);
