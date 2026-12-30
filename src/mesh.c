#include "mesh.h"

#include <math.h>
#include <string.h>

#define MAX_VERTICES 131072u
#define MAX_TRIANGLES 262144u
#define MAX_SOLIDS 16u
#define MAX_SCATTER 32u
#define MAX_SAMPLES 65536u
#define MAX_MARKER_AREA (16u * 1024u * 1024u)

typedef double Point[3];
typedef float RGB[3];

typedef struct {
    yyjson_val *trace;
    guint first, nx, ny, n_indices;
    RGB *faces;  /* One per source triangle, compacted alongside indices. */
} Solid;

typedef struct {
    Solid solids[MAX_SOLIDS];
    guint n_solids;
    Point *points;  /* Solid vertices, then drawable scatter samples, one shared fit. */
    guint count;
    guint *centers;  /* Marker to point, including repeated samples. */
} Geometry;

static void geometry_clear(Geometry *g)
{
    for (guint i = 0; i < g->n_solids; i++)
        g_free(g->solids[i].faces);
    g_free(g->points);
    g_free(g->centers);
}
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Geometry, geometry_clear)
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
    for (guint i = 0; i < mesh->n_draws; i++)
        g_free(mesh->draws[i].stops);
    g_free(mesh->draws);
    g_free(mesh->segments);
    g_free(mesh->markers);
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

typedef enum { COORDINATE, INDEX, SAMPLE, CHANNEL } Column;

static guint array_limit(Column kind, const guint *height)
{
    if (kind == CHANNEL)
        return 4 * *height;  /* Exact face/vertex count, RGB or RGBA. */
    return kind == INDEX ? MAX_TRIANGLES : kind == SAMPLE ? MAX_SAMPLES : MAX_VERTICES;
}

static gboolean matrix_shape(Column kind, gsize rows, gsize cols, const guint *height)
{
    if (kind == CHANNEL)
        return rows == *height && (cols == 3 || cols == 4);
    return rows >= 2 && cols >= 2;
}

static gboolean typed_shape(yyjson_val *shape, Column kind, guint count, guint *width, guint *height)
{
    guint rows = 1, cols = count;
    if (height || shape) {
        const char *s = string(shape);
        if (!s || (height && (!decimal(&s, MAX_TRIANGLES, &rows) || *s++ != ',')) ||
            !decimal(&s, MAX_TRIANGLES, &cols) || *s)
            return FALSE;
    }
    if (height && !matrix_shape(kind, rows, cols, height))
        return FALSE;
    if (!cols || cols > count / rows || rows * cols != count || (*width && *width != cols))
        return FALSE;
    *width = cols;
    if (height)
        *height = rows;
    return TRUE;
}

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
    guint limit = array_limit(kind, height);
    gsize bytes = base64_size(data, limit * size);
    if (!bytes || bytes % size || bytes / size > limit || !typed_shape(shape, kind, bytes / size, width, height))
        return NULL;
    /* Decode into the result and widen backwards so no unread byte is
     * overwritten. One extra double covers the padded final quartet. */
    guint count = bytes / size, save = 0;
    int state = 0;
    g_autofree double *a = g_new(double, count + 1);
    guint8 *buf = (guint8 *)a;
    if (g_base64_decode_step(yyjson_get_str(data), yyjson_get_len(data), buf, &state, &save) != bytes)
        return NULL;
    for (guint i = count; i > 0;) {
        i--;
        a[i] = unpack(buf + i * size, type[0], size);
        if (!isfinite(a[i]) && !(kind == SAMPLE && isnan(a[i])))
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
        if (kind == SAMPLE && yyjson_is_null(item))
            out[i] = NAN;
        else if (!number(item, kind == INDEX, &out[i]))
            return FALSE;
    }
    return TRUE;
}

/* A nonzero width requires an exact match. A height requests a matrix. */
static double *read_array(yyjson_val *value, Column kind, guint *width, guint *height)
{
    if (yyjson_is_obj(value))
        return typed_array(value, kind, width, height);
    guint limit = array_limit(kind, height);
    gsize rows = height ? yyjson_arr_size(value) : 1;
    gsize cols = yyjson_arr_size(height ? yyjson_arr_get_first(value) : value);
    if (!rows || !cols || cols > limit / rows || (*width && *width != cols) ||
        (height && !matrix_shape(kind, rows, cols, height)))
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

static guint32 *append_faces(IocMesh *mesh, guint count)
{
    if (count > MAX_TRIANGLES - mesh->n_indices / 3)
        return NULL;
    mesh->indices = g_renew(guint32, mesh->indices, mesh->n_indices + 3 * count);
    guint32 *start = mesh->indices + mesh->n_indices;
    mesh->n_indices += 3 * count;
    return start;
}

static gboolean mesh_faces(yyjson_val *trace, IocMesh *mesh, guint vertices)
{
    const char *keys[] = { "i", "j", "k" };
    guint count = 0;
    guint32 *indices = NULL;
    for (guint j = 0; j < 3; j++) {
        g_autofree double *column = read_array(yyjson_obj_get(trace, keys[j]), INDEX, &count, NULL);
        if (!column)
            return FALSE;
        if (!j)
            indices = append_faces(mesh, count);
        if (!indices)
            return FALSE;
        for (guint i = 0; i < count; i++) {
            if (column[i] < 0 || column[i] >= vertices)
                return FALSE;
            indices[3 * i + j] = mesh->n_vertices + (guint32)column[i];
        }
    }
    return TRUE;
}

static gboolean grid_faces(IocMesh *mesh, guint nx, guint ny)
{
    /* nx * ny was bounded when reading Z. */
    guint count = 2 * (nx - 1) * (ny - 1);
    guint32 *next = append_faces(mesh, count);
    if (!next)
        return FALSE;
    for (guint y = 0; y + 1 < ny; y++) {
        for (guint x = 0; x + 1 < nx; x++) {
            guint a = mesh->n_vertices + y * nx + x;
            guint32 cell[] = { a, a + 1, a + nx + 1, a, a + nx + 1, a + nx };
            memcpy(next, cell, sizeof cell);
            next += 6;
        }
    }
    return TRUE;
}

static gboolean add_solid(yyjson_val *trace, gboolean grid, IocMesh *mesh, Geometry *g)
{
    guint nx = 0, ny = 1;
    g_autofree double *z = read_array(yyjson_obj_get(trace, "z"), COORDINATE, &nx, grid ? &ny : NULL);
    guint count = nx * ny;
    if (!z || count < 3 || count > MAX_VERTICES - mesh->n_vertices)
        return FALSE;
    g_autofree double *x = axis(yyjson_obj_get(trace, "x"), nx, grid);
    g_autofree double *y = axis(yyjson_obj_get(trace, "y"), grid ? ny : nx, grid);
    guint start = mesh->n_indices;
    if (!x || !y || !(grid ? grid_faces(mesh, nx, ny) : mesh_faces(trace, mesh, count)))
        return FALSE;
    g->solids[g->n_solids++] = (Solid){ trace, mesh->n_vertices, nx, ny, mesh->n_indices - start, NULL };
    mesh->n_vertices += count;
    g->points = g_renew(Point, g->points, mesh->n_vertices);
    for (guint i = 0; i < count; i++) {
        double *point = g->points[g->count++];
        point[0] = x[grid ? i % nx : i];
        point[1] = y[grid ? i / nx : i];
        point[2] = z[i];
    }
    return TRUE;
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
    if (parse_color(value, rgb, NULL))
        return TRUE;
    /* CSS named colors, independent of the desktop theme and GTK. */
    static const struct { const char *name; guint hex; } named[] = {
        { "black", 0 }, { "white", 0xffffff }, { "red", 0xff0000 }, { "green", 0x008000 },
        { "blue", 0x0000ff }, { "yellow", 0xffff00 }, { "orange", 0xffa500 }, { "purple", 0x800080 },
        { "aliceblue", 0xf0f8ff }, { "antiquewhite", 0xfaebd7 }, { "aqua", 0x00ffff }, { "aquamarine", 0x7fffd4 },
        { "azure", 0xf0ffff }, { "beige", 0xf5f5dc }, { "bisque", 0xffe4c4 }, { "blanchedalmond", 0xffebcd },
        { "blueviolet", 0x8a2be2 }, { "brown", 0xa52a2a }, { "burlywood", 0xdeb887 }, { "cadetblue", 0x5f9ea0 },
        { "chartreuse", 0x7fff00 }, { "chocolate", 0xd2691e }, { "coral", 0xff7f50 }, { "cornflowerblue", 0x6495ed },
        { "cornsilk", 0xfff8dc }, { "crimson", 0xdc143c }, { "cyan", 0x00ffff }, { "darkblue", 0x00008b },
        { "darkcyan", 0x008b8b }, { "darkgoldenrod", 0xb8860b }, { "darkgray", 0xa9a9a9 }, { "darkgrey", 0xa9a9a9 },
        { "darkgreen", 0x006400 }, { "darkkhaki", 0xbdb76b }, { "darkmagenta", 0x8b008b }, { "darkolivegreen", 0x556b2f },
        { "darkorange", 0xff8c00 }, { "darkorchid", 0x9932cc }, { "darkred", 0x8b0000 }, { "darksalmon", 0xe9967a },
        { "darkseagreen", 0x8fbc8f }, { "darkslateblue", 0x483d8b }, { "darkslategray", 0x2f4f4f },
        { "darkslategrey", 0x2f4f4f }, { "darkturquoise", 0x00ced1 }, { "darkviolet", 0x9400d3 },
        { "deeppink", 0xff1493 }, { "deepskyblue", 0x00bfff }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 },
        { "dodgerblue", 0x1e90ff }, { "firebrick", 0xb22222 }, { "floralwhite", 0xfffaf0 }, { "forestgreen", 0x228b22 },
        { "fuchsia", 0xff00ff }, { "gainsboro", 0xdcdcdc }, { "ghostwhite", 0xf8f8ff }, { "gold", 0xffd700 },
        { "goldenrod", 0xdaa520 }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "greenyellow", 0xadff2f },
        { "honeydew", 0xf0fff0 }, { "hotpink", 0xff69b4 }, { "indianred", 0xcd5c5c }, { "indigo", 0x4b0082 },
        { "ivory", 0xfffff0 }, { "khaki", 0xf0e68c }, { "lavender", 0xe6e6fa }, { "lavenderblush", 0xfff0f5 },
        { "lawngreen", 0x7cfc00 }, { "lemonchiffon", 0xfffacd }, { "lightblue", 0xadd8e6 }, { "lightcoral", 0xf08080 },
        { "lightcyan", 0xe0ffff }, { "lightgoldenrodyellow", 0xfafad2 }, { "lightgray", 0xd3d3d3 },
        { "lightgrey", 0xd3d3d3 }, { "lightgreen", 0x90ee90 }, { "lightpink", 0xffb6c1 }, { "lightsalmon", 0xffa07a },
        { "lightseagreen", 0x20b2aa }, { "lightskyblue", 0x87cefa }, { "lightslategray", 0x778899 },
        { "lightslategrey", 0x778899 }, { "lightsteelblue", 0xb0c4de }, { "lightyellow", 0xffffe0 },
        { "lime", 0x00ff00 }, { "limegreen", 0x32cd32 }, { "linen", 0xfaf0e6 }, { "magenta", 0xff00ff },
        { "maroon", 0x800000 }, { "mediumaquamarine", 0x66cdaa }, { "mediumblue", 0x0000cd },
        { "mediumorchid", 0xba55d3 }, { "mediumpurple", 0x9370db }, { "mediumseagreen", 0x3cb371 },
        { "mediumslateblue", 0x7b68ee }, { "mediumspringgreen", 0x00fa9a }, { "mediumturquoise", 0x48d1cc },
        { "mediumvioletred", 0xc71585 }, { "midnightblue", 0x191970 }, { "mintcream", 0xf5fffa },
        { "mistyrose", 0xffe4e1 }, { "moccasin", 0xffe4b5 }, { "navajowhite", 0xffdead }, { "navy", 0x000080 },
        { "oldlace", 0xfdf5e6 }, { "olive", 0x808000 }, { "olivedrab", 0x6b8e23 }, { "orangered", 0xff4500 },
        { "orchid", 0xda70d6 }, { "palegoldenrod", 0xeee8aa }, { "palegreen", 0x98fb98 }, { "paleturquoise", 0xafeeee },
        { "palevioletred", 0xdb7093 }, { "papayawhip", 0xffefd5 }, { "peachpuff", 0xffdab9 }, { "peru", 0xcd853f },
        { "pink", 0xffc0cb }, { "plum", 0xdda0dd }, { "powderblue", 0xb0e0e6 }, { "rebeccapurple", 0x663399 },
        { "rosybrown", 0xbc8f8f }, { "royalblue", 0x4169e1 }, { "saddlebrown", 0x8b4513 }, { "salmon", 0xfa8072 },
        { "sandybrown", 0xf4a460 }, { "seagreen", 0x2e8b57 }, { "seashell", 0xfff5ee }, { "sienna", 0xa0522d },
        { "silver", 0xc0c0c0 }, { "skyblue", 0x87ceeb }, { "slateblue", 0x6a5acd }, { "slategray", 0x708090 },
        { "slategrey", 0x708090 }, { "snow", 0xfffafa }, { "springgreen", 0x00ff7f }, { "steelblue", 0x4682b4 },
        { "tan", 0xd2b48c }, { "teal", 0x008080 }, { "thistle", 0xd8bfd8 }, { "tomato", 0xff6347 },
        { "turquoise", 0x40e0d0 }, { "violet", 0xee82ee }, { "wheat", 0xf5deb3 }, { "whitesmoke", 0xf5f5f5 },
        { "yellowgreen", 0x9acd32 }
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

static guint colorscale(yyjson_val *value, Stop stops[IOC_MAX_STOPS])
{
    if (!value) {
        stops[0] = (Stop){ 0, { .12f, .24f, .60f } };
        stops[1] = (Stop){ .5, { .10f, .68f, .66f } };
        stops[2] = (Stop){ 1, { 1.f, .84f, .25f } };
        return 3;
    }
    if (yyjson_arr_size(value) < 2 || yyjson_arr_size(value) > IOC_MAX_STOPS)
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

static gboolean css_array(yyjson_val *value, guint count, RGB *out)
{
    if (yyjson_arr_size(value) != count)
        return FALSE;
    size_t i, n;
    yyjson_val *item;
    yyjson_arr_foreach(value, i, n, item) {
        if (!color(item, out[i]))
            return FALSE;
    }
    return TRUE;
}

static gboolean mesh_colors(yyjson_val *value, guint count, RGB *out)
{
    if (yyjson_is_str(yyjson_arr_get_first(value)))
        return css_array(value, count, out);
    guint channels = 0;
    g_autofree double *rows = read_array(value, CHANNEL, &channels, &count);
    if (!rows)
        return FALSE;
    for (guint i = 0; i < count; i++) {
        const double *row = rows + i * channels;
        if (channels == 4 && row[3] != 1)
            return FALSE;
        for (guint j = 0; j < 3; j++) {
            if (row[j] < 0 || row[j] > 255 || trunc(row[j]) != row[j])
                return FALSE;
            out[i][j] = row[j] / 255.;
        }
    }
    return TRUE;
}

typedef struct {
    Stop stops[IOC_MAX_STOPS];
    guint n;
    double low, high;
} Palette;

/* Only a surface without a separate color field uses the original heights.
 * Neither the shared camera fit nor other traces affect this domain. */
static gboolean palette(yyjson_val *style, const double *values, const Point *points,
                        guint count, Palette *p)
{
    p->n = colorscale(yyjson_obj_get(style, "colorscale"), p->stops);
    if (!p->n)
        return FALSE;
    yyjson_val *min = yyjson_obj_get(style, "cmin"), *max = yyjson_obj_get(style, "cmax");
    yyjson_val *zmin = yyjson_obj_get(style, "zmin"), *zmax = yyjson_obj_get(style, "zmax");
    if (zmin || zmax) {
        if (min || max)
            return FALSE;
        min = zmin;
        max = zmax;
    }
    double constant = 0;
    if (min || max) {
        if (!number(min, FALSE, &p->low) || !number(max, FALSE, &p->high))
            return FALSE;
        if (p->low < p->high)
            return TRUE;
        if (!zmin || p->low != p->high)
            return FALSE;
        constant = p->low;
    }
    p->low = p->high = values ? values[0] : points[0][2];
    for (guint i = 1; i < count; i++) {
        double v = values ? values[i] : points[i][2];
        p->low = MIN(p->low, v);
        p->high = MAX(p->high, v);
    }
    /* A flat grid can carry its exact constant as both z bounds. */
    return !zmin || (p->low == constant && p->high == constant);
}

static void sample_color(const Palette *p, double v, RGB rgb)
{
    interpolate(p->stops, p->n, fraction(v, p->low, p->high), rgb);
}

static gboolean pack_palette(IocDraw *draw, const Palette *p)
{
    draw->n_stops = p->n;
    draw->stops = g_malloc_n(p->n, sizeof *draw->stops);
    for (guint i = 0; i < p->n; i++) {
        float t = p->stops[i].t;
        /* Preserve intentional steps, but never turn a gradient into one.
         * GLES can flush subnormal intervals to zero. */
        if (i && p->stops[i].t > p->stops[i - 1].t && t - draw->stops[i - 1][3] < G_MINFLOAT)
            return FALSE;
        memcpy(draw->stops[i], p->stops[i].rgb, sizeof(RGB));
        draw->stops[i][3] = t;
    }
    return TRUE;
}

static gboolean paint(Geometry *g, guint k, IocMesh *mesh)
{
    Solid *s = &g->solids[k];
    yyjson_val *trace = s->trace;
    gboolean grid = s->ny > 1;
    guint count = s->nx * s->ny;
    float (*vertices)[9] = mesh->vertices + s->first;
    const Point *points = g->points + s->first;
    yyjson_val *base = yyjson_obj_get(trace, "color"), *faces = yyjson_obj_get(trace, "facecolor");
    yyjson_val *colors = yyjson_obj_get(trace, "vertexcolor"), *mode = yyjson_obj_get(trace, "intensitymode");
    yyjson_val *field = yyjson_obj_get(trace, grid ? "surfacecolor" : "intensity");
    RGB rgb = { .15f, .45f, .85f };
    if ((base && !color(base, rgb)) || (!!faces + !!colors + !!field > 1) ||
        (mode && (!field || !yyjson_equals_str(mode, "vertex"))))
        return FALSE;
    Palette p;
    if (grid || field) {
        guint width = s->nx, height = 0;
        g_autofree double *values = NULL;
        if (field) {
            values = read_array(field, COORDINATE, &width, grid ? &height : NULL);
            if (!values || (grid && height != s->ny))
                return FALSE;
        }
        if (!palette(trace, values, points, count, &p))
            return FALSE;
        /* With two stops, mixing RGB gives the same result as mapping the
         * mixed fraction. Plotly also mixes RGB on cyclic surfaces. All
         * accepted stops are opaque, so RGB equality suffices. */
        gboolean scalar = p.n > 2 && (!grid || memcmp(p.stops[0].rgb, p.stops[p.n - 1].rgb, sizeof(RGB)));
        if (scalar) {
            if (!mesh->draws) {
                mesh->n_draws = g->n_solids;
                mesh->draws = g_new0(IocDraw, mesh->n_draws);
            }
            if (!pack_palette(&mesh->draws[k], &p))
                return FALSE;
        }
        for (guint i = 0; i < count; i++) {
            double v = values ? values[i] : points[i][2];
            if (scalar)
                vertices[i][3] = fraction(v, p.low, p.high);
            else
                sample_color(&p, v, vertices[i] + 3);
        }
        return TRUE;
    }
    /* Some producers also supply an inert base color and scale. */
    yyjson_val *scale = yyjson_obj_get(trace, "colorscale");
    if ((scale && !colorscale(scale, p.stops)) || yyjson_obj_get(trace, "cmin") || yyjson_obj_get(trace, "cmax"))
        return FALSE;
    if (faces) {
        s->faces = g_new(RGB, s->n_indices / 3);
        return mesh_colors(faces, s->n_indices / 3, s->faces);
    }
    g_autofree RGB *array = colors ? g_new(RGB, count) : NULL;
    if (colors && !mesh_colors(colors, count, array))
        return FALSE;
    for (guint i = 0; i < count; i++)
        memcpy(vertices[i] + 3, array ? array[i] : rgb, sizeof rgb);
    return TRUE;
}

/* During decoding, each contiguous path references a run of binary64 points
 * after the solid's vertices. Gaps never become vertices or affect the fit. */
typedef struct {
    guint first, count;
    float rgb[3], width;
} Path;

static gboolean object_ok(yyjson_val *obj);

static gboolean fields_ok(yyjson_val *obj, const char *const *fields)
{
    if (!object_ok(obj))
        return FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(obj, i, n, key, value) {
        if (!g_strv_contains(fields, yyjson_get_str(key)))
            return FALSE;
    }
    return TRUE;
}

static gboolean marker_colors(yyjson_val *style, yyjson_val *axis, IocMarker *markers, guint n, gboolean edge)
{
    yyjson_val *value = yyjson_obj_get(style, "color");
    gboolean local = yyjson_obj_get(style, "colorscale") || yyjson_obj_get(style, "cmin") || yyjson_obj_get(style, "cmax");
    RGB solid = { .15f, .45f, .85f };
    if (edge)
        memset(solid, 0, sizeof solid);
    g_autofree RGB *colors = NULL;
    g_autofree double *values = NULL;
    Palette p;
    if (yyjson_is_str(yyjson_arr_get_first(value))) {
        colors = g_new(RGB, n);
        if (!css_array(value, n, colors))
            return FALSE;
    } else if (yyjson_is_arr(value) || yyjson_is_obj(value)) {
        values = read_array(value, COORDINATE, &n, NULL);
        if (!values || (axis && local) || !palette(axis ? axis : style, values, NULL, n, &p))
            return FALSE;
    } else if (value && !color(value, solid)) {
        return FALSE;
    }
    if (!values && (local || axis))
        return FALSE;
    for (guint i = 0; i < n; i++) {
        float *rgb = edge ? markers[i].edge_rgb : markers[i].rgb;
        if (values)
            sample_color(&p, values[i], rgb);
        else
            memcpy(rgb, colors ? colors[i] : solid, sizeof solid);
    }
    return TRUE;
}

static gboolean marker_style(yyjson_val *marker, yyjson_val *axis, IocMarker *markers, guint n)
{
    static const char *const fields[] = {
        "symbol", "size", "sizemode", "opacity", "line", "color", "colorscale", "cmin", "cmax",
        "coloraxis", "colorbar", "showscale", NULL
    };
    static const char *const edges[] = { "color", "width", "colorscale", "cmin", "cmax", NULL };
    yyjson_val *size = yyjson_obj_get(marker, "size");
    yyjson_val *line = yyjson_obj_get(marker, "line"), *width = yyjson_obj_get(line, "width");
    double d = 6, w = 0;
    if (!fields_ok(marker, fields) || !fields_ok(line, edges) ||
        (width && (!number(width, FALSE, &w) || w < 0 || w > 32 || (w && w < G_MINFLOAT))))
        return FALSE;
    g_autofree double *sizes = NULL;
    if (yyjson_is_arr(size) || yyjson_is_obj(size)) {
        sizes = read_array(size, COORDINATE, &n, NULL);
        if (!sizes)
            return FALSE;
    } else if (size && !number(size, FALSE, &d)) {
        return FALSE;
    }
    for (guint i = 0; i < n; i++) {
        double diameter = sizes ? sizes[i] : d;
        /* Subpixel coverage squares the diameter in binary32. GPUs may flush subnormals. */
        if (diameter < sqrt(G_MINFLOAT) || diameter > 64)
            return FALSE;
        markers[i].diameter = diameter;
        markers[i].edge_width = w;
    }
    return marker_colors(marker, axis, markers, n, FALSE) && marker_colors(line, NULL, markers, n, TRUE);
}

static gboolean line_style(yyjson_val *line, Path *path)
{
    static const char *const fields[] = { "color", "width", "dash", "shape", NULL };
    yyjson_val *ink = yyjson_obj_get(line, "color"), *width = yyjson_obj_get(line, "width");
    double w;
    if (!fields_ok(line, fields) || (ink && !color(ink, path->rgb)) ||
        (width && (!number(width, FALSE, &w) || w <= 0 || w > 32 || !(float)w)))
        return FALSE;
    if (width)
        path->width = w;
    return TRUE;
}

static gboolean same_point(const Point a, const Point b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static gboolean scatter(yyjson_val *trace, yyjson_val *axis, IocMesh *mesh, Geometry *g, GArray *paths, guint *budget)
{
    yyjson_val *mode = yyjson_obj_get(trace, "mode"), *marker = yyjson_obj_get(trace, "marker");
    yyjson_val *line = yyjson_obj_get(trace, "line");
    gboolean lines = !yyjson_equals_str(mode, "markers"), marks = !yyjson_equals_str(mode, "lines");
    Path path = { .first = g->count, .rgb = { .12f, .12f, .12f }, .width = 2 };
    if (lines ? !line_style(line, &path) : line != NULL)
        return FALSE;
    /* Express emits a circle symbol even for a pure path. */
    if (!marks && marker && (yyjson_obj_size(marker) != 1 || !yyjson_equals_str(yyjson_obj_get(marker, "symbol"), "circle")))
        return FALSE;
    guint n = 0;
    g_autofree double *x = read_array(yyjson_obj_get(trace, "x"), SAMPLE, &n, NULL);
    if (!x || n > *budget)
        return FALSE;
    *budget -= n;
    g_autofree double *y = read_array(yyjson_obj_get(trace, "y"), SAMPLE, &n, NULL);
    g_autofree double *z = read_array(yyjson_obj_get(trace, "z"), SAMPLE, &n, NULL);
    if (!y || !z)
        return FALSE;
    guint start = mesh->n_markers;
    if (marks) {
        mesh->markers = g_renew(IocMarker, mesh->markers, start + n);
        g->centers = g_renew(guint, g->centers, start + n);
        if (!marker_style(marker, axis, mesh->markers + start, n))
            return FALSE;
    }
    g->points = g_renew(Point, g->points, g->count + n);
    for (guint i = 0; i <= n; i++) {
        if (i == n || isnan(x[i]) || isnan(y[i]) || isnan(z[i])) {
            if (lines && path.count >= 2) {
                g_array_append_val(paths, path);
                mesh->n_segments += path.count - 1;
            }
            if (marks || path.count >= 2)
                path.first += path.count;
            path.count = 0;
            continue;
        }
        /* Repeated samples share a path point, not a marker. Index all styles
         * against the original column before compacting away coordinate gaps. */
        Point point = { x[i], y[i], z[i] };
        guint next = path.first + path.count;
        const double *last = path.count ? g->points[next - 1] : NULL;
        if (!last || !same_point(last, point)) {
            memcpy(g->points[next], point, sizeof point);
            path.count++;
        }
        if (marks) {
            g->centers[mesh->n_markers] = path.first + path.count - 1;
            if (mesh->n_markers != start + i)
                mesh->markers[mesh->n_markers] = mesh->markers[start + i];
            mesh->n_markers++;
        }
    }
    if (path.first == g->count)
        return FALSE;
    g->count = path.first;
    return TRUE;
}

static gboolean pack_scatter(IocMesh *mesh, const Geometry *g, const GArray *paths)
{
    const Point *points = g->points;
    guint budget = MAX_MARKER_AREA;
    mesh->markers = g_renew(IocMarker, mesh->markers, mesh->n_markers);
    for (guint i = 0; i < mesh->n_markers; i++) {
        IocMarker *m = &mesh->markers[i];
        if (!(m->diameter > 0 && m->diameter <= 64))
            return FALSE;
        mesh->max_diameter = MAX(mesh->max_diameter, m->diameter);
        /* Charge a whole logical-pixel square with a full border on both sides.
         * Repeated samples draw repeatedly; coordinate gaps have been removed. */
        guint side = ceil(m->diameter + 2. * m->edge_width);
        if (side * side > budget)
            return FALSE;
        budget -= side * side;
        for (guint j = 0; j < 3; j++)
            m->center[j] = points[g->centers[i]][j];
    }
    mesh->segments = g_new(IocSegment, mesh->n_segments);
    guint kept = 0;
    for (guint i = 0; i < paths->len; i++) {
        const Path *path = &g_array_index(paths, Path, i);
        guint start = kept;
        for (guint j = path->first; j + 1 < path->first + path->count; j++) {
            if (same_point(points[j], points[j + 1]))
                continue;
            IocSegment *next = &mesh->segments[kept++];
            for (guint k = 0; k < 3; k++) {
                next->start[k] = points[j][k];
                next->end[k] = points[j + 1][k];
                next->rgb[k] = path->rgb[k];
            }
            next->width = path->width;
        }
        /* Each gap-delimited path had a nonzero segment before normalization. */
        if (kept == start)
            return FALSE;
    }
    if (kept < mesh->n_segments)
        mesh->segments = g_renew(IocSegment, mesh->segments, kept);
    mesh->n_segments = kept;
    return TRUE;
}

static gboolean drop_degenerate(IocMesh *mesh, Geometry *g)
{
    const Point *points = g->points;
    guint kept = 0, offset = 0;
    for (guint k = 0; k < g->n_solids; k++) {
        Solid *s = &g->solids[k];
        guint start = kept;
        for (guint i = 0; i < s->n_indices; i += 3, offset += 3) {
            const guint32 *ids = mesh->indices + offset;
            Point u, v;
            for (guint j = 0; j < 3; j++) {
                u[j] = points[ids[1]][j] - points[ids[0]][j];
                v[j] = points[ids[2]][j] - points[ids[0]][j];
            }
            if (u[1] * v[2] == u[2] * v[1] && u[2] * v[0] == u[0] * v[2] && u[0] * v[1] == u[1] * v[0])
                continue;
            if (kept != offset)
                memcpy(mesh->indices + kept, ids, 3 * sizeof *ids);
            if (s->faces && kept - start != i)
                memcpy(s->faces[(kept - start) / 3], s->faces[i / 3], sizeof(RGB));
            kept += 3;
        }
        s->n_indices = kept - start;
        if (!s->n_indices)
            return FALSE;
    }
    mesh->n_indices = kept;
    return TRUE;
}

static gboolean normalize(IocMesh *mesh, Geometry *g, const Point ratios, gboolean automatic)
{
    Point *points = g->points;
    guint count = g->count;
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
    if (!drop_degenerate(mesh, g))
        return FALSE;
    /* A standalone marker can have no span on any axis. Keep its exact
     * axis values and center it, without inventing a range around DBL_MAX. */
    if (largest == G_MININT)
        largest = 0;
    for (guint j = 0; j < 3; j++)
        half[j] = ratios[j] ? ratios[j] : scalbn(span[j], exponents[j] - largest);
    if (automatic && MAX(MAX(half[0], half[1]), half[2]) > 4 * MIN(MIN(half[0], half[1]), half[2]))
        half[0] = half[1] = half[2] = 1;
    /* Fit the whole frame, not only the most distant sampled vertex. */
    double radius = hypot(hypot(half[0], half[1]), half[2]);
    if (!isfinite(radius))
        return FALSE;
    if (!radius)
        radius = 1;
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
    return drop_degenerate(mesh, g);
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

/* Compute normals on the original shared topology. Only then split colored
 * faces into independent corners; never smooth across unrelated solids. */
static gboolean finish_solids(IocMesh *mesh, Geometry *g)
{
    guint count = 0;
    gboolean split = FALSE;
    for (guint i = 0; i < g->n_solids; i++) {
        const Solid *s = &g->solids[i];
        if (mesh->draws)
            mesh->draws[i].n_indices = s->n_indices;
        split |= s->faces != NULL;
        count += s->faces ? s->n_indices : s->nx * s->ny;
    }
    if (count > MAX_VERTICES)
        return FALSE;
    smooth_normals(mesh, g->points);
    if (!split)
        return TRUE;
    float (*out)[9] = g_malloc_n(count, sizeof *out);
    guint base = 0;
    guint32 *index = mesh->indices;
    for (guint i = 0; i < g->n_solids; i++) {
        const Solid *s = &g->solids[i];
        if (s->faces) {
            for (guint j = 0; j < s->n_indices; j++) {
                memcpy(out[base], mesh->vertices[index[j]], sizeof *out);
                memcpy(out[base] + 3, s->faces[j / 3], sizeof(RGB));
                index[j] = base++;
            }
        } else {
            memcpy(out + base, mesh->vertices + s->first, s->nx * s->ny * sizeof *out);
            for (guint j = 0; j < s->n_indices; j++)
                index[j] = base + (index[j] - s->first);
            base += s->nx * s->ny;
        }
        index += s->n_indices;
    }
    g_free(mesh->vertices);
    mesh->vertices = out;
    mesh->n_vertices = count;
    return TRUE;
}

/* Template objects supply missing leaves, not replacements for whole objects.
 * Inspect only the relevant defaults; don't materialize copies of trace data. */
static yyjson_val *effective(yyjson_val *obj, yyjson_val *defaults, const char *key)
{
    yyjson_val *value = yyjson_obj_get(obj, key);
    if (!value || yyjson_is_null(value)) {
        yyjson_val *fallback = yyjson_obj_get(defaults, key);
        if (fallback)
            return fallback;
    }
    return value;
}

/* Fields not explicitly handled or decorative must be overridden. */
static gboolean defaults_ok(yyjson_val *obj, yyjson_val *defaults, const char *const *fields)
{
    if (!defaults)
        return TRUE;
    if (!object_ok(defaults) || !object_ok(obj))
        return FALSE;
    size_t i, n;
    yyjson_val *key, *value;
    yyjson_obj_foreach(defaults, i, n, key, value) {
        const char *name = yyjson_get_str(key);
        if (fields && g_strv_contains(fields, name))
            continue;
        yyjson_val *override = yyjson_obj_get(obj, name);
        if (!override || yyjson_is_null(override) ||
            (yyjson_is_obj(value) && yyjson_is_obj(override) && !defaults_ok(override, value, NULL)))
            return FALSE;
    }
    return TRUE;
}

static gboolean linear_axes(yyjson_val *object, yyjson_val *defaults)
{
    static const char *const decoration[] = {
        "type", "backgroundcolor", "showbackground", "gridcolor", "gridwidth", "linecolor", "linewidth",
        "ticks", "tickcolor", "tickfont", "zeroline", "zerolinecolor", "zerolinewidth", NULL
    };
    const char *keys[] = { "xaxis", "yaxis", "zaxis" };
    for (guint i = 0; i < 3; i++) {
        yyjson_val *axis = yyjson_obj_get(object, keys[i]), *base = yyjson_obj_get(defaults, keys[i]);
        yyjson_val *type = effective(axis, base, "type");
        if (!defaults_ok(axis, base, decoration) || (axis && !yyjson_is_obj(axis)) || yyjson_obj_get(axis, "rangebreaks") ||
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
    if (ink && !color(ink, a->ink))
        return FALSE;
    for (guint i = 0; i < 3; i++) {
        a->stroke[i] = .65f * a->ink[i] + .35f * bg[i];
        a->grid_color[i] = .22f * a->ink[i] + .78f * bg[i];
    }
    return (!stroke || color(stroke, a->stroke)) &&
           (!grid || parse_color(grid, a->grid_color, bg) || color(grid, a->grid_color)) && ticks(obj, a);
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

static yyjson_val *scene_object(yyjson_val *layout)
{
    yyjson_val *scene = yyjson_obj_get(layout, "scene");
    return yyjson_obj_size(scene) ? scene : yyjson_obj_get(layout, "scene1");
}

static gboolean scene_layout(yyjson_val *layout, IocMesh *mesh, Geometry *g,
                             const Point low, const Point high)
{
    IocScene *scene = &mesh->scene;
    yyjson_val *obj = scene_object(layout);
    yyjson_val *defaults = yyjson_obj_get(yyjson_obj_get(layout, "template"), "layout");
    yyjson_val *bg = effective(obj, scene_object(defaults), "bgcolor");
    if (!bg)
        bg = yyjson_obj_get(layout, "paper_bgcolor");
    if (!bg)
        bg = yyjson_obj_get(defaults, "paper_bgcolor");
    scene->background[0] = scene->background[1] = scene->background[2] = 1;
    yyjson_val *annotations = yyjson_obj_get(obj, "annotations");
    if (!object_ok(obj) || (bg && !color(bg, scene->background)) ||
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
    return normalize(mesh, g, sizes, automatic);
}

static gboolean layout_ok(yyjson_val *layout)
{
    if (!layout)
        return TRUE;
    if (!object_ok(layout) || !linear_axes(layout, NULL))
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
        if (seen || (!yyjson_equals_str(key, "scene") && !yyjson_equals_str(key, "scene1")))
            return FALSE;
        seen = TRUE;
    }
    static const char *const scene_fields[] = { "bgcolor", "xaxis", "yaxis", "zaxis", NULL };
    yyjson_val *theme = yyjson_obj_get(layout, "template"), *defaults = yyjson_obj_get(theme, "layout");
    if (!object_ok(theme) || !object_ok(defaults) || !object_ok(yyjson_obj_get(theme, "data")))
        return FALSE;
    yyjson_val *a = yyjson_obj_get(defaults, "scene"), *b = yyjson_obj_get(defaults, "scene1");
    if (!object_ok(a) || !object_ok(b) || (yyjson_obj_size(a) && yyjson_obj_size(b)))
        return FALSE;
    yyjson_val *scene = scene_object(layout), *base = scene_object(defaults);
    return defaults_ok(scene, base, scene_fields) && linear_axes(scene, base);
}

static gboolean scatter_modes_ok(yyjson_val *trace, yyjson_val *defaults)
{
    static const char *const lines[] = { "colorbar", "showscale", "dash", "shape", NULL };
    static const char *const markers[] = { "colorbar", "showscale", "symbol", "sizemode", "opacity", "line", NULL };
    static const char *const edges[] = { "colorbar", "showscale", NULL };
    yyjson_val *mode = yyjson_obj_get(trace, "mode");
    if (!yyjson_equals_str(mode, "markers")) {
        yyjson_val *line = yyjson_obj_get(trace, "line"), *base = yyjson_obj_get(defaults, "line");
        yyjson_val *dash = effective(line, base, "dash"), *shape = effective(line, base, "shape");
        if (!defaults_ok(line, base, lines) || (dash && !yyjson_equals_str(dash, "solid")) ||
            (shape && !yyjson_equals_str(shape, "linear")))
            return FALSE;
    }
    if (!yyjson_equals_str(mode, "lines")) {
        yyjson_val *marker = yyjson_obj_get(trace, "marker"), *base = yyjson_obj_get(defaults, "marker");
        yyjson_val *symbol = effective(marker, base, "symbol"), *size = effective(marker, base, "sizemode");
        yyjson_val *opacity = effective(marker, base, "opacity");
        double alpha;
        if (!defaults_ok(marker, base, markers) || (symbol && !yyjson_equals_str(symbol, "circle")) ||
            (size && !yyjson_equals_str(size, "diameter")) || (opacity && (!number(opacity, FALSE, &alpha) || alpha != 1)) ||
            !defaults_ok(yyjson_obj_get(marker, "line"), yyjson_obj_get(base, "line"), edges))
            return FALSE;
    }
    return TRUE;
}

static gboolean trace_ok(yyjson_val *trace, gboolean grid, gboolean samples, yyjson_val *defaults)
{
    /* Allow inert labels and presentation metadata, not arbitrary geometry,
     * transforms or styling. On a mesh, colorscale is unused without intensity. */
    static const char *const common[] = {
        "type", "scene", "visible", "opacity", "name", "uid", "ids", "meta",
        "customdata", "text", "hoverinfo", "hovertext", "hovertemplate", "hoverlabel", "uirevision",
        "legend", "legendgroup", "legendgrouptitle", "legendrank", "legendwidth", "showlegend",
        "showscale", "colorbar", NULL
    };
    static const char *const surface[] = { "surfacecolor", "colorscale", "cmin", "cmax", "zmin", "zmax", NULL };
    static const char *const mesh[] = {
        "i", "j", "k", "color", "facecolor", "vertexcolor", "intensity", "intensitymode", "colorscale", "cmin", "cmax", NULL
    };
    static const char *const scatter_fields[] = { "mode", "line", "marker", "zmin", "zmax", NULL };
    const char *const *fields = samples ? scatter_fields : grid ? surface : mesh;
    static const char *const disabled[] = {
        "hidesurface", "connectgaps", "reversescale", "autocolorscale", "transpose", NULL
    };
    if (!object_ok(defaults))
        return FALSE;
    yyjson_val *scene = effective(trace, defaults, "scene");
    yyjson_val *visible = effective(trace, defaults, "visible");
    yyjson_val *opacity = effective(trace, defaults, "opacity");
    double alpha;
    if ((scene && !yyjson_equals_str(scene, "scene") && !yyjson_equals_str(scene, "scene1")) ||
        (visible && !yyjson_is_true(visible)) ||
        (opacity && !yyjson_is_null(opacity) && (!number(opacity, FALSE, &alpha) || alpha != 1)))
        return FALSE;
    if (samples) {
        /* Scatter traces can inherit inert color limits from a surface. */
        yyjson_val *min = yyjson_obj_get(trace, "zmin"), *max = yyjson_obj_get(trace, "zmax");
        double a, b;
        if ((min || max) && (!number(min, FALSE, &a) || !number(max, FALSE, &b) || a > b))
            return FALSE;
    }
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
        if (g_str_equal(name, "x") || g_str_equal(name, "y") || g_str_equal(name, "z") ||
            g_strv_contains(common, name) || g_strv_contains(fields, name))
            continue;
        if (!g_strv_contains(disabled, name) || !yyjson_is_false(value))
            return FALSE;
    }
    yyjson_obj_foreach(defaults, i, n, key, value) {
        const char *name = yyjson_get_str(key);
        yyjson_val *override = yyjson_obj_get(trace, name);
        if (g_strv_contains(common, name) || (override && !yyjson_is_null(override)) ||
            (g_strv_contains(disabled, name) && yyjson_is_false(value)) ||
            (samples && (g_str_equal(name, "line") || g_str_equal(name, "marker"))))
            continue;
        /* The preview uses its own gradient, but never substitute it for transparency. */
        if (grid && g_str_equal(name, "colorscale")) {
            Stop stops[IOC_MAX_STOPS];
            if (colorscale(value, stops))
                continue;
        }
        return FALSE;
    }
    return !samples || scatter_modes_ok(trace, defaults);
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

gboolean ioc_mesh_candidate(yyjson_val *plot)
{
    yyjson_val *data = yyjson_obj_get(plot, "data"), *trace;
    if (!yyjson_arr_size(data) || yyjson_arr_size(data) > MAX_SOLIDS + MAX_SCATTER)
        return FALSE;
    guint solids = 0, samples = 0;
    size_t i, n;
    yyjson_arr_foreach(data, i, n, trace) {
        if (yyjson_obj_size(trace) > 128)
            return FALSE;
        yyjson_val *type = yyjson_obj_get(trace, "type");
        if (yyjson_equals_str(type, "scatter3d")) {
            yyjson_val *mode = yyjson_obj_get(trace, "mode");
            if (++samples > MAX_SCATTER || !(yyjson_equals_str(mode, "lines") || yyjson_equals_str(mode, "markers") ||
                                             yyjson_equals_str(mode, "lines+markers")))
                return FALSE;
        } else if (++solids > MAX_SOLIDS || !(yyjson_equals_str(type, "mesh3d") || yyjson_equals_str(type, "surface"))) {
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean add_scatter(yyjson_val *data, yyjson_val *layout, IocMesh *mesh, Geometry *g, GArray *paths)
{
    static const char *const fields[] = { "colorscale", "cmin", "cmax", "showscale", "colorbar", NULL };
    guint budget = MAX_SAMPLES;
    gboolean used_axis = FALSE;
    size_t i, n;
    yyjson_val *trace;
    yyjson_arr_foreach(data, i, n, trace) {
        if (!yyjson_equals_str(yyjson_obj_get(trace, "type"), "scatter3d"))
            continue;
        yyjson_val *ref = yyjson_obj_get(yyjson_obj_get(trace, "marker"), "coloraxis"), *axis = NULL;
        if (ref) {
            /* No implicit cross-trace range: only one consumer of this axis. */
            static const char *const decoration[] = { "colorbar", "showscale", NULL };
            yyjson_val *defaults = yyjson_obj_get(yyjson_obj_get(layout, "template"), "layout");
            axis = yyjson_obj_get(layout, "coloraxis");
            if (used_axis || !yyjson_equals_str(ref, "coloraxis") || !fields_ok(axis, fields) ||
                !defaults_ok(axis, yyjson_obj_get(defaults, "coloraxis"), decoration) || !yyjson_obj_get(axis, "colorscale"))
                return FALSE;
            used_axis = TRUE;
        }
        if (!scatter(trace, axis, mesh, g, paths, &budget))
            return FALSE;
    }
    return TRUE;
}

IocMesh *ioc_mesh_decode(yyjson_val *plot)
{
    yyjson_val *data = yyjson_obj_get(plot, "data");
    yyjson_val *layout = yyjson_obj_get(plot, "layout");
    yyjson_val *config = yyjson_obj_get(plot, "config");
    if (!ioc_mesh_candidate(plot) || yyjson_obj_size(plot) != 1u + !!layout + !!config ||
        (config && !yyjson_is_obj(config)) || !bounded_depth(plot, 32) || !layout_ok(layout))
        return NULL;

    g_autoptr(IocMesh) mesh = g_new0(IocMesh, 1);
    g_auto(Geometry) g = { 0 };
    yyjson_val *templates = yyjson_obj_get(yyjson_obj_get(layout, "template"), "data");
    guint occurrences[3] = { 0 };
    size_t i, n;
    yyjson_val *trace;
    yyjson_arr_foreach(data, i, n, trace) {
        yyjson_val *type = yyjson_obj_get(trace, "type");
        gboolean grid = yyjson_equals_str(type, "surface"), samples = yyjson_equals_str(type, "scatter3d");
        /* Plotly cycles each type's defaults independently, in source order. */
        yyjson_val *entries = yyjson_obj_get(templates, yyjson_get_str(type));
        if (entries && !yyjson_is_arr(entries))
            return NULL;
        size_t count = yyjson_arr_size(entries);
        guint kind = samples ? 2 : grid ? 1 : 0;
        yyjson_val *defaults = count ? yyjson_arr_get(entries, occurrences[kind]++ % count) : NULL;
        if (!trace_ok(trace, grid, samples, defaults) || (!samples && !add_solid(trace, grid, mesh, &g)))
            return NULL;
    }
    /* Keep potentially large typed face-color decoding separate from both
     * coordinate columns and scatter storage. No split buffer for ordinary meshes. */
    mesh->vertices = g_malloc0_n(mesh->n_vertices, sizeof *mesh->vertices);
    for (guint k = 0; k < g.n_solids; k++) {
        if (!paint(&g, k, mesh))
            return NULL;
    }
    g_autoptr(GArray) paths = NULL;
    if (g.n_solids < yyjson_arr_size(data)) {
        paths = g_array_new(FALSE, FALSE, sizeof(Path));
        if (!add_scatter(data, layout, mesh, &g, paths))
            return NULL;
    }
    Point low, high;
    for (guint j = 0; j < 3; j++) {
        low[j] = high[j] = g.points[0][j];
        for (guint k = 1; k < g.count; k++) {
            low[j] = MIN(low[j], g.points[k][j]);
            high[j] = MAX(high[j], g.points[k][j]);
        }
    }
    if (!scene_layout(layout, mesh, &g, low, high))
        return NULL;
    if (paths && !pack_scatter(mesh, &g, paths))
        return NULL;
    if (g.n_solids && !finish_solids(mesh, &g))
        return NULL;
    mesh->indices = g_renew(guint32, mesh->indices, mesh->n_indices);
    return g_steal_pointer(&mesh);
}
