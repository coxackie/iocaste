#include "guides.h"

#include <math.h>
#include <string.h>

typedef struct { float x, y; } Pixel;

/* Match the vertex shader, except for GTK's downward Y and logical pixels. */
static Pixel project(const IocView *view, const float point[3])
{
    float eye[3] = { 0 };
    for (guint i = 0; i < 3; i++) {
        for (guint j = 0; j < 3; j++)
            eye[i] += view->rotation[j * 3 + i] * point[j];
    }
    float w = 1 - view->perspective * eye[2];
    const float *p = view->projection;
    return (Pixel){ (1 + p[2] + p[0] * eye[0] / w) * .5f * view->width,
                    (1 - p[3] - p[1] * eye[1] / w) * .5f * view->height };
}

static void segment(IocSegment *out, const float start[3], guint axis, const IocScene *scene,
                    const float color[3], float width)
{
    memcpy(out->start, start, sizeof out->start);
    memcpy(out->end, start, sizeof out->end);
    out->end[axis] = scene->axes[axis].half;
    memcpy(out->rgb, color, sizeof out->rgb);
    out->width = width;
}

/* Choose an outer edge, not just whichever corner is closest to the eye.
 * Prefer X and Y along the bottom silhouette, Z on the left. With perspective
 * the four projected edges of one axis need not even be parallel. */
static int select_edge(IocView *view, const Pixel corners[8], guint axis)
{
    int chosen = -1;
    float best = -G_MAXFLOAT;
    for (guint i = 0; i < 8; i++) {
        if (i & (1u << axis))
            continue;
        Pixel a = corners[i], b = corners[i | (1u << axis)];
        float dx = b.x - a.x, dy = b.y - a.y, length = hypotf(dx, dy);
        if (length < 2)
            continue;
        float nx = -dy / length, ny = dx / length;
        float min = 0, max = 0;
        for (guint j = 0; j < 8; j++) {
            float distance = nx * (corners[j].x - a.x) + ny * (corners[j].y - a.y);
            min = MIN(min, distance);
            max = MAX(max, distance);
        }
        if (max > .05f && min < -.05f)
            continue;
        if (max > -min) {
            nx = -nx;
            ny = -ny;
        }
        float score = (axis == 2 ? -nx : ny) + .1f * MIN(length / 100, 1.f);
        if (score > best) {
            best = score;
            chosen = i;
            view->edges[axis].nx = nx;
            view->edges[axis].ny = ny;
        }
    }
    return chosen;
}

static guint grid(const IocView *view, const IocScene *scene, guint axis, IocSegment *lines)
{
    const IocAxis *a = &scene->axes[axis];
    guint n = 0;
    for (guint t = 0; t < a->n_ticks; t++) {
        /* A boundary grid line would fight with the frame at equal depth. */
        if (scene->boxed && (a->ticks[t].fraction == 0 || a->ticks[t].fraction == 1))
            continue;
        for (guint j = 0; j < 3; j++) {
            if (j == axis || !scene->axes[j].half)
                continue;
            /* One line on each of the two back walls swept by this tick. */
            guint k = 3 - axis - j;
            float start[3];
            start[axis] = a->half * (2 * a->ticks[t].fraction - 1);
            start[j] = -scene->axes[j].half;
            start[k] = (view->rotation[k * 3 + 2] > 0 ? -1 : 1) * scene->axes[k].half;
            segment(&lines[n++], start, j, scene, a->grid_color, .8f);
        }
    }
    return n;
}

static void label_style(PangoLayout *layout, gboolean title, int width)
{
    g_autoptr(PangoFontDescription) font = pango_font_description_new();
    pango_font_description_set_absolute_size(font, (title ? 13 : 12) * PANGO_SCALE);
    pango_font_description_set_weight(font, title ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_ellipsize(layout, title ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
    pango_layout_set_width(layout, title ? MIN(240, width / 4) * PANGO_SCALE : -1);
}

guint ioc_guides_prepare(IocView *view, const IocScene *scene, const IocCamera *camera,
                         GtkWidget *area, IocSegment lines[IOC_MAX_GUIDES])
{
    int width = gtk_widget_get_width(area), height = gtk_widget_get_height(area);
    float side = MIN(width, height);
    float s = sinf(camera->azimuth), c = cosf(camera->azimuth);
    float v = sinf(camera->elevation), h = cosf(camera->elevation);
    /* Column major, world +Z up and positive eye Z towards the viewer. */
    *view = (IocView){ .rotation = { c, -s*v, s*h, s, c*v, -c*h, 0, h, v },
                       .projection = { side / width, side / height, 0, 0 }, .perspective = scene->perspective,
                       .width = width, .height = height };
    float corners[8][3], extent_x = 0, extent_y = 0;
    Pixel pixels[8];
    for (guint i = 0; i < 8; i++) {
        for (guint j = 0; j < 3; j++)
            corners[i][j] = (i & (1u << j) ? 1 : -1) * scene->axes[j].half;
        pixels[i] = project(view, corners[i]);
        extent_x = MAX(extent_x, fabsf(2 * pixels[i].x - width) / side);
        extent_y = MAX(extent_y, fabsf(2 * pixels[i].y - height) / side);
    }
    /* Measure titles on the selected sides, so a long Z title can move the
     * frame to the right rather than shrinking it on both sides. */
    g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(area, NULL);
    label_style(layout, TRUE, width);
    float left = 12, right = 12, top = 12, bottom = 12;
    guint n = 0;
    for (guint j = 0; j < 3; j++) {
        const IocAxis *a = &scene->axes[j];
        if (!a->half)
            continue;
        if (a->visible && a->grid)
            n += grid(view, scene, j, lines + n);
        int selected = a->visible ? select_edge(view, pixels, j) : -1;
        if (selected >= 0) {
            view->edges[j].visible = TRUE;
            memcpy(view->edges[j].start, corners[selected], sizeof corners[selected]);
            float nx = view->edges[j].nx, ny = view->edges[j].ny;
            float mx = a->labels ? 31 : 10, my = a->labels ? 25 : 10;
            if (*a->title) {
                int w, h;
                pango_layout_set_text(layout, a->title, -1);
                pango_layout_get_pixel_size(layout, &w, &h);
                float gap = (a->labels ? 27 : 9) + .5f * (fabsf(nx) * w + fabsf(ny) * h);
                mx = MAX(mx, .5f * w + fabsf(nx) * gap + 5);
                my = MAX(my, .5f * h + fabsf(ny) * gap + 5);
            }
            /* Ease the margin across sign changes instead of abruptly jumping
             * the camera when a projected edge crosses horizontal or vertical. */
            left = MAX(left, mx * CLAMP(1 - 3 * nx, 0, 1));
            right = MAX(right, mx * CLAMP(1 + 3 * nx, 0, 1));
            top = MAX(top, my * CLAMP(1 - 3 * ny, 0, 1));
            bottom = MAX(bottom, my * CLAMP(1 + 3 * ny, 0, 1));
        }
        for (int i = 0; i < 8; i++) {
            if (i & (1 << j))
                continue;
            gboolean axis = selected == i && a->line;
            if (scene->boxed || axis)
                segment(&lines[n++], corners[i], j, scene, a->stroke, axis ? 1.f : .75f);
        }
    }
    float fit_x = MAX(.5f * width, width - left - right) / MAX(.1f, extent_x);
    float fit_y = MAX(.5f * height, height - top - bottom) / MAX(.1f, extent_y);
    float scale = MIN(MIN(fit_x, fit_y), 1.5f * side) * camera->zoom;
    view->projection[0] = scale / width;
    view->projection[1] = scale / height;
    view->projection[2] = (camera->x * side + left - right) / width;
    view->projection[3] = (camera->y * side + bottom - top) / height;
    return n;
}

typedef struct {
    PangoLayout *layout;
    GtkSnapshot *snapshot;
    graphene_rect_t boxes[3 * (IOC_MAX_TICKS + 1)];
    guint n;
} Labels;

static void draw_label(Labels *labels, const IocView *view, guint axis, Pixel p, float gap,
                       const GdkRGBA *color, const char *text)
{
    if (!*text)
        return;
    pango_layout_set_text(labels->layout, text, -1);
    int w, h;
    pango_layout_get_pixel_size(labels->layout, &w, &h);
    float nx = view->edges[axis].nx, ny = view->edges[axis].ny;
    float offset = gap + .5f * (fabsf(nx) * w + fabsf(ny) * h);
    float x = roundf(p.x + nx * offset - .5f * w);
    float y = roundf(p.y + ny * offset - .5f * h);
    if (x < 0 || x + w > view->width || y < 0 || y + h > view->height)
        return;
    graphene_rect_t box = GRAPHENE_RECT_INIT(x - 2, y - 1, w + 4, h + 2);
    for (guint i = 0; i < labels->n; i++) {
        if (graphene_rect_intersection(&box, &labels->boxes[i], NULL))
            return;
    }
    labels->boxes[labels->n++] = box;
    gtk_snapshot_save(labels->snapshot);
    gtk_snapshot_translate(labels->snapshot, &GRAPHENE_POINT_INIT(x, y));
    gtk_snapshot_append_layout(labels->snapshot, labels->layout, color);
    gtk_snapshot_restore(labels->snapshot);
}

void ioc_guides_snapshot(const IocView *view, const IocScene *scene, GtkWidget *area, GtkSnapshot *snapshot)
{
    g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(area, NULL);
    Labels labels = { .layout = layout, .snapshot = snapshot };
    /* Give titles priority. Crowded numerical labels can disappear, not collide
     * or move away from their marks. Text is literal, never Pango markup. */
    for (int title = 1; title >= 0; title--) {
        label_style(layout, title, view->width);
        for (guint j = 0; j < 3; j++) {
            if (!view->edges[j].visible)
                continue;
            const IocAxis *a = &scene->axes[j];
            GdkRGBA ink = { a->ink[0], a->ink[1], a->ink[2], 1 };
            float point[3];
            memcpy(point, view->edges[j].start, sizeof point);
            if (title) {
                point[j] = 0;
                draw_label(&labels, view, j, project(view, point), a->labels ? 27 : 9, &ink, a->title);
                continue;
            }
            float angle = atan2f(view->edges[j].ny, view->edges[j].nx) * 180 / G_PI;
            for (guint t = 0; t < a->n_ticks; t++) {
                point[j] = a->half * (2 * a->ticks[t].fraction - 1);
                Pixel p = project(view, point);
                if (a->marks) {
                    gtk_snapshot_save(snapshot);
                    gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(p.x, p.y));
                    gtk_snapshot_rotate(snapshot, angle);
                    gtk_snapshot_append_color(snapshot, &ink,
                        &GRAPHENE_RECT_INIT(a->marks < 0 ? -4 : 0, -.5f, 4, 1));
                    gtk_snapshot_restore(snapshot);
                }
                if (a->labels)
                    draw_label(&labels, view, j, p, a->marks > 0 ? 6 : 3, &ink, a->ticks[t].text);
            }
        }
    }
}
