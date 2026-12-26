#include "mesh.h"
#include "nbjson.h"

#include <math.h>
#include <string.h>

#define XYZ "\"x\":[0,2,0],\"y\":[0,0,1],\"z\":[0,0,0]"
#define IJK "\"i\":[0],\"j\":[1],\"k\":[2]"
#define MESH "\"type\":\"mesh3d\"," XYZ "," IJK
#define GRID "\"type\":\"surface\",\"z\":[[0,1,2],[3,4,5]]"
#define LINES "\"type\":\"scatter3d\",\"mode\":\"lines\""
#define OVERLAY(line) "{\"data\":[{" MESH "},{" line "}]}"
#define FIGURE(trace) "{\"data\":[{" trace "}]}"
#define TYPED(type, data) "{\"dtype\":\"" type "\",\"bdata\":\"" data "\"}"

static void check_mesh(const IocMesh *mesh)
{
    g_assert_nonnull(mesh);
    g_assert_cmpuint(mesh->n_vertices, >=, 3);
    g_assert_cmpuint(mesh->n_indices, >=, 3);
    g_assert_cmpuint(mesh->n_indices % 3, ==, 0);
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
    /* The full frame fits the unit sphere even if the mesh never reaches a corner. */
    g_assert_cmpfloat(max_radius, >, 0);
    const IocAxis *axes = mesh->scene.axes;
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
        g_assert_cmpuint(a->n_segments, ==, b->n_segments);
        if (a->n_segments)
            g_assert_cmpmem(a->segments, a->n_segments * sizeof *a->segments,
                            b->segments, b->n_segments * sizeof *b->segments);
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
    g_autoptr(IocMesh) mesh = decode(FIGURE(
        "\"type\":\"mesh3d\",\"x\":[0,1,2,0,1e-12],\"y\":[0,0,0,1,0],\"z\":[0,0,0,0,0],"
        "\"i\":[1,0,0,0,3],\"j\":[1,1,2,4,1],\"k\":[2,2,3,3,0]"));
    g_assert_nonnull(mesh);
    const guint32 faces[] = { 0, 2, 3, 3, 1, 0 };
    g_assert_cmpmem(mesh->indices, mesh->n_indices * sizeof(guint32), faces, sizeof faces);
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
    rgb(mesh, 0, 0, 0, 0);
    rgb(mesh, 1, 0, 0, 0);
    rgb(mesh, 2, .5, 0, 0);
    rgb(mesh, 3, 1, 0, 0);
    rgb(mesh, 4, 1, .5, .5);
    rgb(mesh, 5, 1, 1, 1);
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
    rgb(grid, 5, 1, .84, .25);

    g_autoptr(IocMesh) repeated = decode(OVERLAY(LINES ",\"x\":[0,0,1,null,null,1,0],"
        "\"y\":[0,0,0,0,0,1,1],\"z\":[0,0,0,0,0,0,0]"));
    g_assert_nonnull(repeated);
    g_assert_cmpuint(repeated->n_segments, ==, 2);
}

static void invalid_overlays(void)
{
    const char *cases[] = {
        FIGURE(LINES "," XYZ), OVERLAY("\"type\":\"scatter3d\",\"mode\":\"lines+markers\"," XYZ),
        OVERLAY(LINES "," XYZ ",\"marker\":{}"), OVERLAY(LINES "," XYZ ",\"connectgaps\":true"),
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
                          "{\"colorscale\":[]}", "{\"color\":\"url(file)\"}", "{\"dash\":\"dash\"}" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autofree char *json = g_strdup_printf(OVERLAY(LINES "," XYZ ",\"line\":%s"), bad[i]);
        reject(json);
    }
}

static void overlay_limits(void)
{
    g_autoptr(GString) traces = g_string_new("{\"data\":[{" MESH "}");
    for (guint i = 0; i < 32; i++)
        g_string_append(traces, ",{" LINES "," XYZ "}");
    g_autofree char *at = g_strconcat(traces->str, "]}", NULL);
    g_autoptr(IocMesh) many = decode(at);
    g_assert_nonnull(many);
    g_assert_cmpuint(many->n_segments, ==, 64);
    g_string_append(traces, ",{" LINES "," XYZ "}]}");
    reject(traces->str);

    g_autofree guint8 *buf = g_new(guint8, 65536);
    for (guint i = 0; i < 65536; i++)
        buf[i] = i % 2;
    g_autofree char *v = g_base64_encode(buf, 65536);
    g_autofree char *big = g_strdup_printf("{\"data\":[{" GRID "},{" LINES ",\"x\":" TYPED("u1", "%s")
        ",\"y\":" TYPED("u1", "%s") ",\"z\":" TYPED("u1", "%s") "}", v, v, v);
    g_autofree char *limit = g_strconcat(big, "]}", NULL);
    g_autoptr(IocMesh) full = decode(limit);
    g_assert_nonnull(full);
    g_assert_cmpuint(full->n_segments, ==, 65535);
    g_autofree char *over = g_strconcat(big, ",{" LINES "," XYZ "}]}", NULL);
    reject(over);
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
        "{\"data\":[{" MESH "},{" GRID "}]}", "{\"data\":[{" MESH "}],\"frames\":[{}]}",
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
        FIGURE(MESH ",\"opacity\":1,\"opacity\":0"), FIGURE(MESH ",\"intensity\":[1,2,3]"),
        FIGURE(MESH ",\"facecolor\":[\"#ff0000\"]"), FIGURE(MESH ",\"vertexcolor\":[]"),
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
    const char *colors[] = { "red", "#abc", "#112233ff", "#11xy33", "#112233\\u0000", "rgb(256,0,0)",
                             "rgb(-1,0,0)", "rgb(1.5,2,3)", "rgba(1,2,3,0.5)", "rgba(1,2,3,1.01)",
                             "rgb(1,2,3);alert(1)", "rgba(1,2,3)", "rgb(1,2,3,1)" };
    for (guint i = 0; i < G_N_ELEMENTS(colors); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE(MESH ",\"color\":\"%s\""), colors[i]);
        reject(json);
    }
    const char *styles[] = {
        "\"colorscale\":[[0,\"#000000\"],[1,\"rgb(0,1,256)\"]]",
        "\"colorscale\":\"Viridis\"", "\"colorscale\":[]", "\"colorscale\":[[0,\"#000000\"],[1,\"red\"]]",
        "\"colorscale\":[[0,\"#000000\"],[1,\"rgba(1,2,3,0)\"]]", "\"colorscale\":[[0,\"#000000\"],[1,\"#ffffff\",1]]",
        "\"colorscale\":[[0.1,\"#000000\"],[1,\"#ffffff\"]]", "\"colorscale\":[[0,\"#000000\"],[0.8,\"#ffffff\"]]",
        "\"colorscale\":[[0,\"#000000\"],[0.7,\"#123456\"],[0.6,\"#abcdef\"],[1,\"#ffffff\"]]",
        "\"cmin\":0", "\"zmin\":2,\"zmax\":1", "\"cmin\":0,\"cmax\":\"1\"", "\"cmin\":0,\"zmax\":2", "\"cmid\":0"
    };
    for (guint i = 0; i < G_N_ELEMENTS(styles); i++) {
        g_autofree char *json = g_strdup_printf(FIGURE(GRID ",%s"), styles[i]);
        reject(json);
    }
}

static void limits(void)
{
    for (guint extra = 0; extra <= 1; extra++) {
        guint vertices = 131072 + extra, faces = 262144 + extra;
        g_autofree guint8 *buf = g_malloc0(faces);
        g_autofree char *z = g_base64_encode(buf, vertices);
        g_autofree char *grid = g_strdup_printf(FIGURE("\"type\":\"surface\",\"z\":{\"dtype\":\"u1\",\"shape\":\"%s\",\"bdata\":\"%s\"}"),
                                                extra ? "3,43691" : "256,512", z);
        g_autofree char *i = g_base64_encode(buf, faces);
        memset(buf, 1, faces);
        g_autofree char *j = g_base64_encode(buf, faces);
        memset(buf, 2, faces);
        g_autofree char *k = g_base64_encode(buf, faces);
        g_autofree char *triangles = g_strdup_printf(FIGURE("\"type\":\"mesh3d\"," XYZ ",\"i\":" TYPED("u1", "%s")
                                                            ",\"j\":" TYPED("u1", "%s") ",\"k\":" TYPED("u1", "%s")), i, j, k);
        g_autoptr(GString) scale = g_string_new("{\"data\":[{" GRID ",\"colorscale\":[");
        for (guint p = 0; p < 255 + extra; p++)
            g_string_append(scale, "[0,\"#112233\"],");
        g_string_append(scale, "[1,\"#ffffff\"]]}]}");
        if (extra) {
            reject(grid);
            reject(triangles);
            reject(scale->str);
        } else {
            g_autoptr(IocMesh) a = decode(grid);
            g_autoptr(IocMesh) b = decode(triangles);
            g_autoptr(IocMesh) c = decode(scale->str);
            g_assert_nonnull(a);
            g_assert_nonnull(b);
            g_assert_nonnull(c);
            g_assert_cmpuint(a->n_vertices, ==, vertices);
            g_assert_cmpuint(a->n_indices, ==, 6 * 255 * 511);
            g_assert_cmpuint(b->n_indices, ==, 3 * faces);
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
    g_test_add_func("/mesh/overlays", overlays);
    g_test_add_func("/mesh/overlay-limits", overlay_limits);
    g_test_add_func("/mesh/invalid/overlays", invalid_overlays);
    g_test_add_func("/mesh/presentation", presentation);
    g_test_add_func("/mesh/invalid/presentation", invalid_presentation);
    g_test_add_func("/mesh/invalid/figures", invalid_figures);
    g_test_add_func("/mesh/invalid/geometry", invalid_geometry);
    g_test_add_func("/mesh/invalid/typed", invalid_typed);
    g_test_add_func("/mesh/invalid/colors", invalid_colors);
    g_test_add_func("/mesh/limits", limits);
    return g_test_run();
}
