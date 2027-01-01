#pragma once

#include <glib.h>

typedef struct {
    guint zoom;   /* Zero follows the presentation surface. */
    guint depth;  /* Markdown heading levels 1 through depth. */
    gboolean markers;
} IocSlideSettings;

/* Shared on the main thread. Persist changes once at application shutdown. */
IocSlideSettings *ioc_slide_settings(void);
void ioc_slide_settings_save(void);
