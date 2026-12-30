#include "mesh.h"
#include "nbjson.h"

#include <math.h>
#include <string.h>

#define XYZ "\"x\":[0,2,0],\"y\":[0,0,1],\"z\":[0,0,0]"
#define IJK "\"i\":[0],\"j\":[1],\"k\":[2]"
#define MESH "\"type\":\"mesh3d\"," XYZ "," IJK
#define GRID "\"type\":\"surface\",\"z\":[[0,1,2],[3,4,5]]"
#define SCATTER(mode) "\"type\":\"scatter3d\",\"mode\":\"" mode "\""
#define LINES SCATTER("lines")
#define MARKERS SCATTER("markers")
#define BOTH SCATTER("lines+markers")
#define BW "\"colorscale\":[[0,\"#000000\"],[1,\"white\"]]"
#define OVERLAY(line) "{\"data\":[{" MESH "},{" line "}]}"
#define FIGURE(trace) "{\"data\":[{" trace "}]}"
#define TYPED(type, data) "{\"dtype\":\"" type "\",\"bdata\":\"" data "\"}"

static void check_mesh(const IocMesh *mesh)
{
    g_assert_nonnull(mesh);
    g_assert_true(mesh->n_indices || mesh->n_segments || mesh->n_markers);
    g_assert_true(mesh->n_indices ? mesh->n_vertices >= 3 : mesh->n_vertices == 0);
    g_assert_cmpuint(mesh->n_indices % 3, ==, 0);
    guint indices = 0, palettes = 0;
    for (guint i = 0; i < mesh->n_draws; i++) {
        const IocDraw *draw = &mesh->draws[i];
        g_assert_cmpuint(draw->n_indices, >, 0);
        g_assert_cmpuint(draw->n_indices % 3, ==, 0);
        indices += draw->n_indices;
        g_assert_true((draw->stops != NULL) == (draw->n_stops != 0));
        if (draw->n_stops) {
            palettes++;
            g_assert_cmpuint(draw->n_stops, >, 2);
            g_assert_cmpuint(draw->n_stops, <=, 256);
            g_assert_cmpfloat(draw->stops[0][3], ==, 0);
            g_assert_cmpfloat(draw->stops[draw->n_stops - 1][3], ==, 1);
        }
    }
    g_assert_cmpuint(indices, ==, palettes ? mesh->n_indices : 0);
    double max_radius = 0;
    for (guint i = 0; i < mesh->n_vertices; i++) {
        const float *v = mesh->vertices[i];
        double radius = hypot(hypot(v[0], v[1]), v[2]);
        g_assert_cmpfloat(radius, <=, 1.000001);
        max_radius = MAX(max_radius, radius);
        double normal = hypot(hypot(v[6], v[7]), v[8]);
        g_assert_true(normal == 0 || fabs(normal - 1) < 1e-6);
        for (guint j = 3; j < 6; j++) {
            g_assert_cmpfloat(v[j], >=, 0);
            g_assert_cmpfloat(v[j], <=, 1);
        }
    }
    for (guint i = 0; i < mesh->n_segments; i++) {
        const IocSegment *s = &mesh->segments[i];
        g_assert_true(s->start[0] != s->end[0] || s->start[1] != s->end[1] || s->start[2] != s->end[2]);
        g_assert_cmpfloat(s->width, >, 0);
        g_assert_cmpfloat(s->width, <=, 32);
        for (guint j = 0; j < 3; j++) {
            g_assert_cmpfloat(s->rgb[j], >=, 0);
            g_assert_cmpfloat(s->rgb[j], <=, 1);
        }
        const float *ends[] = { s->start, s->end };
        for (guint j = 0; j < 2; j++) {
            const float *v = ends[j];
            double radius = hypot(hypot(v[0], v[1]), v[2]);
            g_assert_cmpfloat(radius, <=, 1.000001);
            max_radius = MAX(max_radius, radius);
        }
    }
    for (guint i = 0; i < mesh->n_markers; i++) {
        const IocMarker *m = &mesh->markers[i];
        g_assert_cmpfloat(hypot(hypot(m->center[0], m->center[1]), m->center[2]), <=, 1.000001);
        g_assert_cmpfloat(m->diameter, >, 0);
        g_assert_cmpfloat(m->diameter, <=, 64);
        g_assert_cmpfloat(m->edge_width, >=, 0);
        for (guint j = 0; j < 3; j++) {
            g_assert_true(m->rgb[j] >= 0 && m->rgb[j] <= 1);
            g_assert_true(m->edge_rgb[j] >= 0 && m->edge_rgb[j] <= 1);
        }
    }
    /* A lone marker may be at the origin. */
    if (mesh->n_indices || mesh->n_segments)
        g_assert_cmpfloat(max_radius, >, 0);
    const IocAxis *axes = mesh->scene.axes;
    if (axes[0].high > axes[0].low || axes[1].high > axes[1].low || axes[2].high > axes[2].low)
        g_assert_cmpfloat_with_epsilon(hypot(hypot(axes[0].half, axes[1].half), axes[2].half), 1, 1e-6);
    for (guint i = 0; i < mesh->n_indices; i++)
        g_assert_cmpuint(mesh->indices[i], <, mesh->n_vertices);
}

static IocMesh *decode(const char *json)
{
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), 0);
    g_autoptr(yyjson_doc) raw = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(doc);
    g_assert_nonnull(raw);
    g_autoptr(IocMesh) a = ioc_mesh_decode(yyjson_doc_get_root(doc));
    g_autoptr(IocMesh) b = ioc_mesh_decode(yyjson_doc_get_root(raw));
    g_assert_true((a == NULL) == (b == NULL));
    if (a) {
        g_assert_true(ioc_mesh_candidate(yyjson_doc_get_root(doc)));
        check_mesh(a);
        g_assert_cmpmem(&a->scene, sizeof a->scene, &b->scene, sizeof b->scene);
        g_assert_cmpuint(a->n_draws, ==, b->n_draws);
        for (guint i = 0; i < a->n_draws; i++) {
            const IocDraw *x = &a->draws[i], *y = &b->draws[i];
            g_assert_cmpuint(x->n_indices, ==, y->n_indices);
            g_assert_cmpmem(x->stops, x->n_stops * sizeof *x->stops, y->stops, y->n_stops * sizeof *y->stops);
        }
        g_assert_cmpmem(a->segments, a->n_segments * sizeof *a->segments,
                        b->segments, b->n_segments * sizeof *b->segments);
        g_assert_cmpfloat(a->max_diameter, ==, b->max_diameter);
        g_assert_cmpmem(a->markers, a->n_markers * sizeof *a->markers,
                        b->markers, b->n_markers * sizeof *b->markers);
        g_assert_cmpmem(a->vertices, a->n_vertices * sizeof *a->vertices,
                        b->vertices, b->n_vertices * sizeof *b->vertices);
        g_assert_cmpmem(a->indices, a->n_indices * sizeof *a->indices,
                        b->indices, b->n_indices * sizeof *b->indices);
    }
    return g_steal_pointer(&a);
}

static void reject(const char *json)
{
    g_autoptr(IocMesh) mesh = decode(json);
    if (mesh)
        g_error("unexpectedly accepted %.300s", json);
}

static void xyz(const IocMesh *mesh, guint i, double x, double y, double z)
{
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][0], x, 1e-6);
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][1], y, 1e-6);
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][2], z, 1e-6);
}

static void rgb(const IocMesh *mesh, guint i, double r, double g, double b)
{
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][3], r, 1e-6);
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][4], g, 1e-6);
    g_assert_cmpfloat_with_epsilon(mesh->vertices[i][5], b, 1e-6);
}

static void tetrahedron(const IocMesh *mesh)
{
    const guint32 faces[] = { 0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3 };
    g_assert_cmpuint(mesh->n_vertices, ==, 4);
    g_assert_cmpmem(mesh->indices, mesh->n_indices * sizeof(guint32), faces, sizeof faces);
    double s = 1 / sqrt(14);
    xyz(mesh, 0, -2*s, -s, -3*s);
    xyz(mesh, 1,  2*s, -s, -3*s);
    xyz(mesh, 2, -2*s,  s, -3*s);
    xyz(mesh, 3, -2*s, -s,  3*s);
    for (guint i = 0; i < 4; i++) {
        g_assert_cmpfloat(mesh->vertices[i][5], >, mesh->vertices[i][3]);
        for (guint j = 6; j < 9; j++)
            g_assert_cmpfloat(mesh->vertices[i][j], ==, 0);
    }
}

static void sine_grid(const IocMesh *mesh)
{
    g_assert_cmpuint(mesh->n_vertices, ==, 63);
    g_assert_cmpuint(mesh->n_indices, ==, 96 * 3);
    double scale = mesh->vertices[8][0] / 2;
    g_assert_cmpfloat(scale, >, 0);
    guint next = 0;
    for (guint row = 0; row < 7; row++) {
        for (guint col = 0; col < 9; col++) {
            guint i = row * 9 + col;
            double x = col * .5 - 2, y = row * .5 - 1.5;
            xyz(mesh, i, x * scale, y * scale, sin(x * y) * scale);
            if (row < 6 && col < 8) {
                const guint32 cell[] = { i, i + 1, i + 10, i, i + 10, i + 9 };
                g_assert_cmpmem(mesh->indices + next, sizeof cell, cell, sizeof cell);
                next += 6;
            }
        }
    }
    g_assert_cmpint(memcmp(mesh->vertices[0] + 3, mesh->vertices[8] + 3, 3 * sizeof(float)), !=, 0);
}

static void fixture(void)
{
    g_autofree char *json = NULL;
    gsize len;
    g_assert_true(g_file_get_contents("tests/fixtures/m3-formats.ipynb", &json, &len, NULL));
    for (guint raw = 0; raw < 2; raw++) {
        g_autoptr(yyjson_doc) doc = yyjson_read(json, len, raw ? YYJSON_READ_NUMBER_AS_RAW : 0);
        g_assert_nonnull(doc);
        yyjson_val *cells = yyjson_obj_get(yyjson_doc_get_root(doc), "cells");
        yyjson_val *outputs = yyjson_obj_get(yyjson_arr_get_first(cells), "outputs");
        guint tetra = 0, grids = 0;
        size_t i, n;
        yyjson_val *output;
        yyjson_arr_foreach(outputs, i, n, output) {
            yyjson_val *plot = yyjson_obj_get(yyjson_obj_get(output, "data"), IOC_MESH_MIME);
            if (!plot)
                continue;
            g_autoptr(IocMesh) mesh = ioc_mesh_decode(plot);
            check_mesh(mesh);
            if (mesh->n_vertices == 4) {
                tetrahedron(mesh);
                tetra++;
            } else {
                sine_grid(mesh);
                grids++;
            }
        }
        g_assert_cmpuint(tetra, ==, 2);
        g_assert_cmpuint(grids, ==, 2);
    }
}

static void typed(void)
{
    g_autoptr(IocMesh) mesh = decode(FIGURE(
        "\"type\":\"mesh3d\",\"x\":" TYPED("f4", "AAAAAAAAAEAAAAAA") ","
        "\"y\":" TYPED("i2", "/////wAA") ",\"z\":" TYPED("i4", "/P////z////8////") ","
        "\"i\":" TYPED("i1", "AA==") ",\"j\":" TYPED("u1", "AQ==") ",\"k\":" TYPED("u4", "AgAAAA==")));
    g_assert_nonnull(mesh);
    double s = 1 / sqrt(5);
    xyz(mesh, 0, -2*s, -s, 0);
    xyz(mesh, 1,  2*s, -s, 0);
    xyz(mesh, 2, -2*s,  s, 0);
    const guint32 faces[] = { 0, 1, 2 };
    g_assert_cmpmem(mesh->indices, mesh->n_indices * sizeof(guint32), faces, sizeof faces);

    g_autoptr(IocMesh) grid = decode(FIGURE(
        "\"type\":\"surface\",\"x\":{\"dtype\":\"u1\",\"shape\":\"3\",\"bdata\":\"AAEC\"},"
        "\"z\":{\"dtype\":\"i2\",\"shape\":\"2, 3\",\"bdata\":\"/f/+////AAABAAIA\"}"));
    g_assert_nonnull(grid);
    const guint32 cells[] = { 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4 };
    g_assert_cmpmem(grid->indices, grid->n_indices * sizeof(guint32), cells, sizeof cells);
    s = 1 / sqrt(30);
    xyz(grid, 0, -2*s, -s, -5*s);
    xyz(grid, 2,  2*s, -s, -s);
    xyz(grid, 5,  2*s,  s,  5*s);
}

static void normalization(void)
{
    g_autoptr(IocMesh) shifted = decode(FIGURE(
        "\"type\":\"mesh3d\",\"x\":[1e9,1000000002,1e9,1e9],\"y\":[1e9,1e9,1000000001,1e9],"
        "\"z\":[1e9,1e9,1e9,1000000003],\"i\":[0,0,0,1],\"j\":[2,1,3,2],\"k\":[1,3,2,3]"));
    g_assert_nonnull(shifted);
    tetrahedron(shifted);
    const char *cases[] = {
        FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[-1.79e308,1.79e308,-1.79e308],"
               "\"y\":[-1.79e308,-1.79e308,1.79e308],\"z\":[0,0,0]"),
        FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[0,5e-324,0],\"y\":[0,0,5e-324],\"z\":[1e308,1e308,1e308]"),
        FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[1,1.0000000000000002,1],"
               "\"y\":[1,1,1.0000000000000002],\"z\":[0,0,0]")
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(IocMesh) mesh = decode(cases[i]);
        g_assert_nonnull(mesh);
        double s = 1 / sqrt(2);
        xyz(mesh, 0, -s, -s, 0);
        xyz(mesh, 1,  s, -s, 0);
        xyz(mesh, 2, -s,  s, 0);
    }
}

static void degeneracy(void)
{
    /* Repeated index, collinear, valid, lost on f32 conversion, valid reversed. */
    const char data[] = "\"type\":\"mesh3d\",\"x\":[0,1,2,0,1e-12],\"y\":[0,0,0,1,0],\"z\":[0,0,0,0,0],"
                        "\"i\":[1,0,0,0,3],\"j\":[1,1,2,4,1],\"k\":[2,2,3,3,0]";
    g_autofree char *plain = g_strdup_printf(FIGURE("%s"), data);
    g_autoptr(IocMesh) mesh = decode(plain);
    g_assert_nonnull(mesh);
    const guint32 faces[] = { 0, 2, 3, 3, 1, 0 };
    g_assert_cmpmem(mesh->indices, mesh->n_indices * sizeof(guint32), faces, sizeof faces);
    /* Face colors follow source faces, even through both degeneracy passes. */
    g_autofree char *json = g_strdup_printf(FIGURE("%s,\"facecolor\":[\"#000000\",\"#ffffff\","
        "\"rgb(255,0,0)\",\"#0000ff\",\"rgba(0,255,0,1)\"]"), data);
    g_autoptr(IocMesh) colored = decode(json);
    g_assert_nonnull(colored);
    g_assert_cmpuint(colored->n_indices, ==, 6);
    for (guint i = 0; i < 6; i++) {
        guint v = colored->indices[i];
        rgb(colored, v, i < 3, i >= 3, 0);
        g_assert_cmpmem(colored->vertices[v], 3 * sizeof(float), mesh->vertices[faces[i]], 3 * sizeof(float));
    }
    reject(FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[1,2,3],\"y\":[2,4,6],\"z\":[3,6,9]"));
    reject(FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[1,1,1],\"y\":[1,1,1],\"z\":[1,1,1]"));
    reject(FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":[0],\"j\":[0],\"k\":[1]"));
}

static void mesh_color(void)
{
    const char *colors[] = { "#0caBFF", "rgb(12, 171, 255)", "rgba( 12,171,255, 1.0 )" };
    for (guint i = 0; i < G_N_ELEMENTS(colors); i++) {
        g_autofree char *json = g_strdup_printf(
            "{\"data\":[{" MESH ",\"scene\":\"scene\",\"visible\":true,\"opacity\":1.0,\"color\":\"%s\","
            "\"colorscale\":[[0,\"#000000\"],[1,\"#ffffff\"]],\"showlegend\":false,\"name\":\"mesh\"}],"
            "\"layout\":{\"scene\":{\"xaxis\":{\"type\":\"-\",\"range\":[-1,3]},\"yaxis\":{\"type\":\"linear\"},"
            "\"camera\":{},\"aspectmode\":\"cube\"},\"scene2\":{},\"template\":{\"data\":{\"mesh3d\":[{}]}}},\"config\":{}}", colors[i]);
        g_autoptr(IocMesh) mesh = decode(json);
        g_assert_nonnull(mesh);
        for (guint j = 0; j < mesh->n_vertices; j++)
            rgb(mesh, j, 12./255, 171./255, 1);
    }
}

static void surface_color(void)
{
    g_autoptr(IocMesh) stops = decode(FIGURE(GRID ",\"colorscale\":[[0,\"#000000\"],[1,\"rgb(0,1,2)\"]]"));
    rgb(stops, 5, 0, 1. / 255, 2. / 255);
    g_autoptr(IocMesh) mesh = decode(FIGURE(
        GRID ",\"xaxis\":\"x\",\"yaxis\":\"y\",\"zaxis\":\"z\",\"hidesurface\":false,\"opacity\":null,\"cmin\":1,\"cmax\":5,\"showscale\":true,"
        "\"colorscale\":[[0,\"#000000\"],[0.5,\"rgba(255,0,0,1)\"],[1,\"#FFFFFF\"]]"));
    g_assert_nonnull(mesh);
    const float scale[][4] = { {0,0,0,0}, {1,0,0,.5}, {1,1,1,1} };
    const float fractions[] = { 0, 0, .25, .5, .75, 1 };
    g_assert_cmpuint(mesh->n_draws, ==, 1);
    const IocDraw *draw = mesh->draws;
    g_assert_cmpmem(draw->stops, draw->n_stops * sizeof *draw->stops, scale, sizeof scale);
    for (guint i = 0; i < G_N_ELEMENTS(fractions); i++)
        g_assert_cmpfloat(mesh->vertices[i][3], ==, fractions[i]);
    g_autoptr(IocMesh) clipped = decode(FIGURE(
        GRID ",\"zmin\":0,\"zmax\":2,\"colorscale\":[[0,\"#000000\"],[1,\"#00ff00\"]]"));
    g_assert_nonnull(clipped);
    rgb(clipped, 1, 0, .5, 0);
    rgb(clipped, 4, 0, 1, 0);
    g_autoptr(IocMesh) flat = decode(FIGURE(
        "\"type\":\"surface\",\"x\":[-2,-1,2],\"y\":[10,12],\"z\":[[7,7,7],[7,7,7]],"
        "\"colorscale\":[[0,\"#000000\"],[1,\"#ffffff\"]]"));
    g_assert_nonnull(flat);
    double s = 1 / sqrt(5);
    xyz(flat, 1, -s, -s, 0);
    xyz(flat, 5, 2*s, s, 0);
    rgb(flat, 0, .5, .5, .5);
    g_autoptr(IocMesh) huge = decode(FIGURE(
        GRID ",\"cmin\":-1.7e308,\"cmax\":1.7e308,\"colorscale\":[[0,\"#000000\"],[1,\"#ffffff\"]]"));
    g_assert_nonnull(huge);
    rgb(huge, 0, .5, .5, .5);
}

static void mixed(void)
{
    g_autoptr(IocMesh) mesh = decode("{\"data\":[{" MESH ",\"vertexcolor\":[\"Red\",\"rgb(0,255,0)\",\"rgba(0,0,255,1)\"]},"
        "{" LINES ",\"x\":[2,3],\"y\":[0,1],\"z\":[0,8],\"zmin\":0,\"zmax\":5,\"line\":{\"shape\":\"linear\"}},"
        "{" GRID ",\"x\":[2,3,4]," BW "},{" MARKERS ",\"x\":[1],\"y\":[3],\"z\":[0]}]}");
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_vertices, ==, 9);
    g_assert_null(mesh->draws); /* Literal RGB and two-stop gradients still share one draw. */
    const guint32 indices[] = { 0, 1, 2, 3, 4, 7, 3, 7, 6, 4, 5, 8, 4, 8, 7 };
    g_assert_cmpmem(mesh->indices, mesh->n_indices * sizeof *mesh->indices, indices, sizeof indices);
    g_assert_cmpuint(mesh->n_segments, ==, 1);
    g_assert_cmpuint(mesh->n_markers, ==, 1);
    double s = 1 / sqrt(89); /* X from both solids, Y from marker, Z from path. */
    xyz(mesh, 0, -4*s, -3*s, -8*s);
    xyz(mesh, 8, 4*s, -s, 2*s);
    g_assert_cmpmem(mesh->segments[0].start, 3 * sizeof(float), mesh->vertices[3], 3 * sizeof(float));
    g_assert_cmpfloat_with_epsilon(mesh->segments[0].end[2], 8*s, 1e-6);
    g_assert_cmpfloat_with_epsilon(mesh->markers[0].center[1], 3*s, 1e-6);
    for (guint i = 0; i < 3; i++)
        rgb(mesh, i, i == 0, i == 1, i == 2);
    rgb(mesh, 8, 1, 1, 1); /* Color limits are local, unlike the fit. */
}

static void scalar_colors(void)
{
    g_autoptr(IocMesh) mesh = decode(FIGURE(MESH ",\"intensitymode\":\"vertex\",\"intensity\":"
        TYPED("u1", "AAEC") ",\"cmin\":-1,\"cmax\":3," BW));
    g_assert_nonnull(mesh);
    rgb(mesh, 0, .25, .25, .25);
    rgb(mesh, 2, .75, .75, .75);
    g_autoptr(IocMesh) flat = decode(FIGURE(MESH ",\"intensity\":[7,7,7]," BW));
    g_assert_nonnull(flat);
    rgb(flat, 1, .5, .5, .5);
    g_autoptr(IocMesh) constant = decode(FIGURE("\"type\":\"surface\",\"z\":[[7,7],[7,7]],\"zmin\":7,\"zmax\":7," BW));
    g_assert_nonnull(constant);
    rgb(constant, 0, .5, .5, .5);

    g_autoptr(IocMesh) grids = decode("{\"data\":[{" GRID "," BW ",\"surfacecolor\":[[9,7,5],[3,1,-1]]},"
        "{\"type\":\"surface\",\"z\":[[10,11,12],[13,14,15]]," BW ","
        "\"surfacecolor\":{\"dtype\":\"u1\",\"shape\":\"2, 3\",\"bdata\":\"BQQDAgEA\"}}]}");
    g_assert_nonnull(grids);
    g_assert_cmpuint(grids->n_vertices, ==, 12);
    for (guint i = 0; i < 12; i++) {
        double t = 1 - (i % 6) / 5.;
        rgb(grids, i, t, t, t);
    }
}

#define CYCLE "\"colorscale\":[[0,\"red\"],[0.5,\"lime\"],[1,\"rgba(255,0,0,1)\"]]"
#define STEPS "\"colorscale\":[[0,\"black\"],[0,\"red\"],[0.5,\"red\"],[0.5,\"blue\"],[1,\"blue\"],[1,\"white\"]]"

static void scalar_runs(void)
{
    /* The first solid loses one face in each degeneracy pass, then splits
     * into six corners. Neither operation may shift the palette bindings. */
    g_autoptr(IocMesh) mesh = decode("{\"data\":[{\"type\":\"mesh3d\",\"x\":[0,1,1,0,1e-12],\"y\":[0,0,1,1,0],\"z\":[0,0,0,0,0],"
        "\"i\":[0,0,0,0],\"j\":[0,1,4,2],\"k\":[1,2,3,3],\"facecolor\":[\"lime\",\"red\",\"lime\",\"blue\"]},"
        "{" MESH ",\"intensitymode\":\"vertex\",\"intensity\":" TYPED("u1", "AAEC") "," CYCLE "},"
        "{" MARKERS "," XYZ ",\"marker\":{\"color\":[0,1,2]," STEPS "}},"
        "{" GRID ",\"cmin\":0,\"cmax\":4," CYCLE "},"
        "{" GRID ",\"surfacecolor\":[[10,5,0],[0,5,10]]," STEPS "},"
        "{" MESH ",\"vertexcolor\":[\"blue\",\"red\",\"lime\"]}]}");
    g_assert_nonnull(mesh);
    const guint counts[] = { 6, 3, 12, 12, 3 };
    const guint first[] = { 0, 6, 9, 15, 21 };
    g_assert_cmpuint(mesh->n_draws, ==, G_N_ELEMENTS(counts));
    guint offset = 0;
    for (guint i = 0; i < mesh->n_draws; i++) {
        g_assert_cmpuint(mesh->draws[i].n_indices, ==, counts[i]);
        g_assert_cmpuint(mesh->indices[offset], ==, first[i]);
        offset += counts[i];
    }
    const IocDraw *draw = mesh->draws;
    g_assert_null(draw[0].stops);
    rgb(mesh, 0, 1, 0, 0);
    rgb(mesh, 3, 0, 0, 1);
    /* Equal endpoints use vertex RGB on surfaces, not mesh intensity. */
    const float cycle[][4] = { {1,0,0,0}, {0,1,0,.5}, {1,0,0,1} };
    g_assert_cmpmem(draw[1].stops, draw[1].n_stops * sizeof *draw[1].stops, cycle, sizeof cycle);
    g_assert_null(draw[2].stops);
    rgb(mesh, 9, 1, 0, 0);
    rgb(mesh, 10, .5, .5, 0);
    rgb(mesh, 11, 0, 1, 0);
    const float steps[][4] = { {0,0,0,0}, {1,0,0,0}, {1,0,0,.5}, {0,0,1,.5}, {0,0,1,1}, {1,1,1,1} };
    g_assert_cmpmem(draw[3].stops, draw[3].n_stops * sizeof *draw[3].stops, steps, sizeof steps);
    for (guint i = 0; i < 3; i++) {
        g_assert_cmpfloat(mesh->vertices[6 + i][3], ==, i * .5);
        g_assert_cmpfloat(mesh->vertices[15 + i][3], ==, 1 - i * .5);
    }
    g_assert_null(draw[4].stops);
    rgb(mesh, 21, 0, 0, 1);
    g_assert_cmpuint(mesh->n_markers, ==, 3);
    for (guint i = 0; i < 3; i++)
        g_assert_cmpmem(mesh->markers[i].rgb, sizeof mesh->markers[i].rgb, steps[2*i + 1], sizeof mesh->markers[i].rgb);
}

static void scatter(void)
{
    g_autoptr(IocMesh) path = decode(FIGURE(LINES "," XYZ));
    g_assert_nonnull(path);
    g_assert_cmpuint(path->n_indices, ==, 0);
    g_assert_cmpuint(path->n_markers, ==, 0);
    g_assert_cmpfloat(path->max_diameter, ==, 0);
    g_assert_cmpuint(path->n_segments, ==, 2);
    g_assert_cmpfloat_with_epsilon(path->segments[1].end[1], 1 / sqrt(5), 1e-6);

    g_autoptr(IocMesh) one = decode(FIGURE(MARKERS ",\"x\":[9],\"y\":[-3],\"z\":[2],"
        "\"marker\":{\"symbol\":\"circle\",\"size\":64,\"color\":\"rgba(0,154,250,1.000)\","
        "\"line\":{\"color\":\"#ff0080\",\"width\":1.5}}"));
    g_assert_nonnull(one);
    g_assert_cmpuint(one->n_indices, ==, 0);
    g_assert_cmpuint(one->n_segments, ==, 0);
    g_assert_cmpuint(one->n_markers, ==, 1);
    const IocMarker *m = one->markers;
    const double position[] = { 9, -3, 2 };
    for (guint j = 0; j < 3; j++) {
        g_assert_cmpfloat(m->center[j], ==, 0);
        g_assert_cmpfloat(one->scene.axes[j].low, ==, position[j]);
        g_assert_cmpfloat(one->scene.axes[j].high, ==, position[j]);
    }
    g_assert_cmpfloat(m->diameter, ==, 64);
    g_assert_cmpfloat(one->max_diameter, ==, 64);
    g_assert_cmpfloat_with_epsilon(m->rgb[1], 154./255, 1e-6);
    g_assert_cmpfloat(m->edge_width, ==, 1.5);
    g_assert_cmpfloat_with_epsilon(m->edge_rgb[2], 128./255, 1e-6);

    g_autoptr(IocMesh) typed = decode(FIGURE(MARKERS ",\"x\":" TYPED("f4", "AAAAAAAAgD8AAMB/AACAPwAAAEA=")
        ",\"y\":[0,0,200,1,1],\"z\":[0,1,200,4,5],\"marker\":{\"size\":" TYPED("u1", "AQIDBAU=")
        ",\"color\":[0,1,2,3,4]," BW "}"));
    g_assert_nonnull(typed);
    g_assert_cmpuint(typed->n_markers, ==, 4);
    g_assert_cmpfloat(typed->scene.axes[2].high, ==, 5);
    g_assert_cmpfloat(typed->markers[2].diameter, ==, 4);
    g_assert_cmpfloat(typed->markers[2].rgb[0], ==, .75);
}

static void combined(void)
{
    g_autoptr(IocMesh) mesh = decode("{\"data\":[{" BOTH ",\"x\":[0,1,null,2,3],\"y\":[0,0,99,0,0],\"z\":[0,0,99,0,0],"
        "\"line\":{\"shape\":\"linear\",\"dash\":\"solid\",\"width\":3,\"color\":\"rgba(0,0,128,1.000)\"},"
        "\"marker\":{\"symbol\":\"circle\",\"size\":[2,3,4,5,6],\"line\":{\"width\":0},"
        "\"color\":[\"#ff0000\",\"#00ff00\",\"#ffffff\",\"#0000ff\",\"#000000\"]}},"
        "{" LINES "," XYZ ",\"line\":{\"color\":\"red\",\"width\":2}}]}");
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_markers, ==, 4);
    g_assert_cmpuint(mesh->n_segments, ==, 4);
    g_assert_cmpfloat(mesh->scene.axes[1].high, ==, 1);
    for (guint i = 0; i < 4; i++) {
        const IocSegment *s = &mesh->segments[i / 2];
        g_assert_cmpmem(i % 2 ? s->end : s->start, sizeof s->end, mesh->markers[i].center, sizeof s->end);
        g_assert_cmpfloat(s->width, ==, 3);
        g_assert_cmpfloat_with_epsilon(s->rgb[2], 128./255, 1e-6);
    }
    g_assert_cmpfloat(mesh->markers[2].diameter, ==, 5);
    g_assert_cmpfloat(mesh->markers[2].rgb[2], ==, 1);
    g_assert_cmpfloat(mesh->markers[2].rgb[0], ==, 0);
    g_assert_cmpfloat(mesh->segments[2].rgb[0], ==, 1);
    g_assert_cmpfloat(mesh->segments[3].width, ==, 2);
}

static void overlays(void)
{
    g_autoptr(IocMesh) mesh = decode("{\"data\":[{" LINES ",\"line\":{\"color\":\"#00ff80\",\"width\":0.5},"
        "\"x\":[0,2,null,0,0],\"y\":[0,0,null,1,0],\"z\":[0,0,null,0,3]},"
        "{" MESH "},{" LINES "," XYZ ",\"scene\":\"scene1\",\"connectgaps\":false,\"name\":\"axis\","
        "\"line\":{\"dash\":\"solid\",\"width\":3,\"color\":\"Red\"}}]}");
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_segments, ==, 4);
    g_assert_cmpuint(mesh->n_vertices, ==, 3);
    const IocSegment *s = mesh->segments;
    g_assert_cmpmem(s[0].start, sizeof s[0].start, mesh->vertices[0], sizeof s[0].start);
    g_assert_cmpmem(s[0].end, sizeof s[0].end, mesh->vertices[1], sizeof s[0].end);
    g_assert_cmpmem(s[1].start, sizeof s[1].start, mesh->vertices[2], sizeof s[1].start);
    g_assert_cmpfloat_with_epsilon(s[1].end[2], 3 / sqrt(14), 1e-6);
    g_assert_cmpfloat(s[1].width, ==, .5f);
    g_assert_cmpfloat_with_epsilon(s[1].rgb[2], 128./255, 1e-6);
    g_assert_cmpfloat(s[2].width, ==, 3);
    g_assert_cmpfloat(s[2].rgb[0], ==, 1);
    g_assert_cmpmem(s[2].end, sizeof s[2].end, s[3].start, sizeof s[3].start);
    g_assert_cmpmem(s[3].end, sizeof s[3].end, mesh->vertices[2], sizeof s[3].end);

    g_autoptr(IocMesh) grid = decode("{\"data\":[{" GRID "},{" LINES ","
        "\"x\":" TYPED("f4", "AAAAAAAAgD8AAMB/AACAPwAAAEA=") ","
        "\"y\":[0,0,200,1,1],\"z\":[0,1,200,4,15]}]}");
    g_assert_nonnull(grid);
    g_assert_cmpuint(grid->n_segments, ==, 2);
    g_assert_cmpmem(grid->segments[1].start, sizeof s->start, grid->vertices[4], sizeof s->start);
    g_assert_cmpfloat_with_epsilon(grid->segments[1].end[2], 15 / sqrt(230), 1e-6);
    g_assert_cmpuint(grid->n_draws, ==, 1);
    g_assert_cmpfloat(grid->vertices[5][3], ==, 1);
    const float gradient[][4] = { {.12f,.24f,.60f,0}, {.10f,.68f,.66f,.5f}, {1,.84f,.25f,1} };
    g_assert_cmpmem(grid->draws->stops, grid->draws->n_stops * sizeof *grid->draws->stops, gradient, sizeof gradient);

    g_autoptr(IocMesh) repeated = decode(OVERLAY(BOTH ",\"x\":[0,0,1,null,null,1,0],"
        "\"y\":[0,0,0,0,0,0,0],\"z\":[0,0,0,0,0,0,0],\"marker\":{\"size\":[1,32.5,3,64,5,6,7]}"));
    g_assert_nonnull(repeated);
    g_assert_cmpuint(repeated->n_segments, ==, 2);
    g_assert_cmpuint(repeated->n_markers, ==, 5);
    const IocMarker *m = repeated->markers;
    g_assert_cmpmem(m[0].center, sizeof m->center, m[1].center, sizeof m->center);
    g_assert_cmpfloat(m[1].diameter, ==, 32.5);
    g_assert_cmpfloat(m[3].diameter, ==, 6);
    g_assert_cmpfloat(repeated->max_diameter, ==, 32.5);
}

static void collapsed_paths(void)
{
    /* Only the first segment disappears in binary32. Keep the path and all marker styles. */
    g_autoptr(IocMesh) mesh = decode(FIGURE(BOTH ",\"x\":[0,1e-10,1],\"y\":[0,0,0],\"z\":[0,0,0],"
        "\"marker\":{\"size\":[1,2,3]}"));
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_segments, ==, 1);
    g_assert_cmpuint(mesh->n_markers, ==, 3);
    g_assert_cmpfloat(mesh->markers[1].diameter, ==, 2);
    const IocSegment *s = mesh->segments;
    g_assert_cmpmem(s->start, sizeof s->start, mesh->markers[1].center, sizeof s->start);
    g_assert_cmpmem(s->end, sizeof s->end, mesh->markers[2].center, sizeof s->end);

    /* Neither another trace, markers nor a different run across a gap can save a lost path. */
    reject(OVERLAY(LINES ",\"x\":[0,1e-10],\"y\":[0,0],\"z\":[0,0]"));
    reject(OVERLAY(BOTH ",\"x\":[0,1e-10],\"y\":[0,0],\"z\":[0,0]"));
    reject(FIGURE(LINES ",\"x\":[0,1,null,0,1e-10],\"y\":[0,0,0,0,0],\"z\":[0,0,0,0,0]"));
    reject(FIGURE(BOTH ",\"x\":[0,1e-10,null,0,1],\"y\":[0,0,0,0,0],\"z\":[0,0,0,0,0]"));
}

static void invalid_overlays(void)
{
    const char *cases[] = {
        FIGURE(SCATTER("lines+text") "," XYZ), OVERLAY(BOTH "," XYZ ",\"marker\":{\"size\":0}"),
        OVERLAY(LINES "," XYZ ",\"marker\":{}"), OVERLAY(LINES "," XYZ ",\"connectgaps\":true"),
        OVERLAY(LINES "," XYZ ",\"zmin\":0"), OVERLAY(LINES "," XYZ ",\"zmin\":2,\"zmax\":1"),
        OVERLAY(LINES "," XYZ ",\"scene\":\"scene2\""), OVERLAY(LINES "," XYZ ",\"visible\":false"),
        OVERLAY(LINES "," XYZ ",\"opacity\":0.4"), OVERLAY(LINES "," XYZ ",\"mode\":\"lines\""),
        OVERLAY(LINES ",\"x\":[1,2],\"y\":[1,2]"), OVERLAY(LINES ",\"x\":[1,2],\"y\":[1,2],\"z\":[1]"),
        OVERLAY(LINES ",\"x\":[0,null,1],\"y\":[0,0,0],\"z\":[0,0,0]"),
        OVERLAY(LINES ",\"x\":[0,0],\"y\":[1,1],\"z\":[0,0]"),
        OVERLAY(LINES ",\"x\":[0,1,\"x\"],\"y\":[0,0,0],\"z\":[0,0,0]"),
        OVERLAY(LINES ",\"x\":" TYPED("f4", "AAAAAAAAgD8AAIB/AACAPwAAAEA=") ",\"y\":[0,0,0,0,0],\"z\":[0,1,2,3,4]"),
        "{\"data\":[{" LINES "," XYZ "},{" GRID "},{" LINES "," XYZ ",\"line\":{\"dash\":\"dot\"}}]}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++)
        reject(cases[i]);
    const char *bad[] = { "null", "[]", "{\"color\":\"rgba(1,2,3,0.4)\"}", "{\"width\":-1}", "{\"width\":0}",
                          "{\"width\":33}", "{\"width\":true}", "{\"width\":1,\"width\":2}", "{\"color\":[0,1,2]}",
                          "{\"colorscale\":[]}", "{\"color\":\"url(file)\"}", "{\"dash\":\"dash\"}", "{\"shape\":\"spline\"}" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *json = g_strdup_printf(OVERLAY(LINES "," XYZ ",\"line\":%s"), bad[i]);
        reject(json);
    }
}

static void invalid_markers(void)
{
    const char *bad[] = {
        "\"symbol\":\"square\"", "\"opacity\":0.5", "\"sizemode\":\"area\"", "\"size\":0", "\"size\":64.01", "\"size\":true", "\"size\":1,\"size\":2",
        "\"size\":1e-99", "\"size\":[1,1e-45,2]", "\"size\":1e-30", "\"line\":{\"width\":1e-40}",
        "\"size\":[1,2]", "\"size\":[2,-1,2]", "\"size\":" TYPED("u1", "AAE!"), "\"color\":[0,1]", "\"color\":[0,null,1]",
        "\"color\":\"rgba(1,2,3,0.9)\"", "\"color\":[\"red\",\"blue\"]", "\"color\":[\"#ffffff\",\"bogus\",\"#000000\"]",
        "\"line\":{\"color\":\"rgba(1,2,3,0.5)\"}", "\"line\":{\"color\":[\"red\",\"blue\"]}", "\"line\":{\"width\":-1}",
        "\"line\":{\"width\":33}", "\"line\":{\"dash\":\"dot\"}", "\"unknown\":1"
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *json = g_strdup_printf(OVERLAY(MARKERS "," XYZ ",\"marker\":{%s}"), bad[i]);
        reject(json);
    }
    reject(FIGURE(MARKERS ",\"x\":[null],\"y\":[1],\"z\":[2]"));
    reject(FIGURE(MARKERS ",\"x\":[0,1],\"y\":[1],\"z\":[2,3]"));
    reject(FIGURE(MARKERS "," XYZ ",\"marker\":[]"));
    reject("{\"data\":[{" LINES "," XYZ "},{" MARKERS "," XYZ ",\"opacity\":0.5}]}");
}

static void overlay_limits(void)
{
    g_autoptr(GString) solids = g_string_new("{" MESH "}");
    g_autoptr(GString) scatter = g_string_new(NULL);
    for (guint i = 1; i < 16; i++)
        g_string_append(solids, ",{" GRID "}");
    for (guint i = 0; i < 32; i++)
        g_string_append(scatter, ",{" BOTH "," XYZ "}");
    g_autofree char *at = g_strconcat("{\"data\":[", solids->str, scatter->str, "]}", NULL);
    g_autoptr(IocMesh) many = decode(at);
    g_assert_nonnull(many);
    g_assert_cmpuint(many->n_vertices, ==, 3 + 15 * 6);
    g_assert_cmpuint(many->n_segments, ==, 64);
    g_assert_cmpuint(many->n_markers, ==, 96);
    g_autofree char *extra_solid = g_strconcat("{\"data\":[", solids->str, ",{" MESH "}]}", NULL);
    g_autofree char *extra_scatter = g_strconcat("{\"data\":[{" MARKERS "," XYZ "}", scatter->str, "]}", NULL);
    reject(extra_solid);
    reject(extra_scatter);

    /* Combined samples count once; a gap still consumes one sample. */
    g_autofree guint8 *buf = g_new(guint8, 65533);
    for (guint i = 0; i < 65533; i++)
        buf[i] = i % 2;
    g_autofree char *v = g_base64_encode(buf, 65533);
    g_autofree char *big = g_strdup_printf("{\"data\":[{" MARKERS ",\"x\":[0,null,1],\"y\":[0,0,0],\"z\":[0,0,0]},"
        "{" BOTH ",\"x\":" TYPED("u1", "%s") ",\"y\":" TYPED("u1", "%s") ",\"z\":" TYPED("u1", "%s") "}", v, v, v);
    g_autofree char *limit = g_strconcat(big, "]}", NULL);
    g_autoptr(IocMesh) full = decode(limit);
    g_assert_nonnull(full);
    g_assert_cmpuint(full->n_segments, ==, 65532);
    g_assert_cmpuint(full->n_markers, ==, 65535);
    g_autofree char *over = g_strconcat(big, ",{" MARKERS ",\"x\":[0],\"y\":[0],\"z\":[0]}]}", NULL);
    reject(over);
}

static void marker_area(void)
{
    /* At 1x, this diameter's squared coverage and the border are both FLT_MIN. */
    g_autoptr(IocMesh) tiny = decode(FIGURE(MARKERS "," XYZ ",\"marker\":{\"size\":1.0842021724855044e-19,"
        "\"line\":{\"width\":1.1754943508222875e-38}}"));
    g_assert_nonnull(tiny);
    g_assert_cmpfloat(tiny->markers[0].diameter, ==, 0x1p-63f);
    g_assert_cmpfloat(tiny->max_diameter, ==, 0x1p-63f);
    g_assert_cmpfloat(tiny->markers[0].edge_width, ==, G_MINFLOAT);

    /* 4094 repeated 64px markers leave two 64px squares in the 16 Mi-pixel budget. */
    g_autofree guint8 *buf = g_new0(guint8, 4094);
    g_autofree char *v = g_base64_encode(buf, 4094);
    g_autofree char *prefix = g_strdup_printf("{\"data\":[{" MARKERS ",\"x\":" TYPED("u1", "%s")
        ",\"y\":" TYPED("u1", "%s") ",\"z\":" TYPED("u1", "%s") ",\"marker\":{\"size\":64}},"
        "{" BOTH ",\"x\":[null,0,1],\"y\":[0,0,0],\"z\":[0,0,0],\"marker\":{\"size\":[64,32,32],\"line\":{\"width\":", v, v, v);
    g_autofree char *at = g_strconcat(prefix, "16}}}]}", NULL);
    g_autoptr(IocMesh) mesh = decode(at);
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_markers, ==, 4096);
    g_assert_cmpfloat(mesh->max_diameter, ==, 64);
    g_assert_cmpuint(mesh->n_segments, ==, 1);
    g_autofree char *border = g_strconcat(prefix, "16.5}}}]}", NULL);
    g_autofree char *extra = g_strconcat(prefix, "16}}},{" MARKERS ",\"x\":[0],\"y\":[0],\"z\":[0],\"marker\":{\"size\":1}}]}", NULL);
    reject(border);
    reject(extra);
}

#define SCENE(contents) "{\"data\":[{" GRID "}],\"layout\":{\"scene\":{" contents "}}}"

static void presentation(void)
{
    g_autoptr(IocMesh) mesh = decode("{\"data\":[{" GRID "},{" LINES "," XYZ "}],\"layout\":{"
        "\"meta\":{\"sceneBox\":false},\"scene\":{\"bgcolor\":\"#1020ff\",\"aspectmode\":\"manual\","
        "\"aspectratio\":{\"x\":3,\"y\":2,\"z\":1},\"camera\":{\"eye\":{\"x\":0,\"y\":-2,\"z\":2},"
        "\"projection\":{\"type\":\"perspective\"}},\"xaxis\":{\"range\":[-1,3],\"title\":{\"text\":\"α\"},"
        "\"ticks\":\"inside\",\"tickmode\":\"array\",\"tickvals\":[-2,0,2],\"ticktext\":[\"out\",\"zero\",\"π\"]},"
        "\"yaxis\":{\"showgrid\":true,\"gridcolor\":\"rgba(0,0,0,0.5)\",\"showline\":false,\"title\":\"<b>y</b>\"},"
        "\"zaxis\":{\"visible\":false}}}}");
    g_assert_nonnull(mesh);
    const IocScene *scene = &mesh->scene;
    const IocAxis *a = scene->axes;
    g_assert_false(scene->boxed);
    g_assert_cmpfloat_with_epsilon(scene->background[0], 16./255, 1e-6);
    g_assert_cmpfloat_with_epsilon(scene->elevation, G_PI_4, 1e-6);
    g_assert_cmpfloat(scene->azimuth, ==, 0);
    g_assert_cmpfloat(scene->perspective, >, 0);
    g_assert_cmpfloat(mesh->vertices[0][8], >, 0);
    g_assert_cmpfloat(a[0].low, ==, -1);
    g_assert_cmpfloat(a[0].high, ==, 3);
    g_assert_cmpstr(a[0].title, ==, "α");
    g_assert_cmpint(a[0].marks, ==, -1);
    g_assert_cmpuint(a[0].n_ticks, ==, 2);
    g_assert_cmpstr(a[0].ticks[1].text, ==, "π");
    g_assert_cmpfloat(a[0].ticks[1].fraction, ==, .75);
    g_assert_true(a[1].grid);
    g_assert_cmpfloat_with_epsilon(a[1].grid_color[2], .5, 1e-6);
    g_assert_false(a[1].line);
    g_assert_cmpstr(a[1].title, ==, "<b>y</b>");
    g_assert_false(a[2].visible);
    double s = 1 / sqrt(14);
    xyz(mesh, 0, -1.5*s, -2*s, -s);
    xyz(mesh, 5, 1.5*s, 2*s, s);
    g_assert_cmpmem(mesh->segments[0].start, 3 * sizeof(float), mesh->vertices[0], 3 * sizeof(float));
    g_autoptr(IocMesh) cube = decode(SCENE("\"aspectmode\":\"cube\",\"camera\":{\"projection\":\"orthographic\"},"
        "\"xaxis\":{\"tickvals\":" TYPED("u1", "AAEC") "},\"zaxis\":{\"showticklabels\":false,\"ticks\":\"\"}"));
    g_assert_nonnull(cube);
    g_assert_true(cube->scene.boxed);
    g_assert_cmpfloat(cube->scene.perspective, ==, 0);
    g_assert_cmpfloat(cube->scene.axes[0].half, ==, cube->scene.axes[2].half);
    g_assert_cmpstr(cube->scene.axes[0].ticks[2].text, ==, "2");
    g_assert_false(cube->scene.axes[2].labels);
    g_assert_cmpint(cube->scene.axes[2].marks, ==, 0);
    g_autoptr(IocMesh) dark = decode("{\"data\":[{" GRID "}],\"layout\":{\"template\":{\"layout\":"
        "{\"paper_bgcolor\":\"rgb(17,17,17)\"}}}}");
    g_assert_nonnull(dark);
    g_assert_cmpfloat_with_epsilon(dark->scene.background[0], 17./255, 1e-6);
    g_assert_cmpfloat(dark->scene.axes[0].ink[2], >, .9f);
}

#define TEMPLATE(traces, contents) "{\"data\":[{" traces "}],\"layout\":{\"template\":{" contents "}}}"

static void templates(void)
{
    g_autoptr(IocMesh) themed = decode(TEMPLATE(GRID "},{" BOTH "," XYZ,
        "\"layout\":{\"scene\":{\"xaxis\":{\"type\":\"linear\",\"showbackground\":true,\"gridcolor\":\"white\",\"ticks\":\"\"}}},"
        "\"data\":{\"surface\":[{\"type\":\"surface\",\"colorbar\":{}," BW "}],"
        "\"scatter3d\":[{\"type\":\"scatter3d\",\"line\":{\"colorbar\":{}},\"marker\":{\"symbol\":\"circle\",\"colorbar\":{}}}],"
        "\"mesh3d\":[{\"opacity\":0.5}]}"));
    g_assert_nonnull(themed);
    /* Explicit values win per leaf, not per object. Only used entries of each type matter. */
    g_autoptr(IocMesh) overridden = decode("{\"data\":[{" MARKERS "," XYZ ",\"opacity\":1,\"marker\":{\"symbol\":\"circle\"}}],"
        "\"layout\":{\"scene1\":{\"zaxis\":{\"type\":\"linear\"}},\"template\":{\"layout\":{\"scene\":{\"zaxis\":{\"type\":\"log\"}}},"
        "\"data\":{\"scatter3d\":[{\"opacity\":0.5,\"marker\":{\"symbol\":\"square\"}},{\"visible\":false}]}}}}");
    g_assert_nonnull(overridden);
    g_autoptr(IocMesh) cycled = decode(TEMPLATE(LINES "," XYZ "},{" GRID "},{" MARKERS "," XYZ "},{" LINES "," XYZ,
        "\"data\":{\"scatter3d\":[{\"marker\":{\"symbol\":\"square\"}},{\"line\":{\"dash\":\"dot\"}}]}"));
    g_assert_nonnull(cycled);
    g_autoptr(IocMesh) camera = decode("{\"data\":[{" MESH "}],\"layout\":{\"scene\":{\"camera\":{\"up\":{\"y\":0}}},"
        "\"template\":{\"layout\":{\"scene\":{\"camera\":{\"up\":{\"y\":1}}}}}}}");
    g_assert_nonnull(camera);
    const char *bad[] = {
        "{\"data\":[{" MESH "}],\"layout\":{\"scene\":{\"camera\":{\"up\":{\"z\":1}}},"
            "\"template\":{\"layout\":{\"scene\":{\"camera\":{\"up\":{\"y\":1}}}}}}}",
        "{\"data\":[{" MARKERS "," XYZ ",\"marker\":{\"color\":[1,2,3],\"coloraxis\":\"coloraxis\"}}],"
            "\"layout\":{\"coloraxis\":{" BW "},\"template\":{\"layout\":{\"coloraxis\":{\"reversescale\":true}}}}}",
        TEMPLATE(GRID, "\"layout\":{\"scene\":{\"xaxis\":{\"type\":\"log\"}}}"),
        TEMPLATE(MESH, "\"layout\":{\"scene1\":{\"yaxis\":{\"range\":[1,2]}}}"),
        TEMPLATE(GRID, "\"layout\":{\"scene\":{\"camera\":{\"up\":{\"y\":1}}}}"),
        TEMPLATE(MESH, "\"data\":{\"mesh3d\":[{\"opacity\":0.5}]}"),
        TEMPLATE(GRID ",\"opacity\":null", "\"data\":{\"surface\":[{\"opacity\":0}]}"),
        TEMPLATE(GRID, "\"data\":{\"surface\":[{\"hidesurface\":true}]}"),
        TEMPLATE(GRID, "\"data\":{\"surface\":[{\"colorscale\":[[0,\"red\"],[1,\"rgba(1,2,3,0.5)\"]]}]}"),
        TEMPLATE(MARKERS "," XYZ ",\"marker\":{\"size\":4}", "\"data\":{\"scatter3d\":[{\"marker\":{\"symbol\":\"square\"}}]}"),
        TEMPLATE(BOTH "," XYZ, "\"data\":{\"scatter3d\":[{\"marker\":{\"opacity\":0.5}}]}"),
        TEMPLATE(LINES "," XYZ, "\"data\":{\"scatter3d\":[{\"line\":{\"dash\":\"dot\"}}]}"),
        TEMPLATE(MARKERS "," XYZ "},{" MESH "},{" LINES "," XYZ, "\"data\":{\"scatter3d\":[{},{\"visible\":false}]}"),
        TEMPLATE(LINES "," XYZ "},{" MARKERS "," XYZ "},{" BOTH "," XYZ,
                 "\"data\":{\"scatter3d\":[{\"marker\":{\"symbol\":\"square\"}},{}]}"),
        TEMPLATE(MESH, "\"data\":{\"mesh3d\":{\"visible\":false}}"),
        TEMPLATE(GRID, "\"layout\":{\"scene\":{},\"scene\":{\"xaxis\":{\"type\":\"log\"}}}")
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++)
        reject(bad[i]);
}

static void invalid_presentation(void)
{
    const char *bad[] = {
        "\"bgcolor\":\"rgba(1,2,3,0.5)\"", "\"bgcolor\":true", "\"aspectmode\":\"manual\"",
        "\"aspectratio\":{\"x\":1,\"y\":0,\"z\":2}", "\"aspectmode\":\"square\"", "\"camera\":[]",
        "\"camera\":{\"projection\":{\"type\":\"stereo\"}}", "\"camera\":{\"up\":{\"y\":1}}",
        "\"camera\":{\"eye\":{\"x\":0,\"y\":0,\"z\":0}}", "\"camera\":{\"center\":{\"x\":1}}",
        "\"xaxis\":{\"range\":[0,1]}", "\"zaxis\":{\"range\":[10,0]}", "\"xaxis\":{\"visible\":0}",
        "\"xaxis\":{\"visible\":true,\"visible\":false}", "\"xaxis\":{\"tickvals\":[1],\"ticktext\":[]}",
        "\"yaxis\":{\"tickmode\":\"array\"}", "\"zaxis\":{\"tickvals\":[true]}",
        "\"zaxis\":{\"title\":\"A\\u0000B\"}", "\"zaxis\":{\"title\":{\"text\":\"A\\nB\"}}",
        "\"annotations\":[{}]", "\"annotations\":null", "\"camera\":{\"projection\":{\"invalid\":0}}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *json = g_strdup_printf(SCENE("%s"), bad[i]);
        reject(json);
    }
    reject("{\"data\":[{" GRID "}],\"layout\":{\"meta\":{\"sceneBox\":\"false\"}}}");
    reject("{\"data\":[{" MESH "},{" LINES ",\"x\":[0,3],\"y\":[0,0],\"z\":[0,0]}],"
           "\"layout\":{\"scene\":{\"xaxis\":{\"range\":[0,2]}}}}");
    g_autofree char *title = g_strnfill(129, 'a');
    g_autofree char *long_title = g_strdup_printf(SCENE("\"xaxis\":{\"title\":\"%s\"}"), title);
    reject(long_title);
    g_autoptr(GString) values = g_string_new("1");
    for (guint i = 1; i < 64; i++)
        g_string_append(values, ",1");
    g_autofree char *at = g_strdup_printf(SCENE("\"xaxis\":{\"tickvals\":[%s]}"), values->str);
    g_autoptr(IocMesh) full = decode(at);
    g_assert_nonnull(full);
    g_assert_cmpuint(full->scene.axes[0].n_ticks, ==, 64);
    g_autofree char *over = g_strdup_printf(SCENE("\"xaxis\":{\"tickvals\":[%s,1]}"), values->str);
    reject(over);
}

static void invalid_figures(void)
{
    const char *cases[] = {
        "null", "[]", "{}", "{\"data\":[]}", "{\"data\":[null]}", FIGURE("\"type\":\"scatter3d\"," XYZ),
        OVERLAY(GRID ",\"opacity\":0.5"), "{\"data\":[{" MESH "}],\"frames\":[{}]}",
        OVERLAY("\"type\":\"mesh3d\"," XYZ ",\"i\":[0],\"j\":[1],\"k\":[3]"),
        OVERLAY("\"type\":\"mesh3d\"," XYZ ",\"i\":[0],\"j\":[1],\"k\":[1]"),
        "{\"data\":[{" MESH "}],\"layout\":{\"scene2\":{\"camera\":{}}}}",
        "{\"data\":[{" GRID "}],\"layout\":{\"scene\":{\"xaxis\":{\"type\":\"log\"}}}}",
        "{\"data\":[{" MESH "}],\"layout\":{\"scene\":{\"zaxis\":{\"type\":\"date\"}}}}",
        "{\"data\":[{" MESH "}],\"layout\":{\"yaxis\":{\"type\":\"category\"}}}",
        "{\"data\":[{" GRID "}],\"post_script\":\"alert(1)\"}",
        FIGURE(MESH ",\"scene\":\"scene2\""), FIGURE(MESH ",\"visible\":false"),
        FIGURE(MESH ",\"xaxis\":\"x2\""), FIGURE(GRID ",\"zaxis\":\"y\""),
        FIGURE(GRID ",\"visible\":\"legendonly\""), FIGURE(GRID ",\"hidesurface\":true"),
        FIGURE(GRID ",\"connectgaps\":true"), FIGURE(GRID ",\"transpose\":true"),
        FIGURE(MESH ",\"opacity\":0.99"), FIGURE(GRID ",\"opacity\":\"1\""),
        FIGURE(MESH ",\"opacity\":1,\"opacity\":0"), FIGURE(MESH ",\"intensity\":[1,2]"),
        FIGURE(MESH ",\"intensity\":[1,null,3]"), FIGURE(MESH ",\"intensity\":[1,2,3],\"intensitymode\":\"bad\""),
        FIGURE(MESH ",\"facecolor\":[\"#ff0000\",\"#00ff00\"]"), FIGURE(MESH ",\"vertexcolor\":[]"),
        FIGURE(MESH ",\"facecolor\":[\"red\"],\"intensity\":[0,1,2]"), FIGURE(MESH ",\"vertexcolor\":[\"red\",\"blue\"]"),
        OVERLAY(MESH ",\"facecolor\":[\"rgba(255,0,0,0.9)\"]"), FIGURE(MESH ",\"vertexcolor\":[1,2,3]"),
        FIGURE(MESH ",\"vertexcolor\":[\"#ffffff\",\"rgba(1,2,3,0)\",\"#000000\"]"),
        FIGURE(GRID ",\"surfacecolor\":[[1,2,3],[4,5,null]]"), FIGURE(GRID ",\"surfacecolor\":[[1,2],[3,4],[5,6]]"),
        FIGURE(GRID ",\"surfacecolor\":[[1,2],[3,4]]"), FIGURE(GRID ",\"opacityscale\":\"max\""),
        FIGURE(GRID ",\"reversescale\":true"), FIGURE(GRID ",\"coloraxis\":\"coloraxis\""),
        FIGURE(GRID ",\"contours\":{\"z\":{\"show\":true}}"), FIGURE(MESH ",\"transforms\":[{}]")
    };
    g_assert_null(ioc_mesh_decode(NULL));
    ioc_mesh_free(NULL);
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++)
        reject(cases[i]);
}

static void invalid_geometry(void)
{
    const char *cases[] = {
        FIGURE("\"type\":\"mesh3d\"," XYZ ",\"alphahull\":0"), FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":[0],\"j\":[1]"),
        FIGURE("\"type\":\"mesh3d\"," IJK ",\"x\":[0,1],\"y\":[0,0,1],\"z\":[0,0,0]"),
        FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":[0,0],\"j\":[1],\"k\":[2]"),
        FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":[],\"j\":[],\"k\":[]"),
        FIGURE("\"type\":\"surface\",\"z\":[1,2,3]"), FIGURE("\"type\":\"surface\",\"z\":[[0,1]]"),
        FIGURE("\"type\":\"surface\",\"z\":[[1],[2]]"), FIGURE("\"type\":\"surface\",\"z\":[[1,2],[3]]"),
        FIGURE("\"type\":\"surface\",\"z\":[[1,2],[null,4]]"), FIGURE("\"type\":\"surface\",\"z\":[[1,2],[\"3\",4]]"),
        FIGURE(GRID ",\"x\":[0,2]"), FIGURE(GRID ",\"x\":[0,1,1]"), FIGURE(GRID ",\"y\":[2,1]"),
        FIGURE(GRID ",\"x\":null"), FIGURE(GRID ",\"x\":[[1,2,3],[4,5,6]]")
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++)
        reject(cases[i]);
    const char *indices[] = {
        "[-1]", "[3]", "[4294967296]", "[18446744073709551616]", "[0.5]", "[0.0]", "[0e0]", "[false]", "[null]",
        TYPED("f4", "AAAAAA=="), TYPED("f8", "AAAAAAAAAAA="), TYPED("i1", "/w=="), TYPED("u4", "/////w==")
    };
    for (guint i = 0; i < G_N_ELEMENTS(indices); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":%s,\"j\":[1],\"k\":[2]"), indices[i]);
        reject(json);
    }
    const char overflow[] = FIGURE(GRID ",\"x\":[0,1,1e400]");
    g_autoptr(yyjson_doc) raw = yyjson_read(overflow, strlen(overflow), YYJSON_READ_NUMBER_AS_RAW);
    g_assert_nonnull(raw);
    g_assert_null(ioc_mesh_decode(yyjson_doc_get_root(raw)));
}

static void invalid_typed(void)
{
    const char *arrays[] = {
        TYPED("u8", "AAEC"), TYPED(">i2", "AAABAAIA"), TYPED("u1", "AAE="), TYPED("u1", "AAECAw=="),
        TYPED("f4", "AAAAAAAAwH8AAAAA"), TYPED("f8", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAPB/"),
        TYPED("u1", "AAE"), TYPED("u1", "A AE C"), TYPED("u1", "AAEC!!!!"), TYPED("u1", "AAEC\\u0000"),
        TYPED("u1", "A=EC"), TYPED("u1", "A==="), TYPED("i2", "AAABAAI="),
        "{\"dtype\":\"i1\",\"bdata\":\"AAEC\",\"shape\":\"1,3\"}", "{\"dtype\":\"u1\",\"bdata\":\"AAEC\",\"shape\":\"4\"}",
        "{\"dtype\":\"u1\",\"bdata\":\"AAEC\",\"order\":\"F\"}", "{\"dtype\":\"u1\",\"bdata\":42}"
    };
    for (guint i = 0; i < G_N_ELEMENTS(arrays); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE(GRID ",\"x\":%s"), arrays[i]);
        reject(json);
    }
    const char *bad_padding[] = { "AB==", "AA=A", "AA==AAAA", "AA== ", "AA==\\u0000", "A!AA" };
    for (guint i = 0; i < G_N_ELEMENTS(bad_padding); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":" TYPED("u1", "%s") ",\"j\":[1],\"k\":[2]"), bad_padding[i]);
        reject(json);
    }
    reject(FIGURE("\"type\":\"surface\",\"z\":" TYPED("u1", "AAECAwQF")));
    const char *shapes[] = { "2", "2,2", "2,4", "3,2,1", "0,3", "1,6", "-2,3", "2,+3", "2,3x", "2,3\\u0000",
                             "4294967298,3", "18446744073709551618,3", "131072,131072" };
    for (guint i = 0; i < G_N_ELEMENTS(shapes); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE("\"type\":\"surface\",\"z\":{\"dtype\":\"u1\",\"bdata\":\"AAECAwQF\",\"shape\":\"%s\"}"), shapes[i]);
        reject(json);
    }
}

static void invalid_colors(void)
{
    const char *colors[] = { "not-a-color", "#abc", "#112233ff", "#11xy33", "#112233\\u0000", "rgb(256,0,0)",
                             "rgb(-1,0,0)", "rgb(1.5,2,3)", "rgba(1,2,3,0.5)", "rgba(1,2,3,1.01)",
                             "rgb(1,2,3);alert(1)", "rgba(1,2,3)", "rgb(1,2,3,1)" };
    for (guint i = 0; i < G_N_ELEMENTS(colors); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE(MESH ",\"color\":\"%s\""), colors[i]);
        reject(json);
    }
    const char *styles[] = {
        "\"colorscale\":[[0,\"#000000\"],[1,\"rgb(0,1,256)\"]]",
        "\"colorscale\":\"Viridis\"", "\"colorscale\":[]", "\"colorscale\":[[0,\"#000000\"],[1,\"invalid\"]]",
        "\"colorscale\":[[0,\"#000000\"],[1,\"rgba(1,2,3,0)\"]]", "\"colorscale\":[[0,\"#000000\"],[1,\"#ffffff\",1]]",
        "\"colorscale\":[[0.1,\"#000000\"],[1,\"#ffffff\"]]", "\"colorscale\":[[0,\"#000000\"],[0.8,\"#ffffff\"]]",
        "\"colorscale\":[[0,\"#000000\"],[0.7,\"#123456\"],[0.6,\"#abcdef\"],[1,\"#ffffff\"]]",
        "\"colorscale\":[[0,\"black\"],[0.5,\"red\"],[0.500000001,\"blue\"],[1,\"white\"]]",
        "\"colorscale\":[[0,\"black\"],[1e-40,\"red\"],[1,\"white\"]]",
        "\"cmin\":0", "\"zmin\":2,\"zmax\":1", "\"zmin\":2,\"zmax\":2", "\"cmin\":0,\"cmax\":\"1\"", "\"cmin\":0,\"zmax\":2", "\"cmid\":0"
    };
    for (guint i = 0; i < G_N_ELEMENTS(styles); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE(GRID ",%s"), styles[i]);
        reject(json);
    }
}

static void solid_limits(gboolean pair)
{
    for (guint extra = 0; extra <= 1; extra++) {
        /* A preceding GRID supplies six vertices; a preceding MESH supplies one face. */
        guint vertices = 131072 + extra - (pair ? 6 : 0), faces = 262144 + extra - pair;
        const char *shape = pair ? (extra ? "3,43689" : "2,65533") : (extra ? "3,43691" : "256,512");
        g_autofree guint8 *buf = g_malloc0(faces);
        g_autofree char *z = g_base64_encode(buf, vertices);
        g_autofree char *grid = g_strdup_printf(FIGURE("%s\"type\":\"surface\",\"z\":{\"dtype\":\"u1\",\"shape\":\"%s\",\"bdata\":\"%s\"}"),
                                                pair ? GRID "},{" : "", shape, z);
        g_autofree char *i = g_base64_encode(buf, faces);
        memset(buf, 1, faces);
        g_autofree char *j = g_base64_encode(buf, faces);
        memset(buf, 2, faces);
        g_autofree char *k = g_base64_encode(buf, faces);
        g_autofree char *triangles = g_strdup_printf(FIGURE("%s\"type\":\"mesh3d\"," XYZ ",\"i\":" TYPED("u1", "%s")
            ",\"j\":" TYPED("u1", "%s") ",\"k\":" TYPED("u1", "%s")), pair ? MESH "},{" : "", i, j, k);
        if (extra) {
            reject(grid);
            reject(triangles);
        } else {
            g_autoptr(IocMesh) a = decode(grid);
            g_autoptr(IocMesh) b = decode(triangles);
            g_assert_nonnull(a);
            g_assert_nonnull(b);
            g_assert_cmpuint(a->n_vertices, ==, 131072);
            g_assert_cmpuint(a->n_indices, ==, 6 * (pair ? 65532 + 2 : 255 * 511));
            g_assert_cmpuint(b->n_indices, ==, 3 * 262144);
        }
    }
}

static void limits(void)
{
    solid_limits(FALSE);
    solid_limits(TRUE);
    for (guint extra = 0; extra <= 1; extra++) {
        g_autoptr(GString) scale = g_string_new("{\"data\":[{" GRID ",\"colorscale\":[");
        for (guint p = 0; p < 255 + extra; p++)
            g_string_append(scale, "[0,\"#112233\"],");
        g_string_append(scale, "[1,\"#ffffff\"]]}]}");
        if (extra)
            reject(scale->str);
        else {
            g_autoptr(IocMesh) mesh = decode(scale->str);
            g_assert_nonnull(mesh);
            g_assert_cmpuint(mesh->n_draws, ==, 1);
            g_assert_cmpuint(mesh->draws->n_stops, ==, 256);
        }
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/mesh/fixture", fixture);
    g_test_add_func("/mesh/typed", typed);
    g_test_add_func("/mesh/normalization", normalization);
    g_test_add_func("/mesh/degeneracy", degeneracy);
    g_test_add_func("/mesh/mesh-color", mesh_color);
    g_test_add_func("/mesh/surface-color", surface_color);
    g_test_add_func("/mesh/mixed", mixed);
    g_test_add_func("/mesh/scalar-colors", scalar_colors);
    g_test_add_func("/mesh/scalar-runs", scalar_runs);
    g_test_add_func("/mesh/scatter", scatter);
    g_test_add_func("/mesh/combined", combined);
    g_test_add_func("/mesh/invalid/markers", invalid_markers);
    g_test_add_func("/mesh/overlays", overlays);
    g_test_add_func("/mesh/overlay-limits", overlay_limits);
    g_test_add_func("/mesh/marker-area", marker_area);
    g_test_add_func("/mesh/collapsed-paths", collapsed_paths);
    g_test_add_func("/mesh/invalid/overlays", invalid_overlays);
    g_test_add_func("/mesh/presentation", presentation);
    g_test_add_func("/mesh/templates", templates);
    g_test_add_func("/mesh/invalid/presentation", invalid_presentation);
    g_test_add_func("/mesh/invalid/figures", invalid_figures);
    g_test_add_func("/mesh/invalid/geometry", invalid_geometry);
    g_test_add_func("/mesh/invalid/typed", invalid_typed);
    g_test_add_func("/mesh/invalid/colors", invalid_colors);
    g_test_add_func("/mesh/limits", limits);
    return g_test_run();
}
