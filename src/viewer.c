#include "viewer.h"
#include "guides.h"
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
#define STAGING (PARSE_POOL + 20 * MIB)
#define MAX_PENDING 32
#define MAX_WORKERS 2
#define MAX_VIEWERS 16


typedef struct {
    GLuint program, vao, buffers[2];
    GLint rotation, projection, perspective, screen;
} Pipeline;

typedef struct {
    IocMesh *mesh;
    Pipeline gl, lines;
    IocCamera camera, start;
    IocView view;
    gboolean pan, adjusted, failed, export_pending;
    gulong watch;
} Viewer;

/* Let GTK composite crisp upright text over the GL depth-tested frame. Keep
 * one widget for input, allocation, fallback and the lifetime of the scene. */
typedef struct {
    GtkGLArea parent;
    GtkWidget *menu;
} IocPlotArea;
typedef GtkGLAreaClass IocPlotAreaClass;
G_DEFINE_TYPE(IocPlotArea, ioc_plot_area, GTK_TYPE_GL_AREA)

static void plot_snapshot(GtkWidget *area, GtkSnapshot *snapshot)
{
    GTK_WIDGET_CLASS(ioc_plot_area_parent_class)->snapshot(area, snapshot);
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    if (!viewer || !viewer->mesh || viewer->failed || !viewer->view.width)
        return;
    gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT(0, 0, viewer->view.width, viewer->view.height));
    ioc_guides_snapshot(&viewer->view, &viewer->mesh->scene, area, snapshot);
    gtk_snapshot_pop(snapshot);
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
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    g_signal_connect_object(click, "pressed", G_CALLBACK(context_click), area, 0);
    gtk_widget_add_controller(GTK_WIDGET(area), GTK_EVENT_CONTROLLER(click));
}

static IocCamera home_camera(const IocScene *scene)
{
    return (IocCamera){ .azimuth = scene->azimuth, .elevation = scene->elevation, .zoom = 1 };
}

typedef struct {
    GtkWidget *panel; /* Weak, used only on the GTK thread. */
    char *json;
    gsize len;
} Job;

static GQueue pending = G_QUEUE_INIT;
static guint active, viewers;
static gsize snapshots, reserved;

/* GTK supplies a current context, depth attachment and physical viewport. */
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

static const char fragment[] =
    "in vec3 eye; in vec3 rgb; in vec3 shading; out vec4 pixel;\n"
    "void main() {\n"
    "    vec3 face = cross(dFdx(eye), dFdy(eye));\n"
    "    vec3 normal = face * inversesqrt(max(dot(face, face), 1e-30));\n"
    "    vec3 n = shading * sign(dot(normal, shading));\n"
    "    vec3 blended = mix(normal, n, smoothstep(0.25, 0.9, dot(n, normal)));\n"
    "    normal = blended * inversesqrt(max(dot(blended, blended), 1e-30));\n"
    "    vec3 light = normalize(vec3(-0.4, 0.6, 0.8));\n"
    "    pixel = vec4(rgb * (0.35 + 0.82 * abs(dot(normal, light))), 1.0);\n"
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
    "void main() {\n"
    "    float along = clamp(local.x, 0.0, segment.x);\n"
    "    float dist = length(vec2(local.x - along, local.y));\n"
    "    float alpha = clamp(segment.y + 0.5 - dist, 0.0, min(1.0, 2.0 * segment.y));\n"
    "    if (alpha <= 0.0) discard;\n"
    "    float z = mix(segment.z, segment.w, along / max(segment.x, 1e-8));\n"
    "    gl_FragDepth = 0.5 - 0.25 * z;\n"
    "    pixel = vec4(rgb * alpha, alpha);\n"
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

static gboolean pipeline(Pipeline *gl, GdkGLContext *context, const char *vs, const char *fs)
{
    const char *version = gdk_gl_context_get_api(context) == GDK_GL_API_GLES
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
    glGenVertexArrays(1, &gl->vao);
    glGenBuffers(1, gl->buffers);
    if (gl->rotation < 0 || gl->projection < 0 || gl->perspective < 0 || !gl->vao || !gl->buffers[0])
        return FALSE;
    glBindVertexArray(gl->vao);
    glBindBuffer(GL_ARRAY_BUFFER, gl->buffers[0]);
    return glGetError() == GL_NO_ERROR;
}

static gboolean upload(Viewer *viewer, GdkGLContext *context)
{
    Pipeline *gl = &viewer->gl;
    const IocMesh *mesh = viewer->mesh;
    if (!pipeline(gl, context, vertex, fragment))
        return FALSE;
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
    gl = &viewer->lines;
    if (!pipeline(gl, context, line_vertex, line_fragment))
        return FALSE;
    gl->screen = glGetUniformLocation(gl->program, "screen");
    if (gl->screen < 0)
        return FALSE;
    /* Static trace paths followed by a small, camera-dependent frame. */
    glBufferData(GL_ARRAY_BUFFER, (mesh->n_segments + IOC_MAX_GUIDES) * sizeof(IocSegment), NULL, GL_DYNAMIC_DRAW);
    if (mesh->n_segments)
        glBufferSubData(GL_ARRAY_BUFFER, 0, mesh->n_segments * sizeof(IocSegment), mesh->segments);
    const gsize offsets[] = { G_STRUCT_OFFSET(IocSegment, start), G_STRUCT_OFFSET(IocSegment, end),
                              G_STRUCT_OFFSET(IocSegment, rgb), G_STRUCT_OFFSET(IocSegment, width) };
    for (guint i = 0; i < G_N_ELEMENTS(offsets); i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, i == 3 ? 1 : 3, GL_FLOAT, GL_FALSE, sizeof(IocSegment), (void *)offsets[i]);
        glVertexAttribDivisor(i, 1);
    }
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return glGetError() == GL_NO_ERROR;
}

static void release_pipeline(Pipeline *gl)
{
    glDeleteVertexArrays(1, &gl->vao);
    glDeleteBuffers(2, gl->buffers);
    if (gl->program)
        glDeleteProgram(gl->program);
}

static void unrealize(GtkGLArea *area, Viewer *viewer)
{
    GdkGLContext *context = gtk_gl_area_get_context(area);
    if (viewer->gl.program && context) {
        gdk_gl_context_make_current(context);
        if (gdk_gl_context_get_current() == context) {
            glUseProgram(0);
            release_pipeline(&viewer->gl);
            release_pipeline(&viewer->lines);
        }
    }
    viewer->gl = viewer->lines = (Pipeline){ 0 };
}

/* Never unparent a GLArea during realization or a snapshot. */
static gboolean fallback(gpointer data)
{
    GtkWidget *area = data, *panel = gtk_widget_get_parent(area);
    if (panel) {
        gtk_widget_set_visible(gtk_widget_get_next_sibling(area), TRUE);
        gtk_box_remove(GTK_BOX(panel), gtk_widget_get_last_child(panel));
        gtk_box_remove(GTK_BOX(panel), gtk_widget_get_prev_sibling(area));
        gtk_box_remove(GTK_BOX(panel), area);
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

static void realize(GtkGLArea *area, Viewer *viewer)
{
    GdkGLContext *context = gtk_gl_area_get_context(area);
    int major = 0, minor = 0;
    if (context)
        gdk_gl_context_get_version(context, &major, &minor);
    if (gtk_gl_area_get_error(area) || major < 3 ||
        (major == 3 && minor < 3 && gdk_gl_context_get_api(context) != GDK_GL_API_GLES))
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

static void unmapped(GtkWidget *area, Viewer *viewer)
{
    viewer->export_pending = FALSE;
    g_clear_signal_handler(&viewer->watch, gtk_widget_get_frame_clock(area));
}

static void bind_pipeline(const Pipeline *gl, const IocView *view)
{
    glUseProgram(gl->program);
    glUniformMatrix3fv(gl->rotation, 1, GL_FALSE, view->rotation);
    glUniform4fv(gl->projection, 1, view->projection);
    glUniform1f(gl->perspective, view->perspective);
    glBindVertexArray(gl->vao);
}

static gboolean render(GtkGLArea *area, GdkGLContext *context, Viewer *viewer)
{
    if (viewer->failed || !viewer->mesh)
        return TRUE;
    if (gtk_gl_area_get_error(area) || gdk_gl_context_get_current() != context ||
        (!viewer->gl.program && !upload(viewer, context))) {
        fail(area, viewer);
        return TRUE;
    }
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    int width = gtk_widget_get_width(GTK_WIDGET(area)), height = gtk_widget_get_height(GTK_WIDGET(area));
    if (viewport[2] <= 0 || viewport[3] <= 0 || width <= 0 || height <= 0)
        return TRUE;
    const IocScene *scene = &viewer->mesh->scene;
    IocSegment guides[IOC_MAX_GUIDES];
    guint n = ioc_guides_prepare(&viewer->view, scene, &viewer->camera, GTK_WIDGET(area), guides);
    guint segments = viewer->mesh->n_segments + n;
    if (n) {
        glBindBuffer(GL_ARRAY_BUFFER, viewer->lines.buffers[0]);
        glBufferSubData(GL_ARRAY_BUFFER, viewer->mesh->n_segments * sizeof(IocSegment), n * sizeof(IocSegment), guides);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    glEnable(GL_DEPTH_TEST);
    glClearColor(scene->background[0], scene->background[1], scene->background[2], 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    bind_pipeline(&viewer->gl, &viewer->view);
    if (segments) {
        /* Bias the solid, not the lines: coplanar paths stay legible while
         * the back of a surface still occludes paths behind it. */
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.f, 1.f);
    }
    if (glGetError() == GL_NO_ERROR)
        glDrawElements(GL_TRIANGLES, viewer->mesh->n_indices, GL_UNSIGNED_INT, NULL);
    else
        fail(area, viewer);
    if (segments) {
        glDisable(GL_POLYGON_OFFSET_FILL);
        bind_pipeline(&viewer->lines, &viewer->view);
        float scale = (float)viewport[2] / MAX(1, gtk_widget_get_width(GTK_WIDGET(area)));
        glUniform3f(viewer->lines.screen, viewport[2] * .5f, viewport[3] * .5f, scale);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDepthFunc(GL_LEQUAL);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, segments);
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
    }
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    if (glGetError() != GL_NO_ERROR)
        fail(area, viewer);
    return TRUE;
}

static void drag_begin(GtkGestureDrag *drag, double x, double y, GtkGLArea *area)
{
    (void)x;
    (void)y;
    Viewer *viewer = g_object_get_data(G_OBJECT(area), "viewer");
    viewer->start = viewer->camera;
    viewer->pan = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(drag)) & GDK_SHIFT_MASK;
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
    (void)scroll;
    (void)dx;
    zoom_camera(area, dy);
    return TRUE;
}

static void set_height(GtkWidget *area, double height)
{
    gtk_widget_set_size_request(area, -1, CLAMP(height, 180, 900));
}

static void resize_preview(GtkGestureDrag *drag, double dx, double dy, GtkWidget *area)
{
    (void)drag;
    (void)dx;
    /* The grip moves with the allocated bottom edge, so its local offset
     * is the remaining distance, not a delta from the previous event. */
    set_height(area, gtk_widget_get_height(area) + dy);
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
    } else if (key == GDK_KEY_Home) {
        reset(NULL, GTK_GL_AREA(area));
    } else if (key == GDK_KEY_Page_Up || key == GDK_KEY_Page_Down) {
        int height;
        gtk_widget_get_size_request(area, NULL, &height);
        set_height(area, height + (key == GDK_KEY_Page_Up ? -40 : 40));
    } else {
        return FALSE;
    }
    return TRUE;
}

static GtkWidget *plot_area(GtkWidget *panel)
{
    for (GtkWidget *child = gtk_widget_get_first_child(panel); child; child = gtk_widget_get_next_sibling(child))
        if (G_TYPE_CHECK_INSTANCE_TYPE(child, ioc_plot_area_get_type()))
            return child;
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
    gtk_widget_get_size_request(old, NULL, &height);
    gtk_widget_set_size_request(area, -1, height);
}

static gsize cost(const IocMesh *mesh)
{
    /* Keep one CPU copy for re-realization and reserve one GPU upload. */
    return sizeof *mesh + IOC_MAX_GUIDES * sizeof(IocSegment) +
           2 * (mesh->n_vertices * sizeof *mesh->vertices + mesh->n_indices * sizeof *mesh->indices +
                mesh->n_segments * sizeof *mesh->segments);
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
    const char *hint = "Arrow keys or drag to orbit · Shift+arrows or Shift+drag to pan\n"
                       "+/− or scroll to zoom · Home to reset · Page Up/Down to resize\n"
                       "Right-click or press Shift+F10 to export as PNG";
    static const char *const names[] = { "x", "y", "z" };
    g_autoptr(GString) description = g_string_new(mesh->n_segments ? "Surface with line overlays." : "Surface plot.");
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        const IocAxis *axis = &mesh->scene.axes[i];
        if (axis->visible)
            g_string_append_printf(description, " %s: %g to %g.", *axis->title ? axis->title : names[i],
                                   axis->low, axis->high);
    }
    gtk_widget_set_tooltip_text(area, hint);
    gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL, "3D plot",
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description->str,
                                   GTK_ACCESSIBLE_PROPERTY_HELP_TEXT, hint, GTK_ACCESSIBLE_PROPERTY_HAS_POPUP, TRUE,
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "Shift+F10 Menu", -1);
}

static void install(GtkWidget *panel, IocMesh *mesh)
{
    Viewer *viewer = g_new0(Viewer, 1);
    viewer->camera = home_camera(&mesh->scene);
    viewer->mesh = mesh;
    reserved += cost(mesh);
    viewers++;
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title = gtk_label_new("3D preview");
    gtk_widget_set_hexpand(title, TRUE);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    GtkWidget *home = gtk_button_new_with_label("Reset");
    gtk_accessible_update_property(GTK_ACCESSIBLE(home), GTK_ACCESSIBLE_PROPERTY_LABEL, "Reset 3D view", -1);

    gtk_box_append(GTK_BOX(toolbar), title);
    gtk_box_append(GTK_BOX(toolbar), home);


    GtkWidget *area = g_object_new(ioc_plot_area_get_type(), NULL);
    g_object_set_data_full(G_OBJECT(area), "viewer", viewer, viewer_free);
    gtk_gl_area_set_allowed_apis(GTK_GL_AREA(area), GDK_GL_API_GL | GDK_GL_API_GLES);
    gtk_gl_area_set_required_version(GTK_GL_AREA(area), 3, 0);
    gtk_gl_area_set_has_depth_buffer(GTK_GL_AREA(area), TRUE);
    gtk_gl_area_set_auto_render(GTK_GL_AREA(area), FALSE);
    gtk_widget_set_size_request(area, -1, 340);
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
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect_object(drag, "drag-begin", G_CALLBACK(drag_begin), area, 0);
    g_signal_connect_object(drag, "drag-update", G_CALLBACK(drag_update), area, 0);
    gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(drag));
    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect_object(scroll, "scroll", G_CALLBACK(zoom), area, 0);
    gtk_widget_add_controller(area, scroll);
    g_signal_connect_object(home, "clicked", G_CALLBACK(reset), area, 0);

    gtk_box_prepend(GTK_BOX(panel), toolbar);
    gtk_box_insert_child_after(GTK_BOX(panel), area, toolbar);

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
    /* Bound the DOM separately: a compact array of small integers can expand
     * far beyond the size of its serialization. No GTK access on this thread. */
    gsize size = MIN(PARSE_POOL, yyjson_read_max_memory_usage(job->len, YYJSON_READ_INSITU));
    g_autofree void *pool = g_try_malloc(size);
    yyjson_alc alc;
    g_autoptr(yyjson_doc) doc = NULL;
    if (pool && yyjson_alc_pool_init(&alc, pool, size))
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

static void ready(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    Job *job = data;
    g_autoptr(IocMesh) mesh = g_task_propagate_pointer(G_TASK(result), NULL);
    active--;
    reserved -= STAGING;
    if (job->panel && gtk_widget_get_first_child(job->panel)) {
        if (mesh && viewers < MAX_VIEWERS)
            install(job->panel, g_steal_pointer(&mesh));
        else
            gtk_widget_set_visible(gtk_widget_get_first_child(job->panel), TRUE);
        ioc_result_ready(job->panel);
    }
    job_free(job);
    dispatch();
}

static void dispatch(void)
{
    while (active < MAX_WORKERS && !g_queue_is_empty(&pending)) {
        if (active && reserved + STAGING > MAX_GEOMETRY)
            return;
        Job *job = g_queue_pop_head(&pending);
        GtkWidget *original = job->panel ? gtk_widget_get_first_child(job->panel) : NULL;
        if (!original || viewers >= MAX_VIEWERS || reserved + STAGING > MAX_GEOMETRY) {
            if (original) {
                gtk_widget_set_visible(original, TRUE);
                ioc_result_ready(job->panel);
            }
            job_free(job);
            continue;
        }
        active++;
        reserved += STAGING;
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

GtkWidget *ioc_viewer_new(yyjson_val *plot, GtkWidget *original)
{
    if (!ioc_mesh_candidate(plot) || pending.length + active >= MAX_PENDING || viewers >= MAX_VIEWERS ||
        !gdk_display_prepare_gl(gtk_widget_get_display(original), NULL))
        return original;

    /* The document is borrowed only during render(). The fixed-buffer writer
     * cannot grow past our scratch limit, even on deeply nested metadata. */
    gsize room = MIN(MAX_ENCODED + YYJSON_PADDING_SIZE, MAX_SNAPSHOTS - snapshots);
    if (room <= YYJSON_PADDING_SIZE)
        return original;
    g_autofree char *json = g_try_malloc(room);
    gsize len = json ? yyjson_val_write_buf(json, room, plot, 0, NULL) : 0;
    if (!len || len + YYJSON_PADDING_SIZE > room)
        return original;
    json = g_realloc(json, len + YYJSON_PADDING_SIZE);
    memset(json + len, 0, YYJSON_PADDING_SIZE);
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    ioc_result_loading(panel);
    gtk_widget_set_visible(original, FALSE);
    gtk_box_append(GTK_BOX(panel), original);
    g_signal_connect(panel, "notify::parent", G_CALLBACK(panel_parent), NULL);
    Job *job = g_new0(Job, 1);
    *job = (Job){ panel, g_steal_pointer(&json), len };
    g_object_weak_ref(G_OBJECT(panel), panel_gone, job);
    snapshots += len + YYJSON_PADDING_SIZE;
    g_queue_push_tail(&pending, job);
    dispatch();
    return panel;
}
