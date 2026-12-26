#pragma once

#include "mesh.h"
#include <gtk/gtk.h>

/* Four frame edges and at most two grid segments per tick per axis. */
#define IOC_MAX_GUIDES (3 * (4 + 2 * IOC_MAX_TICKS))

typedef struct {
    float azimuth, elevation, zoom, x, y;
} IocCamera;

typedef struct {
    float rotation[9], projection[4], perspective;
    int width, height;
    struct {
        float start[3];
        float nx, ny;
        gboolean visible;
    } edges[3];
} IocView;

/* The GL passes and the GTK text layer use one projection for the entire frame. */
guint ioc_guides_prepare(IocView *view, const IocScene *scene, const IocCamera *camera,
                         GtkWidget *area, IocSegment lines[IOC_MAX_GUIDES]);
void ioc_guides_snapshot(const IocView *view, const IocScene *scene, GtkWidget *area, GtkSnapshot *snapshot);
