#pragma once

#include <glib.h>
#include <yyjson.h>

#define IOC_MESH_MIME "application/vnd.plotly.v1+json"

typedef struct {
    float start[3], end[3], rgb[3], width;  /* Width in logical pixels. */
} IocSegment;

typedef struct {
    float center[3], rgb[3], diameter, edge_rgb[3], edge_width; /* Logical pixels. */
} IocMarker;

#define IOC_MAX_TICKS 64
#define IOC_LABEL_BYTES 128
#define IOC_MAX_STOPS 256

typedef struct {
    float fraction; /* Position between the low and high ends of this axis. */
    char text[IOC_LABEL_BYTES + 1];
} IocTick;

typedef struct {
    double low, high;
    float half; /* Normalized drawing range is [-half, half]. */
    gboolean visible, line, grid, labels;
    int marks; /* -1 inside, 0 none, +1 outside */
    float ink[3], stroke[3], grid_color[3];
    char title[IOC_LABEL_BYTES + 1];
    guint n_ticks;
    IocTick ticks[IOC_MAX_TICKS];
} IocAxis;

typedef struct {
    IocAxis axes[3];
    float background[3];
    gboolean boxed;
    float azimuth, elevation, perspective;
} IocScene;

typedef struct {
    guint n_indices, n_stops;
    float (*stops)[4];  /* RGB and position, or NULL for vertex RGB. */
} IocDraw;

typedef struct {
    IocScene scene;
    float (*vertices)[9];  /* Centered XYZ, RGB or (fraction, 0, 0), optional smooth normal. */
    guint32 *indices;
    guint n_vertices, n_indices;
    IocDraw *draws;  /* Contiguous index runs in trace order, omitted for all-RGB scenes. */
    guint n_draws;
    IocSegment *segments;
    guint n_segments;
    IocMarker *markers;
    guint n_markers;
    float max_diameter;  /* Logical pixels, zero without markers. */
} IocMesh;

/* Cheap trace-count/type filter before snapshotting for the worker. */
gboolean ioc_mesh_candidate(yyjson_val *plot);
/* Borrows the isolated Plotly value. Returns NULL for unsupported figures. */
IocMesh *ioc_mesh_decode(yyjson_val *plot);
void ioc_mesh_free(IocMesh *mesh);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocMesh, ioc_mesh_free)
