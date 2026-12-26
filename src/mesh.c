#include "mesh.h"

#include <math.h>
#include <string.h>

#define MAX_VERTICES 131072u
#define MAX_TRIANGLES 262144u
#define MAX_STOPS 256u
#define MAX_LINES 32u
#define MAX_SAMPLES 65536u

typedef double Point[3];
typedef struct {
    double t;
    float rgb[3];
} Stop;

void ioc_mesh_free(IocMesh *mesh)
{
    if (!mesh)
        return;
    g_free(mesh->vertices);
    g_free(mesh->indices);
    g_free(mesh->segments);
    g_free(mesh);
}

/* Notebook values can retain raw number tokens. Use the same conversion and
 * integer/real distinction as a fresh yyjson_read of the isolated figure. */
static gboolean number(yyjson_val *value, gboolean integer, double *out)
{
    yyjson_val parsed;
    const char *raw = yyjson_get_raw(value);
    if (raw) {
        if (yyjson_read_number(raw, &parsed, 0, NULL, NULL) != raw + yyjson_get_len(value))
            return FALSE;
        value = &parsed;
    }
    if (!yyjson_is_num(value) || (integer && !yyjson_is_int(value)))
        return FALSE;
    *out = yyjson_get_num(value);
    return isfinite(*out);
}

static const char *string(yyjson_val *value)
{
    const char *s = yyjson_get_str(value);
    return s && !memchr(s, 0, yyjson_get_len(value)) ? s : NULL;
}

static void spaces(const char **p)
{
    while (g_ascii_isspace(**p))
        (*p)++;
}

static gboolean decimal(const char **p, guint limit, guint *out)
{
    spaces(p);
    if (!g_ascii_isdigit(**p))
        return FALSE;
    guint n = 0;
    while (g_ascii_isdigit(**p)) {
        guint digit = *(*p)++ - '0';
        if (n > (limit - digit) / 10)
            return FALSE;
        n = 10 * n + digit;
    }
    spaces(p);
    *out = n;
    return TRUE;
}

static gsize base64_size(yyjson_val *data, gsize limit)
{
    /* GLib's decoder alone accepts stray characters and noncanonical padding. */
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *s = yyjson_get_str(data);
    gsize len = yyjson_get_len(data);
    if (!s || !len || len % 4 || len > 4 * ((limit + 2) / 3))
        return 0;
    gsize body = strspn(s, alphabet);
    gsize pad = len - body;
    if (pad > 2 || (pad && s[body] != '=') || (pad == 2 && s[body + 1] != '='))
        return 0;
    guint last = strchr(alphabet, s[body - 1]) - alphabet;
    if (last & ((1u << (2 * pad)) - 1))
        return 0;
    return len / 4 * 3 - pad;
}

static double unpack(const guint8 *p, char kind, guint size)
{
    /* Plotly binary data is little endian and need not be aligned. */
    if (size == 1)
        return kind == 'i' ? (gint8)*p : *p;
    if (size == 2) {
        guint16 bits;
        memcpy(&bits, p, sizeof bits);
        bits = GUINT16_FROM_LE(bits);
        return kind == 'i' ? (gint16)bits : bits;
    }
    if (size == 4) {
        guint32 bits;
        memcpy(&bits, p, sizeof bits);
        bits = GUINT32_FROM_LE(bits);
        if (kind == 'i')
            return (gint32)bits;
        if (kind == 'u')
            return bits;
        float f;
        memcpy(&f, &bits, sizeof f);
        return f;
    }
    guint64 bits;
    memcpy(&bits, p, sizeof bits);
    bits = GUINT64_FROM_LE(bits);
    double d;
    memcpy(&d, &bits, sizeof d);
    return d;
}

static gboolean typed_shape(yyjson_val *shape, guint count, guint *width, guint *height)
{
    guint rows = 1, cols = count;
    if (shape) {
        const char *s = string(shape);
        if (!s || (height && (!decimal(&s, MAX_VERTICES, &rows) || *s++ != ',')) ||
            !decimal(&s, MAX_TRIANGLES, &cols) || *s)
            return FALSE;
    }
    if (height && (rows < 2 || cols < 2))
        return FALSE;
    if (!cols || cols > count / rows || rows * cols != count || (*width && *width != cols))
        return FALSE;
    *width = cols;
    if (height)
        *height = rows;
    return TRUE;
}

typedef enum { COORDINATE, INDEX, LINE } Column;

static double *typed_array(yyjson_val *value, Column kind, guint *width, guint *height)
{
    yyjson_val *dtype = yyjson_obj_get(value, "dtype");
    yyjson_val *data = yyjson_obj_get(value, "bdata");
    yyjson_val *shape = yyjson_obj_get(value, "shape");
    const char *type = string(dtype);
    if (yyjson_obj_size(value) != (shape ? 3u : 2u) || !type || yyjson_get_len(dtype) != 2)
        return NULL;
    guint size = type[1] - '0';
    if (type[0] == 'f') {
        if (kind == INDEX || (size != 4 && size != 8))
            return NULL;
    } else if ((type[0] != 'i' && type[0] != 'u') || (size != 1 && size != 2 && size != 4)) {
        return NULL;
    }
    guint limit = kind == INDEX ? MAX_TRIANGLES : MAX_VERTICES;
    gsize bytes = base64_size(data, limit * size);
    if (!bytes || bytes % size || bytes / size > limit || !typed_shape(shape, bytes / size, width, height))
        return NULL;
    gsize decoded;
    g_autofree guint8 *buf = g_base64_decode(yyjson_get_str(data), &decoded);
    if (!buf || decoded != bytes)
        return NULL;
    g_autofree double *a = g_new(double, bytes / size);
    for (guint i = 0; i < bytes / size; i++) {
        a[i] = unpack(buf + i * size, type[0], size);
        if (!isfinite(a[i]) && !(kind == LINE && isnan(a[i])))
            return NULL;
    }
    return g_steal_pointer(&a);
}

static gboolean read_row(yyjson_val *row, Column kind, guint width, double *out)
{
    if (yyjson_arr_size(row) != width)
        return FALSE;
    size_t i, n;
    yyjson_val *item;
    yyjson_arr_foreach(row, i, n, item) {
        if (kind == LINE && yyjson_is_null(item))
            out[i] = NAN;
        else if (!number(item, kind == INDEX, &out[i]))
            return FALSE;
    }
    return TRUE;
}

/* A nonzero width requires an exact match. Only surface Z has a height. */
static double *read_array(yyjson_val *value, Column kind, guint *width, guint *height)
{
    if (yyjson_is_obj(value))
        return typed_array(value, kind, width, height);
    guint limit = kind == INDEX ? MAX_TRIANGLES : MAX_VERTICES;
    gsize rows = height ? yyjson_arr_size(value) : 1;
    gsize cols = yyjson_arr_size(height ? yyjson_arr_get_first(value) : value);
    if (!rows || !cols || cols > limit / rows || (*width && *width != cols) ||
        (height && (rows < 2 || cols < 2)))
        return NULL;
    g_autofree double *a = g_new(double, rows * cols);
    if (height) {
        size_t i, n;
        yyjson_val *row;
        yyjson_arr_foreach(value, i, n, row) {
            if (!read_row(row, kind, cols, a + i * cols))
                return NULL;
        }
        *height = rows;
    } else if (!read_row(value, kind, cols, a)) {
        return NULL;
    }
    *width = cols;
    return g_steal_pointer(&a);
}

static double *axis(yyjson_val *value, guint length, gboolean grid)
{
    if (grid && !value) {
        double *a = g_new(double, length);
        for (guint i = 0; i < length; i++)
            a[i] = i;
        return a;
    }
    g_autofree double *a = read_array(value, COORDINATE, &length, NULL);
    if (grid && a) {
        for (guint i = 1; i < length; i++) {
            if (a[i] <= a[i - 1])
                return NULL;
        }
    }
    return g_steal_pointer(&a);
}

static gboolean mesh_faces(yyjson_val *trace, IocMesh *mesh)
{
    const char *keys[] = { "i", "j", "k" };
    guint count = 0;
    for (guint j = 0; j < 3; j++) {
        g_autofree double *column = read_array(yyjson_obj_get(trace, keys[j]), INDEX, &count, NULL);
        if (!column)
            return FALSE;
        if (!j) {
            mesh->n_indices = 3 * count;
            mesh->indices = g_new(guint32, mesh->n_indices);
        }
        for (guint i = 0; i < count; i++) {
            if (column[i] < 0 || column[i] >= mesh->n_vertices)
                return FALSE;
            mesh->indices[3 * i + j] = (guint32)column[i];
        }
    }
    return TRUE;
}

static gboolean grid_faces(IocMesh *mesh, guint nx, guint ny)
{
    /* nx * ny was bounded when reading Z. */
    guint count = 2 * (nx - 1) * (ny - 1);
    if (count > MAX_TRIANGLES)
        return FALSE;
    mesh->n_indices = 3 * count;
    mesh->indices = g_new(guint32, mesh->n_indices);
    guint32 *next = mesh->indices;
    for (guint y = 0; y + 1 < ny; y++) {
        for (guint x = 0; x + 1 < nx; x++) {
            guint a = y * nx + x;
            guint32 cell[] = { a, a + 1, a + nx + 1, a, a + nx + 1, a + nx };
            memcpy(next, cell, sizeof cell);
            next += 6;
        }
    }
    return TRUE;
}

static Point *geometry(yyjson_val *trace, gboolean grid, IocMesh *mesh, guint extra)
{
    guint nx = 0, ny = 1;
    g_autofree double *z = read_array(yyjson_obj_get(trace, "z"), COORDINATE, &nx, grid ? &ny : NULL);
    if (!z || nx * ny < 3)
        return NULL;
    g_autofree double *x = axis(yyjson_obj_get(trace, "x"), nx, grid);
    g_autofree double *y = axis(yyjson_obj_get(trace, "y"), grid ? ny : nx, grid);
    if (!x || !y)
        return NULL;
    mesh->n_vertices = nx * ny;
    if (!(grid ? grid_faces(mesh, nx, ny) : mesh_faces(trace, mesh)))
        return NULL;
    Point *points = g_new(Point, mesh->n_vertices + extra);
    for (guint i = 0; i < mesh->n_vertices; i++) {
        points[i][0] = x[grid ? i % nx : i];
        points[i][1] = y[grid ? i / nx : i];
        points[i][2] = z[i];
    }
    return points;
}

static gboolean parse_color(yyjson_val *value, float rgb[3], const float *backdrop)
{
    const char *s = string(value);
    if (!s)
        return FALSE;
    if (*s == '#' && yyjson_get_len(value) == 7) {
        for (guint i = 0; i < 3; i++) {
            int hi = g_ascii_xdigit_value(s[1 + i * 2]);
            int lo = g_ascii_xdigit_value(s[2 + i * 2]);
            if (hi < 0 || lo < 0)
                return FALSE;
            rgb[i] = (hi * 16 + lo) / 255.f;
        }
        return TRUE;
    }
    gboolean alpha = g_str_has_prefix(s, "rgba(");
    if (!alpha && !g_str_has_prefix(s, "rgb("))
        return FALSE;
    s += alpha ? 5 : 4;
    for (guint i = 0; i < 3; i++) {
        guint channel;
        if ((i && *s++ != ',') || !decimal(&s, 255, &channel))
            return FALSE;
        rgb[i] = channel / 255.f;
    }
    if (alpha) {
        if (*s++ != ',')
            return FALSE;
        spaces(&s);
        const char *start = s;
        if (*s != '1' && *s != '0')
            return FALSE;
        s++;
        if (*s == '.') {
            if (!g_ascii_isdigit(*++s))
                return FALSE;
            while (g_ascii_isdigit(*s)) {
                if ((*start == '1' || !backdrop) && *s != '0')
                    return FALSE;
                s++;
            }
        }
        if (!backdrop && *start != '1')
            return FALSE;
        if (backdrop) {
            double a = g_ascii_strtod(start, NULL);
            for (guint i = 0; i < 3; i++)
                rgb[i] = rgb[i] * a + backdrop[i] * (1 - a);
        }
        spaces(&s);
    }
    return s[0] == ')' && s[1] == 0;
}

static gboolean color(yyjson_val *value, float rgb[3])
{
    return parse_color(value, rgb, NULL);
}

static guint colorscale(yyjson_val *value, Stop stops[MAX_STOPS])
{
    if (!value) {
        stops[0] = (Stop){ 0, { .12f, .24f, .60f } };
        stops[1] = (Stop){ .5, { .10f, .68f, .66f } };
        stops[2] = (Stop){ 1, { 1.f, .84f, .25f } };
        return 3;
    }
    if (yyjson_arr_size(value) < 2 || yyjson_arr_size(value) > MAX_STOPS)
        return 0;
    size_t i, n;
    yyjson_val *pair;
    yyjson_arr_foreach(value, i, n, pair) {
        if (yyjson_arr_size(pair) != 2 || !number(yyjson_arr_get_first(pair), FALSE, &stops[i].t) ||
            (i && stops[i].t < stops[i - 1].t) || !color(yyjson_arr_get_last(pair), stops[i].rgb))
            return 0;
    }
    return stops[0].t == 0 && stops[n - 1].t == 1 ? n : 0;
}

static void interpolate(const Stop *stops, guint n, double t, float rgb[3])
{
    /* Find the last stop at or below t, including repeated stops at a step. */
    guint a = 0, b = n;
    while (b - a > 1) {
        guint mid = (a + b) / 2;
        if (stops[mid].t <= t)
            a = mid;
        else
            b = mid;
    }
    if (b == n) {
        memcpy(rgb, stops[a].rgb, sizeof stops[a].rgb);
        return;
    }
    double f = (t - stops[a].t) / (stops[b].t - stops[a].t);
    for (guint j = 0; j < 3; j++)
        rgb[j] = (1 - f) * stops[a].rgb[j] + f * stops[b].rgb[j];
}

static double fraction(double z, double low, double high)
{
    if (low == high)
        return .5;
    if (z <= low)
        return 0;
    if (z >= high)
        return 1;
    if (low < 0 && high > G_MAXDOUBLE + low)
        return (z * .5 - low * .5) / (high * .5 - low * .5);
    return (z - low) / (high - low);
}

static gboolean paint(yyjson_val *trace, gboolean grid, IocMesh *mesh, const Point *points,
                      double low, double high)
{
    if (!grid) {
        float rgb[] = { .15f, .45f, .85f };
        yyjson_val *value = yyjson_obj_get(trace, "color");
        if (value && !color(value, rgb))
            return FALSE;
        for (guint i = 0; i < mesh->n_vertices; i++)
            memcpy(mesh->vertices[i] + 3, rgb, sizeof rgb);
        return TRUE;
    }
    Stop stops[MAX_STOPS];
    guint n = colorscale(yyjson_obj_get(trace, "colorscale"), stops);
    if (!n)
        return FALSE;
    yyjson_val *min = yyjson_obj_get(trace, "cmin"), *max = yyjson_obj_get(trace, "cmax");
    yyjson_val *zmin = yyjson_obj_get(trace, "zmin"), *zmax = yyjson_obj_get(trace, "zmax");
    if (zmin || zmax) {
        if (min || max)
            return FALSE;
        min = zmin;
        max = zmax;
    }
    if ((min || max) && (!number(min, FALSE, &low) || !number(max, FALSE, &high) || low >= high))
        return FALSE;
    for (guint i = 0; i < mesh->n_vertices; i++)
        interpolate(stops, n, fraction(points[i][2], low, high), mesh->vertices[i] + 3);
    return TRUE;
}

/* During decoding, each contiguous path references a run of binary64 points
 * after the solid's vertices. Gaps never become vertices or affect the fit. */
typedef struct {
    guint first, count;
    float rgb[3], width;
} Path;

static gboolean line_color(yyjson_val *value, float rgb[3])
{
    if (color(value, rgb))
        return TRUE;
    static const struct { const char *name; guint hex; } named[] = {
        { "black", 0 }, { "white", 0xffffff }, { "gray", 0x808080 }, { "grey", 0x808080 },
        { "red", 0xff0000 }, { "green", 0x008000 }, { "blue", 0x0000ff }, { "lime", 0x00ff00 },
        { "cyan", 0x00ffff }, { "magenta", 0xff00ff }, { "yellow", 0xffff00 },
        { "orange", 0xffa500 }, { "purple", 0x800080 }
    };
    const char *name = string(value);
    for (guint i = 0; name && i < G_N_ELEMENTS(named); i++) {
        if (!g_ascii_strcasecmp(name, named[i].name)) {
            for (guint j = 0; j < 3; j++)
                rgb[j] = ((named[i].hex >> (16 - 8 * j)) & 255) / 255.f;
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean line_paths(yyjson_val *trace, GArray *paths, Point *points, guint *used, guint *budget)
{
    yyjson_val *line = yyjson_obj_get(trace, "line");
    yyjson_val *paint = yyjson_obj_get(line, "color"), *width = yyjson_obj_get(line, "width");
    yyjson_val *dash = yyjson_obj_get(line, "dash");
    Path path = { .first = *used, .rgb = { .12f, .12f, .12f }, .width = 2 };
    double w;
    gsize fields = (paint != NULL) + (width != NULL) + (dash != NULL);
    if ((line && (!yyjson_is_obj(line) || yyjson_obj_size(line) != fields)) ||
        (paint && !line_color(paint, path.rgb)) || (dash && !yyjson_equals_str(dash, "solid")) ||
        (width && (!number(width, FALSE, &w) || w <= 0 || w > 32 || (float)w == 0)))
        return FALSE;
    if (width)
        path.width = w;

    guint n = 0;
    g_autofree double *x = read_array(yyjson_obj_get(trace, "x"), LINE, &n, NULL);
    if (!x || n > *budget)
        return FALSE;
    *budget -= n;
    g_autofree double *y = read_array(yyjson_obj_get(trace, "y"), LINE, &n, NULL);
    g_autofree double *z = read_array(yyjson_obj_get(trace, "z"), LINE, &n, NULL);
    if (!y || !z)
        return FALSE;
    guint before = paths->len;
    for (guint i = 0; i <= n; i++) {
        if (i == n || isnan(x[i]) || isnan(y[i]) || isnan(z[i])) {
            if (path.count >= 2) {
                g_array_append_val(paths, path);
                path.first += path.count;
            }
            path.count = 0;
            continue;
        }
        /* Some producers repeat intersections along the same path. */
        double *point = points[path.first + path.count];
        if (path.count) {
            const double *last = points[path.first + path.count - 1];
            if (last[0] == x[i] && last[1] == y[i] && last[2] == z[i])
                continue;
        }
        point[0] = x[i];
        point[1] = y[i];
        point[2] = z[i];
        path.count++;
    }
    *used = path.first;
    return paths->len > before;
}

static void pack_segments(IocMesh *mesh, const Point *points, const GArray *paths, guint count)
{
    mesh->n_segments = count - mesh->n_vertices - paths->len;
    mesh->segments = g_new(IocSegment, mesh->n_segments);
    IocSegment *next = mesh->segments;
    for (guint i = 0; i < paths->len; i++) {
        const Path *path = &g_array_index(paths, Path, i);
        for (guint j = path->first; j + 1 < path->first + path->count; j++, next++) {
            for (guint k = 0; k < 3; k++) {
                next->start[k] = points[j][k];
                next->end[k] = points[j + 1][k];
                next->rgb[k] = path->rgb[k];
            }
            next->width = path->width;
        }
    }
}

static void drop_degenerate(IocMesh *mesh, const Point *points)
{
    guint kept = 0;
    for (guint i = 0; i < mesh->n_indices; i += 3) {
        guint32 a = mesh->indices[i], b = mesh->indices[i + 1], c = mesh->indices[i + 2];
        Point u, v;
        for (guint j = 0; j < 3; j++) {
            u[j] = points[b][j] - points[a][j];
            v[j] = points[c][j] - points[a][j];
        }
        if (u[1] * v[2] == u[2] * v[1] && u[2] * v[0] == u[0] * v[2] && u[0] * v[1] == u[1] * v[0])
            continue;
        mesh->indices[kept++] = a;
        mesh->indices[kept++] = b;
        mesh->indices[kept++] = c;
    }
    mesh->n_indices = kept;
}

static gboolean normalize(IocMesh *mesh, Point *points, guint count, const Point ratios, gboolean automatic)
{
    /* Scale by powers of two before subtracting. Keep per-axis scales for
     * manual proportions, even with subnormals or +/-DBL_MAX on other axes. */
    Point origin, span, half;
    int exponents[3] = { 0 }, largest = G_MININT;
    for (guint j = 0; j < 3; j++) {
        IocAxis *a = &mesh->scene.axes[j];
        if (a->high > a->low) {
            frexp(MAX(fabs(a->low), fabs(a->high)), &exponents[j]);
            largest = MAX(largest, exponents[j]);
        }
        origin[j] = scalbn(a->low, -exponents[j]);
        span[j] = scalbn(a->high, -exponents[j]) - origin[j];
        for (guint i = 0; i < count; i++)
            points[i][j] = span[j] ? scalbn(points[i][j], -exponents[j]) : 0;
    }
    if (largest == G_MININT)
        return FALSE;
    drop_degenerate(mesh, points);
    for (guint j = 0; j < 3; j++)
        half[j] = ratios[j] ? ratios[j] : scalbn(span[j], exponents[j] - largest);
    if (automatic && MAX(MAX(half[0], half[1]), half[2]) > 4 * MIN(MIN(half[0], half[1]), half[2]))
        half[0] = half[1] = half[2] = 1;
    /* Fit the whole frame, not only the most distant sampled vertex. */
    double radius = hypot(hypot(half[0], half[1]), half[2]);
    if (!isfinite(radius) || radius <= 0)
        return FALSE;
    for (guint j = 0; j < 3; j++) {
        double extent = half[j] / radius;
        mesh->scene.axes[j].half = extent;
        for (guint i = 0; i < count; i++) {
            double t = span[j] ? (points[i][j] - origin[j]) / span[j] : .5;
            points[i][j] = (float)((2 * t - 1) * extent);
            if (i < mesh->n_vertices)
                mesh->vertices[i][j] = points[i][j];
        }
    }
    /* A valid f64 triangle can still collapse in the upload buffer. */
    drop_degenerate(mesh, points);
    return mesh->n_indices != 0;
}

/* Average incident unit normals in display coordinates, after aspect scaling.
 * Leave a zero vector at sharp creases or inconsistent winding: the fragment
 * shader uses the triangle normal there. Reuse the worker's point storage. */
static void smooth_normals(IocMesh *mesh, Point *sums)
{
    memset(sums, 0, mesh->n_vertices * sizeof(Point));
    for (guint i = 0; i < mesh->n_indices; i += 3) {
        const guint32 *ids = mesh->indices + i;
        Point u, v;
        for (guint j = 0; j < 3; j++) {
            double origin = mesh->vertices[ids[0]][j];
            u[j] = mesh->vertices[ids[1]][j] - origin;
            v[j] = mesh->vertices[ids[2]][j] - origin;
        }
        Point normal = { u[1]*v[2] - u[2]*v[1], u[2]*v[0] - u[0]*v[2], u[0]*v[1] - u[1]*v[0] };
        double length = hypot(hypot(normal[0], normal[1]), normal[2]);
        for (guint j = 0; j < 3; j++) {
            mesh->vertices[ids[j]][6]++;
            for (guint k = 0; k < 3; k++)
                sums[ids[j]][k] += normal[k] / length;
        }
    }
    for (guint i = 0; i < mesh->n_vertices; i++) {
        double length = hypot(hypot(sums[i][0], sums[i][1]), sums[i][2]);
        double count = mesh->vertices[i][6];
        for (guint j = 0; j < 3; j++)
            mesh->vertices[i][6 + j] = length > .92 * count ? sums[i][j] / length : 0;
    }
}

static gboolean linear_axes(yyjson_val *object)
{
    const char *keys[] = { "xaxis", "yaxis", "zaxis" };
    for (guint i = 0; i < 3; i++) {
        yyjson_val *axis = yyjson_obj_get(object, keys[i]);
        yyjson_val *type = yyjson_obj_get(axis, "type");
        if ((axis && !yyjson_is_obj(axis)) || yyjson_obj_get(axis, "rangebreaks") ||
            (type && !yyjson_equals_str(type, "linear") && !yyjson_equals_str(type, "-")))
            return FALSE;
    }
    return TRUE;
}

/* Scene state is owned by the mesh. No DOM strings cross the worker boundary. */
static gboolean object_ok(yyjson_val *obj)
{
    if (!obj)
        return TRUE;
    if (!yyjson_is_obj(obj) || yyjson_obj_size(obj) > 128)
        return FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(obj, i, n, key, value) {
        const char *name = string(key);
        if (!name || yyjson_obj_get(obj, name) != value)
            return FALSE;
    }
    return TRUE;
}

static gboolean flag(yyjson_val *obj, const char *key, gboolean fallback, gboolean *out)
{
    yyjson_val *value = yyjson_obj_get(obj, key);
    *out = value ? yyjson_is_true(value) : fallback;
    return !value || yyjson_is_bool(value);
}

static gboolean label(yyjson_val *value, char *out)
{
    const char *s = string(value);
    if (!s || yyjson_get_len(value) > IOC_LABEL_BYTES || !g_utf8_validate(s, -1, NULL))
        return FALSE;
    for (const char *p = s; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029)
            return FALSE;
    }
    memcpy(out, s, yyjson_get_len(value) + 1);
    return TRUE;
}

static gboolean add_tick(IocAxis *a, double x, yyjson_val *text)
{
    IocTick tick = { .fraction = fraction(x, a->low, a->high) };
    if (text) {
        if (!label(text, tick.text))
            return FALSE;
    } else {
        double span = a->high - a->low;
        const char *format = span < fabs(x) * 1e-7 ? "%.17g" : "%.9g";
        g_ascii_formatd(tick.text, sizeof tick.text, format, x == 0 ? 0 : x);
    }
    if (x >= a->low && x <= a->high) {
        if (a->n_ticks == IOC_MAX_TICKS)
            return FALSE;
        a->ticks[a->n_ticks++] = tick;
    }
    return TRUE;
}

static gboolean ticks(yyjson_val *obj, IocAxis *a)
{
    yyjson_val *mode = yyjson_obj_get(obj, "tickmode"), *marks = yyjson_obj_get(obj, "ticks");
    yyjson_val *vals = yyjson_obj_get(obj, "tickvals"), *texts = yyjson_obj_get(obj, "ticktext");
    a->marks = !marks || yyjson_equals_str(marks, "outside") ? 1 : -1;
    if (yyjson_equals_str(marks, ""))
        a->marks = 0;
    else if (a->marks < 0 && !yyjson_equals_str(marks, "inside"))
        return FALSE;
    if (vals || texts || yyjson_equals_str(mode, "array")) {
        if ((mode && !yyjson_equals_str(mode, "array")) || (!yyjson_is_arr(vals) && !yyjson_is_obj(vals)) ||
            yyjson_arr_size(vals) > IOC_MAX_TICKS || (texts && !yyjson_is_arr(texts)))
            return FALSE;
        guint count = 0;
        g_autofree double *values = read_array(vals, COORDINATE, &count, NULL);
        if ((!values && !(yyjson_is_arr(vals) && !yyjson_arr_size(vals))) || count > IOC_MAX_TICKS ||
            (texts && yyjson_arr_size(texts) != count))
            return FALSE;
        for (guint i = 0; i < count; i++) {
            if (!add_tick(a, values[i], yyjson_arr_get(texts, i)))
                return FALSE;
        }
        return TRUE;
    }
    if ((mode && !yyjson_equals_str(mode, "auto") && !yyjson_equals_str(mode, "linear")) ||
        yyjson_obj_get(obj, "dtick") || yyjson_obj_get(obj, "tick0"))
        return FALSE;
    /* A small 1/2/5 scale. Derive each value independently: repeatedly adding
     * a step can stagnate for narrow spans far from zero. */
    double target = (a->high - a->low) / 5;
    double unit = target > 0 && isfinite(target) ? pow(10, floor(log10(target))) : 0;
    if (target > 0 && isfinite(target) && unit > 0 && target > fabs(a->low) * 1e-14) {
        double step = unit * (target <= unit ? 1 : target <= 2*unit ? 2 : target <= 5*unit ? 5 : 10);
        double first = ceil(a->low / step);
        for (guint i = 0; i < 7; i++)
            add_tick(a, (first + i) * step, NULL);
    }
    if (!a->n_ticks) {
        add_tick(a, a->low, NULL);
        if (a->high != a->low)
            add_tick(a, a->high, NULL);
    }
    return TRUE;
}

static gboolean scene_axis(yyjson_val *obj, IocAxis *a, double low, double high, const float *bg, guint index)
{
    yyjson_val *range = yyjson_obj_get(obj, "range"), *auto_range = yyjson_obj_get(obj, "autorange");
    yyjson_val *title = yyjson_obj_get(obj, "title");
    if (!object_ok(obj) || (auto_range && !yyjson_is_bool(auto_range)) ||
        !flag(obj, "visible", TRUE, &a->visible) || !flag(obj, "showline", TRUE, &a->line) ||
        !flag(obj, "showgrid", FALSE, &a->grid) || !flag(obj, "showticklabels", TRUE, &a->labels))
        return FALSE;
    a->low = low;
    a->high = high;
    if (range) {
        double limits[2];
        if (!read_row(range, COORDINATE, 2, limits) || limits[0] >= limits[1])
            return FALSE;
        if (!yyjson_is_true(auto_range)) {
            /* No clipping shader: never show data outside an explicit range. */
            if (limits[0] > low || limits[1] < high)
                return FALSE;
            a->low = limits[0];
            a->high = limits[1];
        }
    }
    if (yyjson_is_obj(title)) {
        if (!object_ok(title))
            return FALSE;
        title = yyjson_obj_get(title, "text");
    }
    a->title[0] = "xyz"[index];
    if (title && !label(title, a->title))
        return FALSE;
    yyjson_val *ink = yyjson_obj_get(obj, "color"), *stroke = yyjson_obj_get(obj, "linecolor");
    yyjson_val *grid = yyjson_obj_get(obj, "gridcolor");
    float luminance = bg[0] * .2126f + bg[1] * .7152f + bg[2] * .0722f;
    for (guint i = 0; i < 3; i++)
        a->ink[i] = luminance > .52f ? .13f : .97f;
    if (ink && !line_color(ink, a->ink))
        return FALSE;
    for (guint i = 0; i < 3; i++) {
        a->stroke[i] = .65f * a->ink[i] + .35f * bg[i];
        a->grid_color[i] = .22f * a->ink[i] + .78f * bg[i];
    }
    return (!stroke || line_color(stroke, a->stroke)) &&
           (!grid || parse_color(grid, a->grid_color, bg) || line_color(grid, a->grid_color)) && ticks(obj, a);
}

static gboolean components(yyjson_val *obj, Point values, gboolean required)
{
    const char *keys[] = { "x", "y", "z" };
    if (!object_ok(obj) || yyjson_obj_size(obj) > 3)
        return FALSE;
    guint fields = 0;
    for (guint i = 0; i < 3; i++) {
        yyjson_val *v = yyjson_obj_get(obj, keys[i]);
        if ((!v && required) || (v && !number(v, FALSE, &values[i])))
            return FALSE;
        fields += v != NULL;
    }
    return yyjson_obj_size(obj) == fields;
}

static gboolean camera(yyjson_val *obj, IocScene *scene)
{
    if (!obj) {
        scene->azimuth = .65f;
        scene->elevation = .48f;
        return TRUE;
    }
    Point eye = { 1.25, 1.25, 1.25 }, up = { 0, 0, 1 }, center = { 0 };
    yyjson_val *projection = yyjson_obj_get(obj, "projection");
    if (!object_ok(obj) || yyjson_obj_size(obj) != (size_t)(!!projection + !!yyjson_obj_get(obj, "eye") +
            !!yyjson_obj_get(obj, "up") + !!yyjson_obj_get(obj, "center")) ||
        !components(yyjson_obj_get(obj, "eye"), eye, FALSE) ||
        !components(yyjson_obj_get(obj, "up"), up, FALSE) || up[0] || up[1] || up[2] <= 0 ||
        !components(yyjson_obj_get(obj, "center"), center, FALSE) || center[0] || center[1] || center[2])
        return FALSE;
    if (yyjson_is_obj(projection)) {
        if (!object_ok(projection) || yyjson_obj_size(projection) != !!yyjson_obj_get(projection, "type"))
            return FALSE;
        projection = yyjson_obj_get(projection, "type");
    }
    double xy = hypot(eye[0], eye[1]), distance = hypot(xy, eye[2]);
    if (!(xy > 1e-6 * distance) || !isfinite(distance))
        return FALSE;
    scene->azimuth = atan2(eye[0], -eye[1]);
    scene->elevation = atan2(eye[2], xy);
    /* Stay outside the normalized frame and keep its near side in clip space. */
    if (!projection || yyjson_equals_str(projection, "perspective"))
        scene->perspective = MIN(.45, .48 / distance);
    else if (!yyjson_equals_str(projection, "orthographic"))
        return FALSE;
    return TRUE;
}

static gboolean scene_layout(yyjson_val *layout, IocMesh *mesh, Point *points, guint count,
                             const Point low, const Point high)
{
    IocScene *scene = &mesh->scene;
    yyjson_val *obj = yyjson_obj_get(layout, "scene");
    if (!yyjson_obj_size(obj))
        obj = yyjson_obj_get(layout, "scene1");
    yyjson_val *defaults = yyjson_obj_get(yyjson_obj_get(layout, "template"), "layout");
    yyjson_val *bg = yyjson_obj_get(obj, "bgcolor");
    if (!bg)
        bg = yyjson_obj_get(yyjson_obj_get(defaults, "scene"), "bgcolor");
    if (!bg)
        bg = yyjson_obj_get(layout, "paper_bgcolor");
    if (!bg)
        bg = yyjson_obj_get(defaults, "paper_bgcolor");
    scene->background[0] = scene->background[1] = scene->background[2] = 1;
    yyjson_val *annotations = yyjson_obj_get(obj, "annotations");
    if (!object_ok(obj) || (bg && !line_color(bg, scene->background)) ||
        (annotations && (!yyjson_is_arr(annotations) || yyjson_arr_size(annotations))) ||
        !camera(yyjson_obj_get(obj, "camera"), scene))
        return FALSE;
    gboolean box = TRUE;
    const char *keys[] = { "xaxis", "yaxis", "zaxis" };
    for (guint i = 0; i < 3; i++) {
        IocAxis *a = &scene->axes[i];
        if (!scene_axis(yyjson_obj_get(obj, keys[i]), a, low[i], high[i], scene->background, i))
            return FALSE;
        box &= a->visible && a->line;
    }
    if (!flag(yyjson_obj_get(layout, "meta"), "sceneBox", box, &scene->boxed))
        return FALSE;
    yyjson_val *mode = yyjson_obj_get(obj, "aspectmode"), *ratio = yyjson_obj_get(obj, "aspectratio");
    Point sizes = { 0 };
    gboolean automatic = yyjson_equals_str(mode, "auto");
    if (ratio || yyjson_equals_str(mode, "manual")) {
        if ((mode && !yyjson_equals_str(mode, "manual")) || !components(ratio, sizes, TRUE))
            return FALSE;
        double max = MAX(MAX(sizes[0], sizes[1]), sizes[2]);
        for (guint i = 0; i < 3; i++) {
            if (sizes[i] <= 0 || !(float)(sizes[i] / max))
                return FALSE;
            sizes[i] /= max;
        }
    } else if (yyjson_equals_str(mode, "cube")) {
        sizes[0] = sizes[1] = sizes[2] = 1;
    } else if (mode && !automatic && !yyjson_equals_str(mode, "data")) {
        return FALSE;
    }
    return normalize(mesh, points, count, sizes, automatic);
}

static gboolean layout_ok(yyjson_val *layout)
{
    if (!layout)
        return TRUE;
    if (!object_ok(layout) || !linear_axes(layout))
        return FALSE;
    gboolean seen = FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(layout, i, n, key, value) {
        if (!g_str_has_prefix(yyjson_get_str(key), "scene"))
            continue;
        if (!yyjson_is_obj(value))
            return FALSE;
        if (!yyjson_obj_size(value))
            continue;
        if (seen || (!yyjson_equals_str(key, "scene") && !yyjson_equals_str(key, "scene1")) || !linear_axes(value))
            return FALSE;
        seen = TRUE;
    }
    return TRUE;
}

static gboolean trace_ok(yyjson_val *trace, gboolean grid, gboolean overlay)
{
    /* Allow inert labels and presentation metadata, not arbitrary geometry,
     * transforms or styling. On a mesh, colorscale is unused without intensity. */
    static const char *const common[] = {
        "type", "x", "y", "z", "scene", "visible", "opacity", "name", "uid", "ids", "meta",
        "customdata", "text", "hoverinfo", "hovertext", "hovertemplate", "hoverlabel", "uirevision",
        "legend", "legendgroup", "legendgrouptitle", "legendrank", "legendwidth", "showlegend",
        "colorscale", "showscale", "colorbar", NULL
    };
    static const char *const surface[] = { "cmin", "cmax", "zmin", "zmax", NULL };
    static const char *const mesh[] = { "i", "j", "k", "color", NULL };
    static const char *const line[] = { "mode", "line", NULL };
    const char *const *fields = overlay ? line : grid ? surface : mesh;
    static const char *const disabled[] = {
        "hidesurface", "connectgaps", "reversescale", "autocolorscale", "transpose", NULL
    };
    yyjson_val *scene = yyjson_obj_get(trace, "scene");
    yyjson_val *visible = yyjson_obj_get(trace, "visible");
    yyjson_val *opacity = yyjson_obj_get(trace, "opacity");
    double alpha;
    if ((scene && !yyjson_equals_str(scene, "scene") && !yyjson_equals_str(scene, "scene1")) ||
        (visible && !yyjson_is_true(visible)) ||
        (opacity && !yyjson_is_null(opacity) && (!number(opacity, FALSE, &alpha) || alpha != 1)))
        return FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(trace, i, n, key, value) {
        const char *name = string(key);
        if (!name || yyjson_obj_get(trace, name) != value)
            return FALSE;
        if ((g_str_equal(name, "xaxis") && yyjson_equals_str(value, "x")) ||
            (g_str_equal(name, "yaxis") && yyjson_equals_str(value, "y")) ||
            (g_str_equal(name, "zaxis") && yyjson_equals_str(value, "z")))
            continue;
        if (g_strv_contains(common, name) || g_strv_contains(fields, name))
            continue;
        if (!g_strv_contains(disabled, name) || !yyjson_is_false(value))
            return FALSE;
    }
    return TRUE;
}

static gboolean bounded_depth(yyjson_val *value, guint remaining)
{
    if (!remaining)
        return FALSE;
    size_t i, n;
    yyjson_val *key, *child;
    yyjson_obj_foreach(value, i, n, key, child) {
        if (!bounded_depth(child, remaining - 1))
            return FALSE;
    }
    yyjson_arr_foreach(value, i, n, child) {
        if (!bounded_depth(child, remaining - 1))
            return FALSE;
    }
    return TRUE;
}

static yyjson_val *solid_trace(yyjson_val *data)
{
    if (!yyjson_arr_size(data) || yyjson_arr_size(data) > MAX_LINES + 1)
        return NULL;
    yyjson_val *solid = NULL, *trace;
    size_t i, n;
    yyjson_arr_foreach(data, i, n, trace) {
        yyjson_val *type = yyjson_obj_get(trace, "type");
        if (yyjson_equals_str(type, "scatter3d")) {
            if (!yyjson_equals_str(yyjson_obj_get(trace, "mode"), "lines"))
                return NULL;
            continue;
        }
        if (solid || !(yyjson_equals_str(type, "mesh3d") || yyjson_equals_str(type, "surface")))
            return NULL;
        solid = trace;
    }
    return solid;
}

gboolean ioc_mesh_candidate(yyjson_val *plot)
{
    return solid_trace(yyjson_obj_get(plot, "data")) != NULL;
}

IocMesh *ioc_mesh_decode(yyjson_val *plot)
{
    yyjson_val *data = yyjson_obj_get(plot, "data");
    yyjson_val *layout = yyjson_obj_get(plot, "layout");
    yyjson_val *config = yyjson_obj_get(plot, "config");
    yyjson_val *trace = solid_trace(data);
    if (!trace || yyjson_obj_size(plot) != 1u + !!layout + !!config ||
        (config && !yyjson_is_obj(config)) || !layout_ok(layout) || !bounded_depth(plot, 32))
        return NULL;
    gboolean grid = yyjson_equals_str(yyjson_obj_get(trace, "type"), "surface");
    if (!trace_ok(trace, grid, FALSE))
        return NULL;

    guint budget = yyjson_arr_size(data) > 1 ? MAX_SAMPLES : 0;
    g_autoptr(IocMesh) mesh = g_new0(IocMesh, 1);
    g_autofree Point *points = geometry(trace, grid, mesh, budget);
    if (!points)
        return NULL;
    Point low, high;
    for (guint j = 0; j < 3; j++) {
        low[j] = high[j] = points[0][j];
        for (guint i = 1; i < mesh->n_vertices; i++) {
            low[j] = MIN(low[j], points[i][j]);
            high[j] = MAX(high[j], points[i][j]);
        }
    }
    mesh->vertices = g_malloc0_n(mesh->n_vertices, sizeof *mesh->vertices);
    /* Line extents affect the shared camera fit, not the surface color scale. */
    if (!paint(trace, grid, mesh, points, low[2], high[2]))
        return NULL;
    guint count = mesh->n_vertices;
    g_autoptr(GArray) paths = g_array_new(FALSE, FALSE, sizeof(Path));
    yyjson_val *overlay;
    size_t i, n;
    yyjson_arr_foreach(data, i, n, overlay) {
        if (overlay != trace && (!trace_ok(overlay, FALSE, TRUE) ||
                                 !line_paths(overlay, paths, points, &count, &budget)))
            return NULL;
    }
    for (guint k = mesh->n_vertices; k < count; k++) {
        for (guint j = 0; j < 3; j++) {
            low[j] = MIN(low[j], points[k][j]);
            high[j] = MAX(high[j], points[k][j]);
        }
    }
    if (!scene_layout(layout, mesh, points, count, low, high))
        return NULL;
    if (paths->len)
        pack_segments(mesh, points, paths, count);
    smooth_normals(mesh, points);
    mesh->indices = g_renew(guint32, mesh->indices, mesh->n_indices);
    return g_steal_pointer(&mesh);
}
