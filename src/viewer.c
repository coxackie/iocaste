#include "viewer.h"
#include "window.h"
#include "guides.h"
#include "image.h"
#include "results.h"
#include "nbjson.h"

#include <epoxy/gl.h>
#include <math.h>
#include <string.h>

#define MIB (1024u * 1024u)
#define MAX_ENCODED (16 * MIB)
#define MAX_SNAPSHOTS (32 * MIB)
#define MAX_GEOMETRY (128 * MIB)
#define PARSE_POOL (32 * MIB)
#define MAX_MESH_STAGE (32 * MIB)
#define FIXED_GEOMETRY (sizeof(IocMesh) + IOC_MAX_GUIDES * sizeof(IocSegment))
#define PALETTE_BYTES (IOC_MAX_STOPS * sizeof(float[4]))
#define MAX_PENDING 32
#define MAX_WORKERS 2
#define MAX_VIEWERS 16


typedef struct {
    GLuint program, vao[2], buffers[3];
    GLint rotation, projection, perspective, screen, n_stops, line_pass;
} Pipeline;

typedef struct {
    IocMesh *mesh;
    Pipeline gl, lines, markers;
    IocCamera camera, start;
    IocView view;
    gboolean pan, wheel_zoom, adjusted, failed, export_pending;
    GdkDevice *keyboard;
    gulong watch, modifiers;
} Viewer;

/* GTK composites upright text over the GL depth-tested frame. */
typedef struct {
    GtkGLArea parent;
    GtkWidget *menu;
    gboolean slide;
} IocPlotArea;
typedef GtkGLAreaClass IocPlotAreaClass;
G_DEFINE_TYPE(IocPlotArea, ioc_plot_area, GTK_TYPE_GL_AREA)

static void plot_snapshot(GtkWidget *area, GtkSnapshot *snapshot)
{
    GTK_WIDGET_CLASS(ioc_plot_area_parent_class)->snapshot(area, snapshot);
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    if (!viewer || !viewer->mesh || viewer->failed || !viewer->view.width)
        return;
    gtk_snapshot_save(snapshot);
    gtk_snapshot_scale(snapshot, (float)gtk_widget_get_width(area) / viewer->view.width,
                       (float)gtk_widget_get_height(area) / viewer->view.height);
    gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT(0, 0, viewer->view.width, viewer->view.height));
    ioc_guides_snapshot(&viewer->view, &viewer->mesh->scene, area, snapshot);
    gtk_snapshot_pop(snapshot);
    gtk_snapshot_restore(snapshot);
}

static void plot_menu(IocPlotArea *area, int x, int y)
{
    if (!area->menu) {
        g_autoptr(GMenu) model = g_menu_new();
        g_menu_append(model, "Export as PNG…", "plot.export");
        area->menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(model));
        gtk_popover_set_has_arrow(GTK_POPOVER(area->menu), FALSE);
        gtk_widget_set_parent(area->menu, GTK_WIDGET(area));
    }
    gtk_popover_set_pointing_to(GTK_POPOVER(area->menu), &(GdkRectangle){ x, y, 1, 1 });
    gtk_popover_popup(GTK_POPOVER(area->menu));
}

static void context_click(GtkGestureClick *gesture, int n, double x, double y, IocPlotArea *area)
{
    (void)n;
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    gtk_widget_grab_focus(GTK_WIDGET(area));
    plot_menu(area, x, y);
}

static gboolean context_key(GtkWidget *widget, GVariant *args, gpointer data)
{
    (void)args;
    (void)data;
    if (((IocPlotArea *)widget)->slide)
        return FALSE;
    plot_menu((IocPlotArea *)widget, gtk_widget_get_width(widget) / 2, gtk_widget_get_height(widget) / 2);
    return TRUE;
}

static void plot_dispose(GObject *object)
{
    IocPlotArea *area = (IocPlotArea *)object;
    g_clear_pointer(&area->menu, gtk_widget_unparent);
    G_OBJECT_CLASS(ioc_plot_area_parent_class)->dispose(object);
}

static void request_export(GtkWidget *area, const char *action, GVariant *parameter)
{
    (void)action;
    (void)parameter;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    if (viewer && !viewer->failed && gtk_widget_get_mapped(area)) {
        /* Closing the popover can invalidate the plot's allocation. Take the
         * next complete frame rather than snapshotting halfway through layout. */
        viewer->export_pending = TRUE;
        gtk_widget_queue_draw(area);
    }
}

static void ioc_plot_area_class_init(IocPlotAreaClass *klass)
{
    GtkWidgetClass *widget = GTK_WIDGET_CLASS(klass);
    G_OBJECT_CLASS(klass)->dispose = plot_dispose;
    widget->snapshot = plot_snapshot;
    gtk_widget_class_set_accessible_role(widget, GTK_ACCESSIBLE_ROLE_IMG);
    gtk_widget_class_install_action(widget, "plot.export", NULL, request_export);
    gtk_widget_class_add_binding(widget, GDK_KEY_Menu, 0, context_key, NULL);
    gtk_widget_class_add_binding(widget, GDK_KEY_F10, GDK_SHIFT_MASK, context_key, NULL);
}

static void ioc_plot_area_init(IocPlotArea *area)
{
    gtk_widget_set_focusable(GTK_WIDGET(area), TRUE);
}

static IocCamera home_camera(const IocScene *scene)
{
    return (IocCamera){ .azimuth = scene->azimuth, .elevation = scene->elevation, .zoom = 1 };
}

typedef struct {
    GtkWidget *panel; /* Weak, used only on the GTK thread. */
    char *json;
    gsize len, pool, staging;
    GWeakRef column;
    void (*settled)(GtkWidget *);
} Job;

static GQueue pending = G_QUEUE_INIT;
static guint active, viewers;
static gsize snapshots, reserved;

/* Both targets supply a current context, depth attachment and physical viewport. */
static const char vertex[] =
    "layout(location=0) in vec3 position;\n"
    "layout(location=1) in vec3 color; layout(location=2) in vec3 normal;\n"
    "uniform mat3 rotation; uniform vec4 projection; uniform float perspective;\n"
    "out vec3 eye; out vec3 rgb; out vec3 shading;\n"
    "void main() {\n"
    "    eye = rotation * position; rgb = color; shading = rotation * normal;\n"
    "    float w = 1.0 - perspective * eye.z;\n"
    "    gl_Position = vec4(eye.xy * projection.xy + projection.zw * w, -0.5 * eye.z, w);\n"
    "}\n";

/* A 4 KiB std140 block fits GL 3.3 and GLES 3.0 even with only 224
 * ordinary fragment uniform vectors. Match interpolate() at repeated stops. */
static const char palette[] =
    "layout(std140) uniform Palette { vec4 stops[" G_STRINGIFY(IOC_MAX_STOPS) "]; };\n"
    "uniform int count;\n"
    "vec3 paint(vec3 value) {\n"
    "    if (count == 0) return value;\n"
    "    float t = clamp(value.x, 0.0, 1.0);\n"
    "    int a = 0, b = count;\n"
    "    for (int i = 0; i < 8 && b - a > 1; i++) {\n"
    "        int mid = (a + b) / 2;\n"
    "        if (stops[mid].w <= t) a = mid; else b = mid;\n"
    "    }\n"
    "    vec4 lo = stops[a];\n"
    "    if (b == count) return lo.rgb;\n"
    "    vec4 hi = stops[b];\n"
    "    return mix(lo.rgb, hi.rgb, (t - lo.w) / (hi.w - lo.w));\n"
    "}\n";

static const char fragment[] =
    "in vec3 eye; in vec3 rgb; in vec3 shading; out vec4 pixel;\n"
    "void main() {\n"
    "    vec3 face = cross(dFdx(eye), dFdy(eye));\n"
    "    vec3 normal = face * inversesqrt(max(dot(face, face), 1e-30));\n"
    "    vec3 n = shading * sign(dot(normal, shading));\n"
    "    vec3 blended = mix(normal, n, smoothstep(0.25, 0.9, dot(n, normal)));\n"
    "    normal = blended * inversesqrt(max(dot(blended, blended), 1e-30));\n"
    "    vec3 light = normalize(vec3(-0.4, 0.6, 0.8));\n"
    "    pixel = vec4(paint(rgb) * (0.35 + 0.82 * abs(dot(normal, light))), 1.0);\n"
    "}\n";

/* GL and GLES may only support one-pixel GL_LINES. Expand each segment
 * to a quad in physical screen coordinates, with round antialiased ends. */
static const char line_vertex[] =
    "layout(location=0) in vec3 start; layout(location=1) in vec3 endPoint;\n"
    "layout(location=2) in vec3 color; layout(location=3) in float width;\n"
    "uniform mat3 rotation; uniform vec4 projection; uniform float perspective; uniform vec3 screen;\n"
    "out vec3 rgb; out vec2 local; flat out vec4 segment;\n"
    "void main() {\n"
    "    vec3 a = rotation * start, b = rotation * endPoint;\n"
    "    a /= 1.0 - perspective * a.z; b /= 1.0 - perspective * b.z;\n"
    "    vec2 delta = (b.xy - a.xy) * projection.xy * screen.xy;\n"
    "    float len = length(delta), radius = 0.5 * width * screen.z;\n"
    "    vec2 dir = delta / max(len, 1e-8);\n"
    "    float pad = radius + 0.5;\n"
    "    local = vec2(gl_VertexID < 2 ? -pad : len + pad, (gl_VertexID % 2 == 0) ? -pad : pad);\n"
    "    vec2 shift = dir * local.x + vec2(-dir.y, dir.x) * local.y;\n"
    "    gl_Position = vec4(a.xy * projection.xy + projection.zw + shift / screen.xy, 0.0, 1.0);\n"
    "    segment = vec4(len, radius, a.z, b.z); rgb = color;\n"
    "}\n";

static const char line_fragment[] =
    "in vec3 rgb; in vec2 local; flat in vec4 segment; out vec4 pixel;\n"
    "uniform int linePass;\n"
    "void main() {\n"
    "    float along = clamp(local.x, 0.0, segment.x);\n"
    "    float dist = length(vec2(local.x - along, local.y));\n"
    "    float alpha = clamp(segment.y + 0.5 - dist, 0.0, min(1.0, 2.0 * segment.y));\n"
    "    if (alpha <= 0.0) discard;\n"
    "    bool core = alpha >= min(1.0, segment.y);\n"
    "    if (linePass != 0 && core != (linePass == 1)) discard;\n"
    "    float z = mix(segment.z, segment.w, along / max(segment.x, 1e-8));\n"
    "    gl_FragDepth = 0.5 - 0.25 * z;\n"
    "    pixel = vec4(rgb * alpha, alpha);\n"
    "}\n";

/* Expand after projection so the diameter is independent of depth and zoom.
 * The whole disc has its center's depth; the edge lies inside the diameter. */
static const char marker_vertex[] =
    "layout(location=0) in vec3 center; layout(location=1) in vec3 color;\n"
    "layout(location=2) in float diameter; layout(location=3) in vec3 edgeColor;\n"
    "layout(location=4) in float edgeWidth;\n"
    "uniform mat3 rotation; uniform vec4 projection; uniform float perspective; uniform vec3 screen;\n"
    "out vec2 local; flat out vec4 fill; flat out vec4 rim;\n"
    "void main() {\n"
    "    vec3 eye = rotation * center;\n"
    "    eye /= 1.0 - perspective * eye.z;\n"
    "    float radius = 0.5 * diameter * screen.z, pad = max(radius, 0.5) + 0.5;\n"
    "    local = vec2(gl_VertexID < 2 ? -pad : pad, (gl_VertexID % 2 == 0) ? -pad : pad);\n"
    "    gl_Position = vec4(eye.xy * projection.xy + projection.zw + local / screen.xy, -0.5 * eye.z, 1.0);\n"
    "    fill = vec4(color, radius); rim = vec4(edgeColor, max(0.0, radius - edgeWidth * screen.z));\n"
    "}\n";

static const char marker_fragment[] =
    "in vec2 local; flat in vec4 fill; flat in vec4 rim; out vec4 pixel;\n"
    "float coverage(float r, float d) {\n"
    "    return clamp(max(r, 0.5) + 0.5 - d, 0.0, 1.0) * min(1.0, 4.0 * r * r);\n"
    "}\n"
    "void main() {\n"
    "    float d = length(local), alpha = coverage(fill.w, d);\n"
    "    if (alpha <= 0.0) discard;\n"
    "    float inner = coverage(rim.w, d);\n"
    "    pixel = vec4(fill.rgb * inner + rim.rgb * (alpha - inner), alpha);\n"
    "}\n";

static gboolean attach(GLuint program, GLenum type, const char *version, const char *source)
{
    GLuint shader = glCreateShader(type);
    if (!shader)
        return FALSE;
    const char *parts[] = { version, source };
    glShaderSource(shader, 2, parts, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok)
        glAttachShader(program, shader);
    glDeleteShader(shader);
    return ok;
}

static gboolean vertex_buffer(Pipeline *gl, guint slot)
{
    glGenVertexArrays(1, &gl->vao[slot]);
    glGenBuffers(1, &gl->buffers[slot]);
    if (!gl->vao[slot] || !gl->buffers[slot])
        return FALSE;
    glBindVertexArray(gl->vao[slot]);
    glBindBuffer(GL_ARRAY_BUFFER, gl->buffers[slot]);
    return glGetError() == GL_NO_ERROR;
}

static gboolean pipeline(Pipeline *gl, GdkGLAPI api, const char *vs, const char *fs)
{
    const char *version = api == GDK_GL_API_GLES
        ? "#version 300 es\nprecision highp float;\n" : "#version 330 core\n";
    gl->program = glCreateProgram();
    if (!gl->program || !attach(gl->program, GL_VERTEX_SHADER, version, vs) ||
        !attach(gl->program, GL_FRAGMENT_SHADER, version, fs))
        return FALSE;
    glLinkProgram(gl->program);
    GLint ok = 0;
    glGetProgramiv(gl->program, GL_LINK_STATUS, &ok);
    if (!ok)
        return FALSE;
    gl->rotation = glGetUniformLocation(gl->program, "rotation");
    gl->projection = glGetUniformLocation(gl->program, "projection");
    gl->perspective = glGetUniformLocation(gl->program, "perspective");
    return gl->rotation >= 0 && gl->projection >= 0 && gl->perspective >= 0 && vertex_buffer(gl, 0);
}

static gboolean upload_solid(Pipeline *gl, GdkGLAPI api, const IocMesh *mesh)
{
    g_autofree char *fs = g_strconcat(mesh->n_draws ? palette : "vec3 paint(vec3 v) { return v; }\n", fragment, NULL);
    if (!pipeline(gl, api, vertex, fs))
        return FALSE;
    if (mesh->n_draws) {
        gl->n_stops = glGetUniformLocation(gl->program, "count");
        glGenBuffers(1, &gl->buffers[2]);
        if (gl->n_stops < 0 || !gl->buffers[2])
            return FALSE;
        glBindBuffer(GL_UNIFORM_BUFFER, gl->buffers[2]);
        glBufferData(GL_UNIFORM_BUFFER, PALETTE_BYTES, NULL, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }
    glGenBuffers(1, &gl->buffers[1]);
    if (!gl->buffers[1])
        return FALSE;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl->buffers[1]);
    if (glGetError() != GL_NO_ERROR)
        return FALSE;
    glBufferData(GL_ARRAY_BUFFER, mesh->n_vertices * sizeof *mesh->vertices, mesh->vertices, GL_STATIC_DRAW);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh->n_indices * sizeof *mesh->indices, mesh->indices, GL_STATIC_DRAW);
    for (guint i = 0; i < 3; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 3, GL_FLOAT, GL_FALSE, sizeof *mesh->vertices, (void *)(i * 3 * sizeof(float)));
    }
    return glGetError() == GL_NO_ERROR;
}

static void instance_attribute(GLuint index, GLint size, GLsizei stride, gsize offset)
{
    glEnableVertexAttribArray(index);
    glVertexAttribPointer(index, size, GL_FLOAT, GL_FALSE, stride, (void *)offset);
    glVertexAttribDivisor(index, 1);
}

static void line_attributes(void)
{
    instance_attribute(0, 3, sizeof(IocSegment), G_STRUCT_OFFSET(IocSegment, start));
    instance_attribute(1, 3, sizeof(IocSegment), G_STRUCT_OFFSET(IocSegment, end));
    instance_attribute(2, 3, sizeof(IocSegment), G_STRUCT_OFFSET(IocSegment, rgb));
    instance_attribute(3, 1, sizeof(IocSegment), G_STRUCT_OFFSET(IocSegment, width));
}

static gboolean upload_lines(Pipeline *gl, GdkGLAPI api, const IocMesh *mesh)
{
    if (!pipeline(gl, api, line_vertex, line_fragment))
        return FALSE;
    gl->screen = glGetUniformLocation(gl->program, "screen");
    gl->line_pass = glGetUniformLocation(gl->program, "linePass");
    if (gl->line_pass < 0)
        return FALSE;
    /* Separate draws on both GL 3.3 and GLES 3.0, without base-instance support. */
    glBufferData(GL_ARRAY_BUFFER, IOC_MAX_GUIDES * sizeof(IocSegment), NULL, GL_DYNAMIC_DRAW);
    line_attributes();
    if (mesh->n_segments) {
        if (!vertex_buffer(gl, 1))
            return FALSE;
        glBufferData(GL_ARRAY_BUFFER, mesh->n_segments * sizeof(IocSegment), mesh->segments, GL_STATIC_DRAW);
        line_attributes();
    }
    return glGetError() == GL_NO_ERROR && gl->screen >= 0;
}

static gboolean upload_markers(Pipeline *gl, GdkGLAPI api, const IocMesh *mesh)
{
    if (!pipeline(gl, api, marker_vertex, marker_fragment))
        return FALSE;
    gl->screen = glGetUniformLocation(gl->program, "screen");
    glBufferData(GL_ARRAY_BUFFER, mesh->n_markers * sizeof(IocMarker), mesh->markers, GL_STATIC_DRAW);
    instance_attribute(0, 3, sizeof(IocMarker), G_STRUCT_OFFSET(IocMarker, center));
    instance_attribute(1, 3, sizeof(IocMarker), G_STRUCT_OFFSET(IocMarker, rgb));
    instance_attribute(2, 1, sizeof(IocMarker), G_STRUCT_OFFSET(IocMarker, diameter));
    instance_attribute(3, 3, sizeof(IocMarker), G_STRUCT_OFFSET(IocMarker, edge_rgb));
    instance_attribute(4, 1, sizeof(IocMarker), G_STRUCT_OFFSET(IocMarker, edge_width));
    return glGetError() == GL_NO_ERROR && gl->screen >= 0;
}

static gboolean upload(Viewer *viewer, GdkGLAPI api)
{
    const IocMesh *mesh = viewer->mesh;
    /* Only the guide pipeline is common to every scene. */
    gboolean ok = (!mesh->n_indices || upload_solid(&viewer->gl, api, mesh)) &&
                  upload_lines(&viewer->lines, api, mesh) &&
                  (!mesh->n_markers || upload_markers(&viewer->markers, api, mesh));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return glGetError() == GL_NO_ERROR && ok;
}

static void release_pipeline(Pipeline *gl)
{
    if (!gl->program)
        return;
    glDeleteVertexArrays(2, gl->vao);
    glDeleteBuffers(G_N_ELEMENTS(gl->buffers), gl->buffers);
    glDeleteProgram(gl->program);
}

static void release_gl(Viewer *viewer)
{
    glUseProgram(0);
    release_pipeline(&viewer->gl);
    release_pipeline(&viewer->lines);
    release_pipeline(&viewer->markers);
}

static void unrealize(GtkGLArea *area, Viewer *viewer)
{
    GdkGLContext *context = gtk_gl_area_get_context(area);
    if (context && (viewer->gl.program || viewer->lines.program || viewer->markers.program)) {
        gdk_gl_context_make_current(context);
        if (gdk_gl_context_get_current() == context)
            release_gl(viewer);
    }
    viewer->gl = viewer->lines = viewer->markers = (Pipeline){ 0 };
}

/* Never unparent a GLArea during realization or a snapshot. */
static gboolean fallback(gpointer data)
{
    GtkWidget *area = data, *frame = gtk_widget_get_parent(area);
    GtkWidget *panel = frame ? gtk_widget_get_parent(frame) : NULL;
    if (panel) {
        gtk_widget_set_visible(gtk_widget_get_next_sibling(frame), TRUE);
        if (!((IocPlotArea *)area)->slide) {
            gtk_box_remove(GTK_BOX(panel), gtk_widget_get_last_child(panel));
            gtk_box_remove(GTK_BOX(panel), gtk_widget_get_prev_sibling(frame));
        }
        gtk_box_remove(GTK_BOX(panel), frame);
    }
    return G_SOURCE_REMOVE;
}

static void fail(GtkGLArea *area, Viewer *viewer)
{
    if (!viewer->failed) {
        viewer->failed = TRUE;
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, fallback, g_object_ref(area), g_object_unref);
    }
}

static gboolean supported_gl(GdkGLContext *context)
{
    int major = 0, minor = 0;
    if (context)
        gdk_gl_context_get_version(context, &major, &minor);
    return major > 3 || (major == 3 && (minor >= 3 || gdk_gl_context_get_api(context) == GDK_GL_API_GLES));
}

static void realize(GtkGLArea *area, Viewer *viewer)
{
    if (gtk_gl_area_get_error(area) || !supported_gl(gtk_gl_area_get_context(area)))
        fail(area, viewer);
}

/* GTK may skip ::render altogether when its framebuffer setup fails. */
static void after_paint(GdkFrameClock *clock, GtkGLArea *area)
{
    (void)clock;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    if (gtk_gl_area_get_error(area))
        fail(area, viewer);
    if (viewer->export_pending && !viewer->failed) {
        viewer->export_pending = FALSE;
        ioc_plot_export(GTK_WIDGET(area));
    }
}

static void mapped(GtkWidget *area, Viewer *viewer)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(area);
    viewer->watch = g_signal_connect_object(clock, "after-paint", G_CALLBACK(after_paint), area, 0);
}

static void zoom_cursor(GtkWidget *area)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    gboolean grab = viewer->wheel_zoom ||
                    (viewer->keyboard && (gdk_device_get_modifier_state(viewer->keyboard) & GDK_CONTROL_MASK));
    gtk_widget_set_cursor_from_name(area, grab ? "grab" : NULL);
}

static void stop_wheel_zoom(GtkWidget *area)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    viewer->wheel_zoom = FALSE;
    zoom_cursor(area);
}

/* Only the hovered plot observes modifiers, even when the editor has focus. */
static void plot_enter(GtkWidget *area)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(area));
    GdkDevice *keyboard = seat ? gdk_seat_get_keyboard(seat) : NULL;
    if (!keyboard || viewer->keyboard)
        return;
    viewer->keyboard = g_object_ref(keyboard);
    viewer->modifiers = g_signal_connect_object(keyboard, "notify::modifier-state", G_CALLBACK(zoom_cursor),
                                                area, G_CONNECT_SWAPPED);
    zoom_cursor(area);
}

static void plot_leave(GtkWidget *area)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    g_clear_signal_handler(&viewer->modifiers, viewer->keyboard);
    g_clear_object(&viewer->keyboard);
    stop_wheel_zoom(area);
}

static void focus_changed(GtkWidget *area, GParamSpec *spec, gpointer data)
{
    (void)spec;
    (void)data;
    if (!gtk_widget_has_focus(area))
        stop_wheel_zoom(area);
}

static void unmapped(GtkWidget *area, Viewer *viewer)
{
    plot_leave(area);
    viewer->export_pending = FALSE;
    g_clear_signal_handler(&viewer->watch, gtk_widget_get_frame_clock(area));
}

static void bind_pipeline(const Pipeline *gl, const IocView *view)
{
    glUseProgram(gl->program);
    glUniformMatrix3fv(gl->rotation, 1, GL_FALSE, view->rotation);
    glUniform4fv(gl->projection, 1, view->projection);
    glUniform1f(gl->perspective, view->perspective);
}

static void fit_markers(IocView *view, const IocCamera *camera, float diameter)
{
    /* Guides already leave 12 logical pixels per side. Inset the whole fit,
     * including asymmetric label margins, without scaling the user's pan. */
    if (diameter + 1 <= 24)
        return;
    float side = MIN(view->width, view->height);
    float fit = MAX(1.f, side - diameter - 1) / MAX(1.f, side - 24);
    float *p = view->projection;
    p[0] *= fit;
    p[1] *= fit;
    p[2] += (camera->x * side / view->width - p[2]) * (1 - fit);
    p[3] += (camera->y * side / view->height - p[3]) * (1 - fit);
}

static void bind_instances(const Pipeline *gl, const IocView *view, const float screen[3])
{
    bind_pipeline(gl, view);
    glUniform3fv(gl->screen, 1, screen);
}

static gboolean draw_instances(GLuint vao, guint count)
{
    glBindVertexArray(vao);
    if (glGetError() != GL_NO_ERROR)
        return FALSE;
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
    return TRUE;
}

static void draw_solids(const Pipeline *gl, const IocMesh *mesh)
{
    if (!mesh->n_draws) {
        glDrawElements(GL_TRIANGLES, mesh->n_indices, GL_UNSIGNED_INT, NULL);
        return;
    }
    /* The single uniform block defaults to binding zero. Reuse it for
     * each run, including RGB runs that switch the lookup off. */
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, gl->buffers[2]);
    gsize offset = 0;
    for (guint i = 0; i < mesh->n_draws; i++) {
        const IocDraw *draw = &mesh->draws[i];
        glUniform1i(gl->n_stops, draw->n_stops);
        if (draw->n_stops)
            glBufferSubData(GL_UNIFORM_BUFFER, 0, draw->n_stops * sizeof *draw->stops, draw->stops);
        glDrawElements(GL_TRIANGLES, draw->n_indices, GL_UNSIGNED_INT, (void *)offset);
        offset += draw->n_indices * sizeof *mesh->indices;
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, 0);
}

static gboolean draw_scene(Viewer *viewer, const GLint viewport[4], GtkWidget *frame)
{
    const IocMesh *mesh = viewer->mesh;
    const IocScene *scene = &mesh->scene;
    IocSegment guides[IOC_MAX_GUIDES];
    guint n = ioc_guides_prepare(&viewer->view, scene, &viewer->camera, frame, guides);
    fit_markers(&viewer->view, &viewer->camera, mesh->max_diameter);
    gboolean lines = n || mesh->n_segments;
    gboolean overlays = lines || mesh->n_markers;
    if (n) {
        glBindBuffer(GL_ARRAY_BUFFER, viewer->lines.buffers[0]);
        glBufferSubData(GL_ARRAY_BUFFER, 0, n * sizeof(IocSegment), guides);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    glEnable(GL_DEPTH_TEST);
    glClearColor(scene->background[0], scene->background[1], scene->background[2], 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gboolean ok = TRUE;
    if (mesh->n_indices) {
        bind_pipeline(&viewer->gl, &viewer->view);
        glBindVertexArray(viewer->gl.vao[0]);
        /* Bias only the solid so coplanar data stays legible. */
        if (overlays) {
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(1.f, 1.f);
        }
        ok = glGetError() == GL_NO_ERROR;
        if (ok)
            draw_solids(&viewer->gl, mesh);
        if (overlays)
            glDisable(GL_POLYGON_OFFSET_FILL);
    }
    if (ok && overlays) {
        const float screen[] = { viewport[2] * .5f, viewport[3] * .5f, (float)viewport[2] / viewer->view.width };
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDepthFunc(GL_LEQUAL);
        if (lines)
            bind_instances(&viewer->lines, &viewer->view, screen);
        if (n) {
            /* Solids occlude guides, but even a nearer frame edge must not
             * hide the data. Keep solid depth intact for paths and markers. */
            glDepthMask(GL_FALSE);
            ok = draw_instances(viewer->lines.vao[0], n);
            glDepthMask(GL_TRUE);
        }
        if (ok && mesh->n_segments) {
            /* A faint cap on a receding path can be nearer than the next
             * segment's core. Only cores write depth, never the AA fringe. */
            glUniform1i(viewer->lines.line_pass, 1);
            ok = draw_instances(viewer->lines.vao[1], mesh->n_segments);
            glUniform1i(viewer->lines.line_pass, 2);
            glDepthMask(GL_FALSE);
            if (ok)
                ok = draw_instances(viewer->lines.vao[1], mesh->n_segments);
            glDepthMask(GL_TRUE);
            glUniform1i(viewer->lines.line_pass, 0);
        }
        if (ok && mesh->n_markers) {
            bind_instances(&viewer->markers, &viewer->view, screen);
            ok = draw_instances(viewer->markers.vao[0], mesh->n_markers);
        }
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
    }
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    return glGetError() == GL_NO_ERROR && ok;
}

static gboolean render(GtkGLArea *area, GdkGLContext *context, Viewer *viewer)
{
    if (viewer->failed || !viewer->mesh)
        return TRUE;
    if (gtk_gl_area_get_error(area) || gdk_gl_context_get_current() != context ||
        (!viewer->lines.program && !upload(viewer, gdk_gl_context_get_api(context)))) {
        fail(area, viewer);
        return TRUE;
    }
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    GtkWidget *frame = gtk_widget_get_parent(GTK_WIDGET(area));
    if (viewport[2] <= 0 || viewport[3] <= 0 || gtk_widget_get_width(frame) <= 0 || gtk_widget_get_height(frame) <= 0)
        return TRUE;
    if (!draw_scene(viewer, viewport, frame))
        fail(area, viewer);
    return TRUE;
}

static void drag_begin(GtkGestureDrag *drag, double x, double y, GtkWidget *area)
{
    (void)x;
    (void)y;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    viewer->start = viewer->camera;
    viewer->pan = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(drag)) & GDK_SHIFT_MASK;
    /* The primary press starts this gesture even if the pointer never moves. */
    if (gtk_widget_grab_focus(area)) {
        viewer->wheel_zoom = TRUE;
        zoom_cursor(area);
    }
}

static void move_camera(GtkWidget *area, IocCamera start, gboolean pan, double dx, double dy)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    if (pan) {
        viewer->camera.x = start.x + dx;
        viewer->camera.y = start.y - dy;
    } else {
        viewer->camera.azimuth = start.azimuth - dx * 1.5;
        viewer->camera.elevation = CLAMP(start.elevation + dy * 1.5, -1.55, 1.55);
    }
    viewer->adjusted = TRUE;
    gtk_gl_area_queue_render(GTK_GL_AREA(area));
}

static void drag_update(GtkGestureDrag *drag, double dx, double dy, GtkWidget *area)
{
    (void)drag;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    int side = MIN(gtk_widget_get_width(area), gtk_widget_get_height(area));
    float unit = 2.f / MAX(1, side);
    move_camera(area, viewer->start, viewer->pan, dx * unit, dy * unit);
}

static void zoom_camera(GtkGLArea *area, double dy)
{
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    viewer->camera.zoom = CLAMP(viewer->camera.zoom * exp(-.15 * dy), .1, 32.);
    viewer->adjusted = TRUE;
    gtk_gl_area_queue_render(area);
}

static gboolean zoom(GtkEventControllerScroll *scroll, double dx, double dy, GtkGLArea *area)
{
    (void)dx;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(scroll));
    if (!dy || (!viewer->wheel_zoom && !(state & GDK_CONTROL_MASK)))
        return FALSE;
    zoom_camera(area, dy);
    return TRUE;
}

static void set_height(GtkWidget *area, double height)
{
    gtk_widget_set_size_request(gtk_widget_get_parent(area), -1, CLAMP(height, 180, 900));
}

static void resize_preview(GtkGestureDrag *drag, double dx, double dy, GtkWidget *area)
{
    (void)drag;
    (void)dx;
    /* The grip moves with the allocated bottom edge, so its local offset
     * is the remaining distance, not a delta from the previous event. */
    set_height(area, gtk_widget_get_height(gtk_widget_get_parent(area)) + dy);
}

static void reset(GtkButton *button, GtkGLArea *area)
{
    (void)button;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    viewer->camera = home_camera(&viewer->mesh->scene);
    viewer->adjusted = FALSE;
    gtk_gl_area_queue_render(area);
}

static gboolean plot_key(GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkWidget *area)
{
    (void)keys;
    (void)code;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    state &= gtk_accelerator_get_default_mod_mask();
    if (!gtk_widget_is_focus(area) || !viewer->mesh || viewer->failed || (state && state != GDK_SHIFT_MASK))
        return FALSE;

    if (key == GDK_KEY_Left || key == GDK_KEY_Right || key == GDK_KEY_Up || key == GDK_KEY_Down) {
        double dx = key == GDK_KEY_Left ? -.1 : key == GDK_KEY_Right ? .1 : 0;
        double dy = key == GDK_KEY_Up ? -.1 : key == GDK_KEY_Down ? .1 : 0;
        move_camera(area, viewer->camera, state == GDK_SHIFT_MASK, dx, dy);
    } else if (state && key != GDK_KEY_plus) {
        return FALSE;
    } else if (key == GDK_KEY_plus || key == GDK_KEY_equal || key == GDK_KEY_KP_Add) {
        zoom_camera(GTK_GL_AREA(area), -1);
    } else if (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract) {
        zoom_camera(GTK_GL_AREA(area), 1);
    } else if (key == GDK_KEY_Escape && viewer->wheel_zoom) {
        stop_wheel_zoom(area);
    } else if (key == GDK_KEY_Home) {
        reset(NULL, GTK_GL_AREA(area));
    } else if (!((IocPlotArea *)area)->slide && (key == GDK_KEY_Page_Up || key == GDK_KEY_Page_Down)) {
        int height;
        gtk_widget_get_size_request(gtk_widget_get_parent(area), NULL, &height);
        set_height(area, height + (key == GDK_KEY_Page_Up ? -40 : 40));
    } else {
        return FALSE;
    }
    return TRUE;
}

static GtkWidget *plot_area(GtkWidget *panel)
{
    for (GtkWidget *child = gtk_widget_get_first_child(panel); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *area = ADW_IS_BIN(child) ? adw_bin_get_child(ADW_BIN(child)) : NULL;
        if (G_TYPE_CHECK_INSTANCE_TYPE(area, ioc_plot_area_get_type()))
            return area;
    }
    return NULL;
}

void ioc_viewer_inherit(GtkWidget *panel, GtkWidget *previous)
{
    GtkWidget *area = plot_area(panel), *old = plot_area(previous);
    if (!area || !old)
        return;
    Viewer *source = g_object_get_data(G_OBJECT(old), "viewer");
    if (source->failed || !source->mesh)
        return;
    /* Untouched and reset cameras follow the producer. Never copy the old
     * projection, gesture origin or GL resources into the new scene. */
    if (source->adjusted) {
        Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
        viewer->camera = source->camera;
        viewer->adjusted = TRUE;
    }
    int height;
    gtk_widget_get_size_request(gtk_widget_get_parent(old), NULL, &height);
    set_height(area, height);
}

static gsize mesh_budget(guint64 len)
{
    /* Even u1 needs a byte per value. A grid height can generate a point
     * (24), two vertex copies (72) and two triangles (24); the CPU + GL
     * copies also cost 120. Explicit vertices, faces and samples each use
     * three columns: 3 * 128 covers even a split face (2 * (108 + 12)) or
     * a combined path and marker with double columns and growth scratch.
     * At mesh.c's limits the split pass has at most 26 MiB of arrays;
     * color expansion and column scratch precede it. Each solid can add
     * a draw and three implicit stops or 16 bytes per explicit stop
     * (at most 64 KiB of stops across the figure).
     *
     * One ragged surface matrix can allocate before row validation. Its
     * first row and outer list require len >= 2 * (rows + cols), hence
     * 8 * rows * cols <= len² / 2, capped at 131072 doubles. */
    gsize matrix = MIN(MIB, len * len / 2);
    return MIN(MAX_MESH_STAGE, FIXED_GEOMETRY + matrix + 128 * len);
}

static gsize cost(const IocMesh *mesh)
{
    /* Retain all CPU palettes but upload only one at a time. */
    gsize paint = mesh->n_draws ? PALETTE_BYTES + mesh->n_draws * sizeof *mesh->draws : 0;
    for (guint i = 0; i < mesh->n_draws; i++)
        paint += mesh->draws[i].n_stops * sizeof *mesh->draws[i].stops;
    return FIXED_GEOMETRY + paint +
           2 * (mesh->n_vertices * sizeof *mesh->vertices + mesh->n_indices * sizeof *mesh->indices +
                mesh->n_segments * sizeof *mesh->segments + mesh->n_markers * sizeof *mesh->markers);
}

static void release_mesh(Viewer *viewer)
{
    if (viewer->mesh) {
        viewers--;
        reserved -= cost(viewer->mesh);
        g_clear_pointer(&viewer->mesh, ioc_mesh_free);
    }
}

static void viewer_free(gpointer data)
{
    release_mesh(data);
    g_free(data);
}

static void area_parent(GtkWidget *area, GParamSpec *spec, Viewer *viewer)
{
    (void)spec;
    if (!gtk_widget_get_parent(area))
        release_mesh(viewer);
}

static void describe_plot(GtkWidget *area, const IocMesh *mesh)
{
    gboolean slide = ((IocPlotArea *)area)->slide;
    const char *hint = slide ? "Drag or use arrows to rotate · Hold Shift to pan\n"
                               "Click then scroll or press +/− to zoom · Home to reset\n"
                               "Page Up/Down to change steps · Escape to return to the slide" :
                       "Arrow keys or drag to orbit · Shift+arrows or Shift+drag to pan\n"
                       "+/−, Ctrl+scroll or click then scroll to zoom\n"
                       "Escape or leave the plot to scroll the notebook again\n"
                       "Home to reset · Page Up/Down to resize\n"
                       "Right-click or press Shift+F10 to export as PNG";
    static const char *const names[] = { "x", "y", "z" };
    const char *kind = mesh->n_indices ? "Surface plot." : mesh->n_segments ? "Line plot." : "Scatter plot.";
    g_autoptr(GString) description = g_string_new(kind);
    if (mesh->n_segments)
        g_string_append_printf(description, " Line segments: %u.", mesh->n_segments);
    if (mesh->n_markers)
        g_string_append_printf(description, " Markers: %u.", mesh->n_markers);
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        const IocAxis *axis = &mesh->scene.axes[i];
        if (axis->visible)
            g_string_append_printf(description, " %s: %g to %g.", *axis->title ? axis->title : names[i],
                                   axis->low, axis->high);
    }
    gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL, "3D plot",
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description->str,
                                   GTK_ACCESSIBLE_PROPERTY_HELP_TEXT, hint, -1);
    if (!slide) {
        gtk_widget_set_tooltip_text(area, hint);
        gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_HAS_POPUP, TRUE,
                                       GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Shift+F10 Menu", -1);
    }
}

static void measure_plot(GtkWidget *frame, GtkOrientation direction, int size, int *minimum, int *natural,
                         int *min_baseline, int *nat_baseline)
{
    gtk_widget_measure(adw_bin_get_child(ADW_BIN(frame)), direction, size, minimum, natural, min_baseline, nat_baseline);
}

/* GLArea sizes its attachments from the allocation, ignoring ancestor
 * transforms. Cancel just the page magnification, not GTK's device scale.
 * The frame stays in notebook units for layout, guides and the resize grip. */
static void allocate_plot(GtkWidget *frame, int width, int height, int baseline)
{
    GtkWidget *area = adw_bin_get_child(ADW_BIN(frame));
    if (!width || !height)
        return;
    int scale = gtk_widget_get_scale_factor(frame);
    double factor = MAX(1., ioc_page_density(frame) / (100. * scale));
    double limit = MIN((double)IOC_PLOT_MAX_SIDE / MAX(width, height),
                       sqrt((double)IOC_PLOT_MAX_PIXELS / width / height)) / scale;
    int w = MAX(1, (int)MIN(round(width * factor), floor(width * limit)));
    int h = MAX(1, (int)MIN(round(height * factor), floor(height * limit)));
    GskTransform *transform = w == width && h == height ? NULL :
        gsk_transform_scale(NULL, (float)width / w, (float)height / h);
    gtk_widget_allocate(area, w, h, baseline, transform);
}

static void frame_mapped(GtkWidget *frame)
{
    ioc_page_watch(frame, G_CALLBACK(gtk_widget_queue_allocate));
    gtk_widget_queue_allocate(frame);
}

static void install(GtkWidget *panel, IocMesh *mesh, gboolean slide)
{
    Viewer *viewer = g_new0(Viewer, 1);
    viewer->camera = home_camera(&mesh->scene);
    viewer->mesh = mesh;
    reserved += cost(mesh);
    viewers++;
    GtkWidget *area = g_object_new(ioc_plot_area_get_type(), NULL);
    ((IocPlotArea *)area)->slide = slide;
    g_object_set_data_full(G_OBJECT(area), "viewer", viewer, viewer_free);
    gtk_gl_area_set_allowed_apis(GTK_GL_AREA(area), GDK_GL_API_GL | GDK_GL_API_GLES);
    gtk_gl_area_set_required_version(GTK_GL_AREA(area), 3, 0);
    gtk_gl_area_set_has_depth_buffer(GTK_GL_AREA(area), TRUE);
    gtk_gl_area_set_auto_render(GTK_GL_AREA(area), FALSE);
    GtkWidget *frame = adw_bin_new();
    gtk_widget_set_layout_manager(frame, gtk_custom_layout_new(NULL, measure_plot, allocate_plot));
    adw_bin_set_child(ADW_BIN(frame), area);
    gtk_widget_set_size_request(frame, -1, 340);
    g_signal_connect(frame, "map", G_CALLBACK(frame_mapped), NULL);
    describe_plot(area, mesh);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect_object(keys, "key-pressed", G_CALLBACK(plot_key), area, 0);
    gtk_widget_add_controller(area, keys);
    g_signal_connect(area, "realize", G_CALLBACK(realize), viewer);
    g_signal_connect(area, "render", G_CALLBACK(render), viewer);
    g_signal_connect(area, "unrealize", G_CALLBACK(unrealize), viewer);
    g_signal_connect(area, "map", G_CALLBACK(mapped), viewer);
    g_signal_connect(area, "unmap", G_CALLBACK(unmapped), viewer);
    g_signal_connect(area, "notify::parent", G_CALLBACK(area_parent), viewer);
    /* Local focus can move while the toplevel lacks global input focus. */
    g_signal_connect(area, "notify::has-focus", G_CALLBACK(focus_changed), NULL);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect_object(focus, "leave", G_CALLBACK(stop_wheel_zoom), area, G_CONNECT_SWAPPED);
    gtk_widget_add_controller(area, focus);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect_object(motion, "enter", G_CALLBACK(plot_enter), area, G_CONNECT_SWAPPED);
    g_signal_connect_object(motion, "leave", G_CALLBACK(plot_leave), area, G_CONNECT_SWAPPED);
    gtk_widget_add_controller(area, motion);
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect_object(drag, "drag-begin", G_CALLBACK(drag_begin), area, 0);
    g_signal_connect_object(drag, "drag-update", G_CALLBACK(drag_update), area, 0);
    gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(drag));
    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect_object(scroll, "scroll", G_CALLBACK(zoom), area, 0);
    gtk_widget_add_controller(area, scroll);
    gtk_box_prepend(GTK_BOX(panel), frame);
    if (slide) {
        /* Style the container. A focus-only resnapshot of the manually
         * rendered GLArea can lose its framebuffer until the camera moves. */
        gtk_widget_add_css_class(panel, "slide-plot");
        gtk_widget_action_set_enabled(area, "plot.export", FALSE);
        return;
    }

    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    g_signal_connect_object(click, "pressed", G_CALLBACK(context_click), area, 0);
    gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(click));
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title = gtk_label_new("3D preview");
    gtk_widget_set_hexpand(title, TRUE);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    GtkWidget *home = gtk_button_new_with_label("Reset");
    gtk_accessible_update_property(GTK_ACCESSIBLE(home), GTK_ACCESSIBLE_PROPERTY_LABEL, "Reset 3D view", -1);
    g_signal_connect_object(home, "clicked", G_CALLBACK(reset), area, 0);
    gtk_box_append(GTK_BOX(toolbar), title);
    gtk_box_append(GTK_BOX(toolbar), home);
    gtk_box_prepend(GTK_BOX(panel), toolbar);

    GtkWidget *grip = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *handle = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_can_target(handle, FALSE);
    gtk_box_append(GTK_BOX(grip), handle);
    gtk_widget_add_css_class(grip, "preview-grip");
    gtk_widget_set_halign(grip, GTK_ALIGN_CENTER);
    gtk_widget_set_cursor_from_name(grip, "row-resize");
    gtk_widget_set_tooltip_text(grip, "Drag to resize or press Page Up/Down with the plot focused");
    GtkGesture *resize = gtk_gesture_drag_new();
    g_signal_connect_object(resize, "drag-update", G_CALLBACK(resize_preview), area, 0);
    gtk_widget_add_controller(grip, GTK_EVENT_CONTROLLER(resize));
    g_object_bind_property(area, "visible", grip, "visible", G_BINDING_SYNC_CREATE);
    gtk_box_append(GTK_BOX(panel), grip);
}

static void decode(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Job *job = data;
    g_autofree void *pool = g_try_malloc(job->pool);
    yyjson_alc alc;
    g_autoptr(yyjson_doc) doc = NULL;
    if (pool && yyjson_alc_pool_init(&alc, pool, job->pool))
        doc = yyjson_read_opts(job->json, job->len, YYJSON_READ_INSITU, &alc, NULL);
    IocMesh *mesh = doc ? ioc_mesh_decode(yyjson_doc_get_root(doc)) : NULL;
    g_task_return_pointer(task, mesh, (GDestroyNotify)ioc_mesh_free);
}

static void dispatch(void);

static void panel_gone(gpointer data, GObject *object);

static void job_free(Job *job)
{
    if (job->panel)
        g_object_weak_unref(G_OBJECT(job->panel), panel_gone, job);
    snapshots -= job->len + YYJSON_PADDING_SIZE;
    g_free(job->json);
    if (job->settled) {
        g_autoptr(GtkWidget) column = g_weak_ref_get(&job->column);
        g_weak_ref_clear(&job->column);
        if (column)
            job->settled(column);
    }
    g_free(job);
}

static void panel_gone(gpointer data, GObject *object)
{
    (void)object;
    Job *job = data;
    job->panel = NULL;
    /* Reclaim queued snapshots immediately. A running worker still owns
     * its input and will discard the answer in ready(). */
    if (g_queue_remove(&pending, job))
        job_free(job);
}

static void finish(Job *job, IocMesh *mesh)
{
    GtkWidget *original = job->panel ? gtk_widget_get_first_child(job->panel) : NULL;
    if (original && mesh && viewers < MAX_VIEWERS && cost(mesh) <= MAX_GEOMETRY - reserved)
        install(job->panel, mesh, job->settled != NULL);
    else {
        ioc_mesh_free(mesh);
        if (original) {
            gtk_widget_set_visible(original, TRUE);
            if (job->settled)
                ioc_image_start_alternative(original, FALSE);
        }
    }
    if (original)
        ioc_result_ready(job->panel);
    job_free(job);
}

static void ready(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    Job *job = data;
    active--;
    reserved -= job->staging;
    finish(job, g_task_propagate_pointer(G_TASK(result), NULL));
    dispatch();
}

static void dispatch(void)
{
    while (active < MAX_WORKERS && !g_queue_is_empty(&pending)) {
        Job *job = g_queue_peek_head(&pending);
        gboolean fits = job->staging <= MAX_GEOMETRY - reserved;
        if (active && !fits)
            return;
        g_queue_pop_head(&pending);
        GtkWidget *original = job->panel ? gtk_widget_get_first_child(job->panel) : NULL;
        if (!original || viewers >= MAX_VIEWERS || !fits) {
            finish(job, NULL);
            continue;
        }
        active++;
        reserved += job->staging;
        g_autoptr(GTask) task = g_task_new(NULL, NULL, ready, job);
        g_task_set_task_data(task, job, NULL);
        g_task_run_in_thread(task, decode);
    }
}

static void panel_parent(GtkWidget *panel, GParamSpec *spec, gpointer data)
{
    (void)spec;
    (void)data;
    /* Even a retained output slot must release its resources immediately and
     * never accept a late decode once removed from the result list. */
    if (!gtk_widget_get_parent(panel)) {
        GtkWidget *child;
        while ((child = gtk_widget_get_first_child(panel)))
            gtk_box_remove(GTK_BOX(panel), child);
    }
}

/* The fixed-buffer writer cannot grow past the figure limit, even on deeply
 * nested metadata. Export only needs the size check, not the copy. */
static gsize encode_plot(yyjson_val *plot, gsize room, char **copy)
{
    room = MIN(room, MAX_ENCODED + YYJSON_PADDING_SIZE);
    if (room <= YYJSON_PADDING_SIZE)
        return 0;
    g_autofree char *json = g_try_malloc(room);
    gsize len = json ? yyjson_val_write_buf(json, room, plot, 0, NULL) : 0;
    if (!len || len + YYJSON_PADDING_SIZE > room)
        return 0;
    if (copy)
        *copy = g_steal_pointer(&json);
    return len;
}

static GtkWidget *viewer_new(yyjson_val *plot, GtkWidget *original, GtkWidget *column, void (*settled)(GtkWidget *))
{
    if (!ioc_mesh_candidate(plot) || pending.length + active >= MAX_PENDING || viewers >= MAX_VIEWERS ||
        !gdk_display_prepare_gl(gtk_widget_get_display(original), NULL))
        return original;

    g_autofree char *json = NULL;
    gsize len = encode_plot(plot, MAX_SNAPSHOTS - snapshots, &json);
    if (!len)
        return original;
    json = g_realloc(json, len + YYJSON_PADDING_SIZE);
    memset(json + len, 0, YYJSON_PADDING_SIZE);
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    ioc_result_loading(panel);
    gtk_widget_set_visible(original, FALSE);
    gtk_box_append(GTK_BOX(panel), original);
    g_signal_connect(panel, "notify::parent", G_CALLBACK(panel_parent), NULL);
    Job *job = g_new0(Job, 1);
    *job = (Job){ .panel = panel, .json = g_steal_pointer(&json), .len = len, .settled = settled };
    if (column)
        g_weak_ref_init(&job->column, column);
    /* The in-situ input copy is already charged to snapshots. Reserve the
     * actual parser pool plus mesh storage through main-context delivery. */
    job->pool = MIN(PARSE_POOL, yyjson_read_max_memory_usage(len, YYJSON_READ_INSITU));
    job->staging = job->pool + mesh_budget(len);
    g_object_weak_ref(G_OBJECT(panel), panel_gone, job);
    snapshots += len + YYJSON_PADDING_SIZE;
    g_queue_push_tail(&pending, job);
    dispatch();
    return panel;
}

GtkWidget *ioc_viewer_new(yyjson_val *plot, GtkWidget *original)
{
    return viewer_new(plot, original, NULL, NULL);
}

GtkWidget *ioc_viewer_slide(yyjson_val *plot, GtkWidget *original, GtkWidget *column, void (*settled)(GtkWidget *))
{
    GtkWidget *panel = viewer_new(plot, original, column, settled);
    if (panel == original) {
        ioc_image_start_alternative(original, FALSE);
        settled(column);
    }
    return panel;
}

enum { STILL_SCALE = 2, STILL_WIDTH = IOC_STILL_WIDTH, STILL_HEIGHT = IOC_STILL_HEIGHT };
static_assert(STILL_WIDTH <= IOC_PLOT_MAX_SIDE && STILL_HEIGHT <= IOC_PLOT_MAX_SIDE &&
              STILL_WIDTH * STILL_HEIGHT <= IOC_PLOT_MAX_PIXELS);

static gboolean read_scene(Viewer *viewer, GtkWidget *frame, GdkGLAPI api, guint32 *pixels, GCancellable *cancel)
{
    const GLint viewport[] = { 0, 0, STILL_WIDTH, STILL_HEIGHT };
    GLuint fbo = 0, buffers[2] = { 0 };
    glGenFramebuffers(1, &fbo);
    glGenRenderbuffers(2, buffers);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glBindRenderbuffer(GL_RENDERBUFFER, buffers[0]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, STILL_WIDTH, STILL_HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffers[0]);
    glBindRenderbuffer(GL_RENDERBUFFER, buffers[1]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, STILL_WIDTH, STILL_HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, buffers[1]);
    glViewport(0, 0, STILL_WIDTH, STILL_HEIGHT);
    gboolean ok = glGetError() == GL_NO_ERROR && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                  upload(viewer, api) && !g_cancellable_is_cancelled(cancel) && draw_scene(viewer, viewport, frame);
    if (ok) {
        glReadPixels(0, 0, STILL_WIDTH, STILL_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        ok = glGetError() == GL_NO_ERROR;
    }
    release_gl(viewer);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(2, buffers);
    return ok;
}

static guint32 opaque_argb(const guint32 *pixel)
{
    const guint8 *rgba = (const guint8 *)pixel;
    return 0xff000000u | rgba[0] << 16 | rgba[1] << 8 | rgba[2];
}

static gboolean composite_still(Viewer *viewer, GtkWidget *frame, guint32 *pixels)
{
    /* GL and GLES both support RGBA readback. Flip bottom-up rows in place
     * and pack the opaque scene into Cairo's native-endian ARGB32. */
    for (int y = 0; y < (STILL_HEIGHT + 1) / 2; y++) {
        guint32 *top = pixels + y * STILL_WIDTH, *bottom = pixels + (STILL_HEIGHT - 1 - y) * STILL_WIDTH;
        for (int x = 0; x < STILL_WIDTH; x++) {
            guint32 tmp = opaque_argb(&top[x]);
            top[x] = opaque_argb(&bottom[x]);
            bottom[x] = tmp;
        }
    }
    GtkSnapshot *snapshot = gtk_snapshot_new();
    ioc_guides_snapshot(&viewer->view, &viewer->mesh->scene, frame, snapshot);
    g_autoptr(GskRenderNode) labels = gtk_snapshot_free_to_node(snapshot);
    if (!labels)
        return TRUE;
    cairo_surface_t *surface = cairo_image_surface_create_for_data((guint8 *)pixels, CAIRO_FORMAT_ARGB32,
                                                                   STILL_WIDTH, STILL_HEIGHT, STILL_WIDTH * 4);
    cairo_t *cr = cairo_create(surface);
    cairo_scale(cr, STILL_SCALE, STILL_SCALE);
    gsk_render_node_draw(labels, cr);
    cairo_surface_flush(surface);
    gboolean ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS && cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    return ok;
}

static GdkTexture *render_still(IocMesh *mesh, GCancellable *cancel)
{
    GdkDisplay *display = gdk_display_get_default();
    if (!display || gdk_display_is_closed(display) || g_cancellable_is_cancelled(cancel))
        return NULL;
    /* An unrooted allocation supplies only the logical size and Pango context.
     * Neither layout nor GL needs a window, a frame clock or a live preview. */
    g_autoptr(GtkWidget) frame = g_object_ref_sink(gtk_drawing_area_new());
    gtk_widget_allocate(frame, STILL_WIDTH / STILL_SCALE, STILL_HEIGHT / STILL_SCALE, -1, NULL);
    Viewer viewer = { .mesh = mesh, .camera = home_camera(&mesh->scene) };
    g_autofree guint32 *pixels = g_try_new(guint32, STILL_WIDTH * STILL_HEIGHT);
    g_autoptr(GdkGLContext) previous = NULL;
    g_set_object(&previous, gdk_gl_context_get_current());
    g_autoptr(GdkGLContext) context = gdk_display_create_gl_context(display, NULL);
    gboolean ok = FALSE;
    if (context)
        gdk_gl_context_set_required_version(context, 3, 0);
    if (context && pixels && gdk_gl_context_realize(context, NULL) && supported_gl(context)) {
        gdk_gl_context_make_current(context);
        ok = gdk_gl_context_get_current() == context && !g_cancellable_is_cancelled(cancel) &&
             read_scene(&viewer, frame, gdk_gl_context_get_api(context), pixels, cancel);
    }
    if (previous)
        gdk_gl_context_make_current(previous);
    else
        gdk_gl_context_clear_current();
    if (!ok || g_cancellable_is_cancelled(cancel) || !composite_still(&viewer, frame, pixels))
        return NULL;
    g_autoptr(GBytes) bytes = g_bytes_new_take(g_steal_pointer(&pixels), STILL_WIDTH * STILL_HEIGHT * 4);
    return gdk_memory_texture_new(STILL_WIDTH, STILL_HEIGHT, GDK_MEMORY_DEFAULT, bytes, STILL_WIDTH * 4);
}

typedef struct {
    IocMesh *mesh;
    GCancellable *cancel;
    GMutex mutex;
    GCond ready;
    gboolean done;
    GdkTexture *image;
} Still;

static void still_clear(gpointer data)
{
    Still *still = data;
    ioc_mesh_free(still->mesh);
    g_clear_object(&still->cancel);
    g_clear_object(&still->image);
    g_cond_clear(&still->ready);
    g_mutex_clear(&still->mutex);
}

static void still_unref(gpointer data)
{
    g_atomic_rc_box_release_full(data, still_clear);
}

static gboolean still_dispatch(gpointer data)
{
    Still *still = data;
    GdkTexture *image = render_still(still->mesh, still->cancel);
    g_mutex_lock(&still->mutex);
    still->image = image;
    still->done = TRUE;
    g_cond_signal(&still->ready);
    g_mutex_unlock(&still->mutex);
    return G_SOURCE_REMOVE;
}

static void still_cancelled(GCancellable *cancel, Still *still)
{
    (void)cancel;
    g_mutex_lock(&still->mutex);
    g_cond_signal(&still->ready);
    g_mutex_unlock(&still->mutex);
}

/* Takes the mesh. Never acquire/iterate GTK's context on the worker. The
 * idle owns its inputs even if cancellation or a stopped loop wins the race
 * with dispatch. Destroying the source also drops an unstarted job. */
static GdkTexture *wait_still(IocMesh *mesh, GCancellable *cancel)
{
    Still *still = g_atomic_rc_box_new0(Still);
    still->mesh = mesh;
    g_set_object(&still->cancel, cancel);
    g_mutex_init(&still->mutex);
    g_cond_init(&still->ready);
    g_autoptr(GSource) source = g_idle_source_new();
    g_source_set_callback(source, still_dispatch, g_atomic_rc_box_acquire(still), still_unref);
    g_source_attach(source, NULL);
    gulong id = cancel ? g_cancellable_connect(cancel, G_CALLBACK(still_cancelled), still, NULL) : 0;
    gint64 deadline = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
    g_mutex_lock(&still->mutex);
    while (!still->done && !g_cancellable_is_cancelled(cancel)) {
        if (!g_cond_wait_until(&still->ready, &still->mutex, deadline))
            break;
    }
    GdkTexture *image = g_steal_pointer(&still->image);
    g_mutex_unlock(&still->mutex);
    if (id)
        g_cancellable_disconnect(cancel, id);
    g_source_destroy(source);
    still_unref(still);
    return image;
}

GdkTexture *ioc_viewer_still(yyjson_val *plot, GCancellable *cancel)
{
    if (g_cancellable_is_cancelled(cancel) || !ioc_mesh_candidate(plot) ||
        !encode_plot(plot, MAX_ENCODED + YYJSON_PADDING_SIZE, NULL) || g_cancellable_is_cancelled(cancel))
        return NULL;
    g_autoptr(IocMesh) mesh = ioc_mesh_decode(plot);
    if (!mesh || cost(mesh) > MAX_MESH_STAGE || g_cancellable_is_cancelled(cancel))
        return NULL;
    g_autoptr(GdkTexture) image = g_main_context_is_owner(g_main_context_default())
        ? render_still(mesh, cancel) : wait_still(g_steal_pointer(&mesh), cancel);
    return g_cancellable_is_cancelled(cancel) ? NULL : g_steal_pointer(&image);
}
