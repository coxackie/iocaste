/* Only the isolated N8 launcher may run this XTest client. */
#include "n8-ui.h"
#include "private-wayland.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/XTest.h>
#include <cairo.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Node, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(DBusMessage, dbus_message_unref)

static Wayland session;
static Display *display;
static Window root, window;
static DBusConnection *bus;
static Node *desktop, *app;
static GPtrArray *matches;
static GPid pid;
static const char *book, *theme;

static gboolean app_running(void)
{
    int status = -1;
    if (running(&pid, &status))
        return TRUE;
    if (status == -1)
        fail("could not wait for iocaste");
    if (window)
        fail("iocaste exited unexpectedly (%s %d)", WIFSIGNALED(status) ? "signal" : "status",
             WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    return FALSE;
}

void fail(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    g_autofree char *message = g_strdup_vprintf(format, args);
    va_end(args);
    g_printerr("FAIL %s %s: %s\n", book ? book : "desktop", theme ? theme : "", message);
    static gboolean capturing;
    if (!capturing && window && pid && app_running()) {
        capturing = TRUE;
        g_autofree char *name = g_strdup_printf("failed-%s-%s", book, theme);
        shot(name);
    }
    exit(EXIT_FAILURE);
}

static DBusMessage *call(const char *owner, const char *path, const char *interface, const char *method)
{
    g_autoptr(DBusMessage) request = dbus_message_new_method_call(owner, path, interface, method);
    DBusError error = DBUS_ERROR_INIT;
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, request, 3000, &error);
    if (!reply)
        fail("%s.%s: %s", interface, method, error.message);
    return reply;
}

void desktop_start(void)
{
    /* Check the actual executable, not argv[0]. Reject inherited endpoints
     * before even starting the helper (which positions the private pointer). */
    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (g_strcmp0(exe, "/tests/n8-checks") || g_getenv("DISPLAY") || g_getenv("WAYLAND_DISPLAY") ||
        g_getenv("XAUTHORITY") || g_getenv("DBUS_SESSION_BUS_ADDRESS") || g_getenv("AT_SPI_BUS_ADDRESS") ||
        g_getenv("XDG_RUNTIME_DIR") || !g_file_test("/app/iocaste", G_FILE_TEST_IS_EXECUTABLE) ||
        !g_file_test("/out", G_FILE_TEST_IS_DIR))
        fail("run via the isolated N8 desktop launcher");
    g_autoptr(GDir) kernels = g_dir_open("/usr/share/jupyter/kernels", 0, NULL);
    CHECK(kernels && !g_dir_read_name(kernels));
    alarm(15);
    CHECK(start_wayland(&session, "n8-XXXXXX"));
    use_x11(&session);
    const char *runtime = session.runtime;
    for (char **entry = session.env; *entry; entry++) {
        const char *value = strchr(*entry, '=');
        g_autofree char *key = g_strndup(*entry, value - *entry);
        CHECK(g_setenv(key, value + 1, TRUE));
    }

    const char *name = g_getenv("DISPLAY");
    g_autofree char *auth = g_build_filename(runtime, "Xauthority", NULL);
    CHECK(name && g_regex_match_simple("^:[0-9]+$", name, 0, 0));
    CHECK(!g_strcmp0(g_getenv("HOME"), runtime) && !g_strcmp0(g_getenv("XDG_RUNTIME_DIR"), runtime));
    CHECK(!g_strcmp0(g_getenv("XAUTHORITY"), auth) && g_file_test(auth, G_FILE_TEST_IS_REGULAR));
    CHECK(!g_strcmp0(g_getenv("GDK_BACKEND"), "x11"));
    display = private_display(&session);
    CHECK(display);
    root = DefaultRootWindow(display);
    CHECK(DisplayWidth(display, DefaultScreen(display)) == 1280 && DisplayHeight(display, DefaultScreen(display)) == 960);
    int event, error, major, minor;
    CHECK(XTestQueryExtension(display, &event, &error, &major, &minor));

    CHECK(g_setenv("DBUS_SESSION_BUS_ADDRESS", session.address, TRUE));
    CHECK(g_setenv("GTK_A11Y", "atspi", TRUE));
    CHECK(g_setenv("G_DEBUG", "fatal-criticals", TRUE));
    CHECK(g_setenv("ADW_DEBUG_COLOR_SCHEME", "prefer-light", TRUE));
    CHECK(g_setenv("LD_LIBRARY_PATH", "/app", TRUE));
    CHECK(g_setenv("IOCASTE_DISABLE_RECOVERY", "1", TRUE));
    bus = dbus_bus_get(DBUS_BUS_SESSION, NULL);
    CHECK(bus);
    g_autoptr(DBusMessage) reply = call("org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress");
    const char *a11y;
    CHECK(dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &a11y, DBUS_TYPE_INVALID));
    CHECK(g_setenv("AT_SPI_BUS_ADDRESS", a11y, TRUE));
    CHECK(atspi_init() == 0);
    desktop = atspi_get_desktop(0);
    CHECK(desktop);
    g_autofree char *dir = g_build_filename(runtime, "large", "gtk-4.0", NULL);
    g_autofree char *settings = g_build_filename(dir, "settings.ini", NULL);
    CHECK(g_mkdir_with_parents(dir, 0700) == 0);
    CHECK(g_file_set_contents(settings, "[Settings]\ngtk-font-name=Adwaita Sans 14\n", -1, NULL));
    alarm(0);
}

void desktop_stop(void)
{
    g_clear_object(&desktop);
    atspi_exit();
    dbus_connection_unref(bus);
    XCloseDisplay(display);
    CHECK(stop_wayland(&session));
}

static unsigned char *property(Window win, const char *name, Atom type, int bits)
{
    Atom actual;
    int format;
    unsigned long length, left;
    unsigned char *data = NULL;
    if (XGetWindowProperty(display, win, XInternAtom(display, name, False), 0, 1024, False, type,
                           &actual, &format, &length, &left, &data) == Success && format == bits && length && !left)
        return data;
    XFree(data);
    return NULL;
}

static char *window_text(const char *name)
{
    unsigned char *data = property(window, name, AnyPropertyType, 8);
    char *value = g_strdup((char *)data);
    XFree(data);
    return value;
}

void expect_action(const char *name)
{
    g_autofree char *owner = window_text("_GTK_UNIQUE_BUS_NAME");
    g_autofree char *path = window_text("_GTK_WINDOW_OBJECT_PATH");
    CHECK(owner && *owner && path && *path);
    g_autoptr(DBusMessage) reply = call(owner, path, "org.gtk.Actions", "List");
    DBusMessageIter args, actions;
    CHECK(dbus_message_has_signature(reply, "as"));
    dbus_message_iter_init(reply, &args);
    dbus_message_iter_recurse(&args, &actions);
    while (dbus_message_iter_get_arg_type(&actions) == DBUS_TYPE_STRING) {
        const char *action;
        dbus_message_iter_get_basic(&actions, &action);
        if (g_str_equal(action, name))
            return;
        dbus_message_iter_next(&actions);
    }
    fail("missing win.%s", name);
}

static Window *children(unsigned *count)
{
    Window parent, top, *list;
    CHECK(XQueryTree(display, root, &top, &parent, &list, count));
    return list;
}

static gboolean painted(Window win)
{
    XWindowAttributes a;
    if (!XGetWindowAttributes(display, win, &a) || a.map_state != IsViewable || a.width < 640 || a.height < 480)
        return FALSE;
    unsigned long *owner = (unsigned long *)property(win, "_NET_WM_PID", XA_CARDINAL, 32);
    gboolean ours = owner && *owner == (unsigned long)pid;
    XFree(owner);
    if (!ours)
        return FALSE;
    /* Sample the blue channel of the same header strip as the load probes. */
    XImage *image = XGetImage(display, win, 32, 12, 600, 56, AllPlanes, ZPixmap);
    CHECK(image);
    gboolean seen[256] = {0};
    int colors = 0;
    for (int y = 0; y < image->height; y++) {
        for (int x = 0; x < image->width; x++) {
            unsigned blue = XGetPixel(image, x, y) & 255;
            if (!seen[blue]) {
                seen[blue] = TRUE;
                colors++;
            }
        }
    }
    XDestroyImage(image);
    return colors > 32;
}

static void wait_window(const char *title)
{
    while (!window) {
        CHECK(app_running());
        unsigned n;
        Window *list = children(&n);
        for (unsigned i = 0; i < n && !window; i++)
            if (painted(list[i]))
                window = list[i];
        XFree(list);
        if (!window)
            g_usleep(3000);
    }
    XSetInputFocus(display, window, RevertToParent, CurrentTime);
    XSync(display, False);
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    do {
        g_autofree char *actual = window_text("_NET_WM_NAME");
        if (!g_strcmp0(actual, title))
            return;
        g_usleep(60000);
    } while (g_get_monotonic_time() < end);
    fail("timed out waiting for window title %s", title);
}

static Node *wait_application(void)
{
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    do {
        atspi_accessible_clear_cache(desktop);
        int n = atspi_accessible_get_child_count(desktop, NULL);
        for (int i = 0; i < n; i++) {
            g_autoptr(Node) child = atspi_accessible_get_child_at_index(desktop, i, NULL);
            if (child && atspi_accessible_get_process_id(child, NULL) == (guint)pid)
                return g_steal_pointer(&child);
        }
        g_usleep(60000);
    } while (g_get_monotonic_time() < end);
    fail("timed out waiting for AT-SPI application %d", pid);
}

void open_book(const char *name, const char *json, const char *style)
{
    const char *runtime = session.runtime;
    book = name;
    theme = style;
    g_autofree char *title = g_strconcat(name, ".ipynb", NULL);
    g_autofree char *path = g_build_filename(runtime, title, NULL);
    CHECK(g_file_set_contents(path, json, -1, NULL));
    g_auto(GStrv) env = g_get_environ();
    if (g_str_equal(theme, "large")) {
        g_autofree char *config = g_build_filename(runtime, "large", NULL);
        env = g_environ_setenv(env, "XDG_CONFIG_HOME", config, TRUE);
    } else if (g_str_equal(theme, "dark"))
        env = g_environ_setenv(env, "ADW_DEBUG_COLOR_SCHEME", "prefer-dark", TRUE);
    else if (g_str_equal(theme, "high-contrast"))
        env = g_environ_setenv(env, "ADW_DEBUG_HIGH_CONTRAST", "1", TRUE);
    else
        CHECK(g_str_equal(theme, "light"));

    alarm(15);
    const char *argv[] = { "/app/iocaste", path, NULL };
    pid = launch(runtime, argv, env, NULL);
    CHECK(pid);
    wait_window(title);
    g_autofree char *maps_path = g_strdup_printf("/proc/%d/maps", pid);
    g_autofree char *maps = NULL;
    CHECK(g_file_get_contents(maps_path, &maps, NULL, NULL) && strstr(maps, "/app/libcyllene.so.0"));
    app = wait_application();
    matches = g_ptr_array_new_with_free_func(g_object_unref);
    resize(920, 700);
}

void close_book(void)
{
    CHECK(app_running());
    g_clear_pointer(&matches, g_ptr_array_unref);
    g_clear_object(&app);
    window = None;
    CHECK(stop_session(&pid));
    alarm(0);
    g_print("PASS %s %s\n", book, theme);
}

static XWindowAttributes geometry(void)
{
    XWindowAttributes a;
    CHECK(XGetWindowAttributes(display, window, &a));
    return a;
}

void resize(int width, int height)
{
    XMoveResizeWindow(display, window, 0, 0, width, height);
    XSync(display, False);
    g_usleep(450000);
    XWindowAttributes a = geometry();
    if (a.x || a.y || a.width != width || a.height != height)
        fail("requested %dx%d at origin, got %dx%d at (%d,%d)", width, height, a.width, a.height, a.x, a.y);
}

XImage *capture(const char *name)
{
    CHECK(app_running());
    XWindowAttributes size = geometry();
    int width = size.width, height = size.height;
    unsigned n;
    Window *list = children(&n);
    for (unsigned i = 0; i < n; i++) {
        XWindowAttributes a;
        if (XGetWindowAttributes(display, list[i], &a) && a.map_state == IsViewable) {
            width = MAX(width, MIN(1280, a.x + a.width));
            height = MAX(height, MIN(960, a.y + a.height));
        }
    }
    XFree(list);
    XImage *image = XGetImage(display, root, 0, 0, width, height, AllPlanes, ZPixmap);
    CHECK(image && image->bits_per_pixel == 32 && image->byte_order == (G_BYTE_ORDER == G_LITTLE_ENDIAN ? LSBFirst : MSBFirst));
    CHECK(image->red_mask == 0xff0000 && image->green_mask == 0xff00 && image->blue_mask == 0xff);
    cairo_surface_t *surface = cairo_image_surface_create_for_data((unsigned char *)image->data, CAIRO_FORMAT_RGB24,
                                                                  width, height, image->bytes_per_line);
    g_autofree char *path = g_strdup_printf("/out/%s-%dx%d.png", name, size.width, size.height);
    cairo_status_t status = cairo_surface_write_to_png(surface, path);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS)
        fail("%s: %s", path, cairo_status_to_string(status));
    return image;
}

void shot(const char *name)
{
    XImage *image = capture(name);
    XDestroyImage(image);
}

/* Rootful Xwayland needs XKB locks for XTest chords. Check the effective
 * modifiers on the same private connection before synthesizing each event pair. */
static void modifiers(unsigned mask, unsigned value)
{
    CHECK(app_running());
    CHECK(XkbLockModifiers(display, XkbUseCoreKbd, mask, value));
    XSync(display, False);
    Window top, child;
    int rx, ry, x, y;
    unsigned actual;
    CHECK(XQueryPointer(display, root, &top, &child, &rx, &ry, &x, &y, &actual));
    CHECK(actual == value);
}

void pointer(Node *target, unsigned button, unsigned mask)
{
    Rect r = bounds(target);
    pointer_at(r.x + r.width / 2, r.y + r.height / 2, button, mask);
}

void pointer_at(int x, int y, unsigned button, unsigned mask)
{
    Rect v = bounds(expect(NULL, "scroll pane"));
    CHECK(v.x <= x && x < v.x + v.width && v.y <= y && y < v.y + v.height);
    /* GTK window coordinates include the client-side frame. */
    int inset = (geometry().width - v.width) / 2 - v.x;
    modifiers(mask, mask);
    CHECK(XTestFakeMotionEvent(display, DefaultScreen(display), x + inset, y + inset, 0));
    XSync(display, False);
    g_usleep(120000);
    if (button) {
        CHECK(XTestFakeButtonEvent(display, button, True, 0));
        CHECK(XTestFakeButtonEvent(display, button, False, 0));
        XSync(display, False);
    }
    modifiers(mask, 0);
    g_usleep(150000);
}

void key(const char *chord)
{
    g_auto(GStrv) parts = g_strsplit(chord, "+", -1);
    unsigned mask = 0;
    char **part = parts;
    for (; part[1]; part++) {
        if (g_str_equal(*part, "Alt"))
            mask |= Mod1Mask;
        else if (g_str_equal(*part, "Ctrl"))
            mask |= ControlMask;
        else if (g_str_equal(*part, "Shift"))
            mask |= ShiftMask;
        else
            fail("unknown modifier: %s", chord);
    }
    KeyCode code = XKeysymToKeycode(display, XStringToKeysym(*part));
    if (!code)
        fail("no keycode: %s", chord);
    modifiers(mask, mask);
    CHECK(XTestFakeKeyEvent(display, code, True, 0));
    CHECK(XTestFakeKeyEvent(display, code, False, 0));
    XSync(display, False);
    modifiers(mask, 0);
    g_usleep(!mask && strlen(*part) == 1 ? 30000 : 200000);
}

void type_word(const char *word)
{
    for (; *word; word++)
        key((char[]){ *word, 0 });
}

gboolean state(Node *node, AtspiStateType flag)
{
    CHECK(node);
    AtspiStateSet *set = atspi_accessible_get_state_set(node);
    CHECK(set);
    gboolean result = atspi_state_set_contains(set, flag);
    g_object_unref(set);
    return result;
}

Rect bounds(Node *node)
{
    CHECK(node);
    AtspiComponent *component = atspi_accessible_get_component_iface(node);
    CHECK(component);
    g_autofree Rect *r = atspi_component_get_extents(component, ATSPI_COORD_TYPE_WINDOW, NULL);
    g_object_unref(component);
    CHECK(r);
    return *r;
}

gboolean fits(Rect r, Rect v)
{
    return r.width > 0 && r.height > 0 && v.x <= r.x && r.x + r.width <= v.x + v.width &&
           v.y <= r.y && r.y + r.height <= v.y + v.height;
}

char *name_of(Node *node)
{
    CHECK(node);
    char *name = atspi_accessible_get_name(node, NULL);
    CHECK(name);
    return name;
}

gboolean role_is(Node *node, const char *role)
{
    g_autofree char *actual = atspi_accessible_get_role_name(node, NULL);
    CHECK(actual);
    return g_str_equal(actual, role);
}

static gboolean is_node(Node *node, const char *name, const char *role)
{
    if (name) {
        g_autofree char *actual = name_of(node);
        if (!g_str_equal(actual, name))
            return FALSE;
    }
    return !role || role_is(node, role);
}

/* Stop polling walks at the first match, especially the first focused node.
 * Layout checks instead need a complete, ordered snapshot. */
static Node *walk(Node *node, GPtrArray *nodes, const char *name, const char *role, gboolean focus, gboolean *stale)
{
    atspi_accessible_clear_cache(node);
    if (nodes)
        g_ptr_array_add(nodes, g_object_ref(node));
    else if (focus ? state(node, ATSPI_STATE_FOCUSED) : is_node(node, name, role))
        return g_object_ref(node);
    int count = atspi_accessible_get_child_count(node, NULL);
    /* A closing dialog can disappear after GetChildAtIndex. Restart from
     * the root: an incomplete walk cannot establish that a widget is gone. */
    if (count < 0 && state(node, ATSPI_STATE_DEFUNCT)) {
        *stale = TRUE;
        return NULL;
    }
    CHECK(count >= 0);
    for (int i = 0; i < count; i++) {
        /* Filtering can shrink a list between these two AT-SPI calls. */
        g_autoptr(Node) child = atspi_accessible_get_child_at_index(node, i, NULL);
        if (!child) {
            *stale = TRUE;
            return NULL;
        }
        Node *found = walk(child, nodes, name, role, focus, stale);
        if (found || *stale)
            return found;
    }
    return NULL;
}

GPtrArray *tree(Node *start)
{
    GPtrArray *nodes = g_ptr_array_new_with_free_func(g_object_unref);
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    do {
        gboolean stale = FALSE;
        walk(start ? start : app, nodes, NULL, NULL, FALSE, &stale);
        if (!stale)
            return nodes;
        g_ptr_array_set_size(nodes, 0);
        g_usleep(60000);
    } while (g_get_monotonic_time() < end);
    fail("could not get a complete AT-SPI tree before timeout");
}

Node *find(GPtrArray *nodes, const char *name, const char *role)
{
    for (guint i = 0; i < nodes->len; i++) {
        Node *node = g_ptr_array_index(nodes, i);
        if (is_node(node, name, role))
            return node;
    }
    return NULL;
}

static Node *wait_node(const char *name, const char *role, gboolean gone)
{
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    do {
        gboolean stale = FALSE;
        g_autoptr(Node) node = walk(app, NULL, name, role, FALSE, &stale);
        if (gone && !node && !stale)
            return NULL;
        if (!gone && node) {
            g_ptr_array_add(matches, node);
            return g_steal_pointer(&node);
        }
        g_usleep(60000);
    } while (g_get_monotonic_time() < end);
    fail("timed out waiting for %s '%s'%s", role ? role : "widget", name ? name : "*", gone ? " to disappear" : "");
}

Node *expect(const char *name, const char *role)
{
    return wait_node(name, role, FALSE);
}

void wait_gone(const char *name, const char *role)
{
    wait_node(name, role, TRUE);
}

Node *focused(const char *name, const char *role, const char *description)
{
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    g_autofree char *actual = NULL;
    do {
        gboolean stale = FALSE;
        g_autoptr(Node) node = walk(app, NULL, NULL, NULL, TRUE, &stale);
        g_clear_pointer(&actual, g_free);
        if (node) {
            g_autofree char *n = atspi_accessible_get_name(node, NULL);
            g_autofree char *r = atspi_accessible_get_role_name(node, NULL);
            g_autofree char *d = atspi_accessible_get_description(node, NULL);
            if ((!name || !g_strcmp0(n, name)) && (!role || !g_strcmp0(r, role)) &&
                (!description || (d && strstr(d, description)))) {
                g_ptr_array_add(matches, node);
                return g_steal_pointer(&node);
            }
            actual = g_strdup_printf("%s '%s' (%s)", r, n, d);
        }
        g_usleep(60000);
    } while (g_get_monotonic_time() < end);
    g_autoptr(GPtrArray) nodes = tree(NULL);
    fail("expected focus %s '%s' (%s); actual: %s%s", role ? role : "*", name ? name : "*",
         description ? description : "*", actual ? actual : "none",
         find(nodes, name, role) ? "" : "; target absent from AT-SPI tree");
}

Node *press(const char *chord, const char *name, const char *role, const char *description)
{
    key(chord);
    return focused(name, role, description);
}
