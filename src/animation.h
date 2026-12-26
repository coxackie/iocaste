#pragma once

#include <adwaita.h>

typedef struct {
    GdkTexture *texture;
    guint delay_ms;
} IocFrame;

/* Borrows the frame array and retains it for the lifetime of the controls. */
void ioc_animation_show(AdwClamp *slot, GtkWidget *picture, guint width, GArray *frames);
