/* Cancel both external GTK file choosers on a private Xwayland display. */
#include "private-wayland.h"
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

static const char *const titles[] = { "Open Notebook", "Save Notebook to a New File" };
enum { N_DIALOGS = G_N_ELEMENTS(titles) };

typedef struct {
    Wayland w;
    GPid backend, portal, gui, input;
} Probe;

static int dialog(Display *d, Window win, Atom name)
{
    XWindowAttributes attr;
    XTextProperty text;
    if (!XGetWindowAttributes(d, win, &attr) || attr.map_state != IsViewable ||
        !XGetTextProperty(d, win, &text, name))
        return -1;
    int match = -1;
    for (int i = 0; i < N_DIALOGS; i++) {
        if (text.format == 8 && text.nitems == strlen(titles[i]) && !memcmp(text.value, titles[i], text.nitems))
            match = i;
    }
    XFree(text.value);
    return match;
}

static gboolean dismiss(const Wayland *w)
{
    Display *d = private_display(w);
    if (!d)
        return FALSE;
    Atom name = XInternAtom(d, "_NET_WM_NAME", False);
    KeyCode escape = XKeysymToKeycode(d, XK_Escape);
    if (!name || !escape)
        return FALSE;
    int next = 0;
    while (next < N_DIALOGS) {
        Window root, parent, *windows;
        unsigned count;
        if (!XQueryTree(d, DefaultRootWindow(d), &root, &parent, &windows, &count))
            return FALSE;
        for (unsigned i = 0; i < count; i++) {
            int found = dialog(d, windows[i], name);
            if (found < next)
                continue;
            if (found != next) {
                g_printerr("Expected %s before %s\n", titles[next], titles[found]);
                return FALSE;
            }
            g_usleep(200000);
            if (dialog(d, windows[i], name) != next)
                return FALSE;
            XSetInputFocus(d, windows[i], RevertToParent, CurrentTime);
            if (!XTestFakeKeyEvent(d, escape, True, 0) || !XTestFakeKeyEvent(d, escape, False, 0))
                return FALSE;
            XSync(d, False);
            next++;
            break;
        }
        XFree(windows);
        if (next < N_DIALOGS)
            g_usleep(30000);
    }
    XCloseDisplay(d);
    return TRUE;
}

static gboolean start_service(Wayland *w, GPid *pid, const char *path)
{
    const char *args[] = { path, NULL };
    *pid = launch(w->runtime, args, w->env, NULL);
    int status;
    if (!*pid || interrupted || g_poll(NULL, 0, 600) < 0 || !running(pid, &status)) {
        g_printerr("%s did not start\n", path);
        return FALSE;
    }
    return TRUE;
}

/* Keep synchronous pkg-config and every Xlib call out of the supervising parent. */
static gboolean fork_session(GPid *child)
{
    if (interrupted)
        return FALSE;
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        g_printerr("fork: %s\n", g_strerror(errno));
        return FALSE;
    }
    if (!pid) {
        private_session(GINT_TO_POINTER(parent));
        signal(SIGTERM, SIG_DFL);
    }
    *child = pid;
    return TRUE;
}

static gboolean check(Probe *p, char *test)
{
    Wayland *w = &p->w;
    w->env = g_environ_setenv(w->env, "XDG_CURRENT_DESKTOP", "GTK", TRUE);
    w->env = g_environ_setenv(w->env, "DBUS_SESSION_BUS_ADDRESS", w->address, TRUE);
    w->env = g_environ_setenv(w->env, "DBUS_SYSTEM_BUS_ADDRESS", "disabled:", TRUE);
    g_auto(GStrv) client = g_strdupv(w->env);
    use_x11(w);
    if (!start_service(w, &p->backend, "/usr/lib/xdg-desktop-portal-gtk") ||
        !start_service(w, &p->portal, "/usr/lib/xdg-desktop-portal") || !fork_session(&p->gui))
        return FALSE;
    if (!p->gui) {
        char *libdir = cyllene_libdir();
        if (!libdir)
            _exit(1);
        client = g_environ_setenv(client, "LD_LIBRARY_PATH", libdir, TRUE);
        client = g_environ_setenv(client, "GDK_DEBUG", "portals", TRUE);
        char *args[] = { test, "-p", "/gui/cancel-picker", "-p", "/gui/read-only", NULL };
        execve(test, args, client);
        g_printerr("%s: %s\n", test, g_strerror(errno));
        _exit(1);
    }
    if (!fork_session(&p->input))
        return FALSE;
    if (!p->input)
        _exit(dismiss(w) ? 0 : 1);

    while (!interrupted) {
        int status;
        if (p->gui && !running(&p->gui, &status) && status) {
            g_printerr("test-gui: unexpected wait status %d\n", status);
            return FALSE;
        }
        if (p->input && !running(&p->input, &status) && status) {
            g_printerr("Portal input: unexpected wait status %d\n", status);
            return FALSE;
        }
        if (!p->gui && !p->input)
            return TRUE;
        g_usleep(20000);
    }
    return FALSE;
}

int main(void)
{
    g_autofree char *test = test_tool("test-gui");
    if (!executable(test))
        return 1;
    catch_interrupts();
    struct sigaction action = { .sa_handler = interrupt_run };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGALRM, &action, NULL) < 0) {
        g_printerr("sigaction: %s\n", g_strerror(errno));
        return 1;
    }
    Probe p = { 0 };
    alarm(15);
    gboolean ok = start_wayland(&p.w, "iocaste-portal-XXXXXX") && check(&p, test);
    alarm(0);
    if (interrupted)
        g_printerr("Private GTK portal: %s\n", interrupted == SIGALRM ? "timed out" : "interrupted");
    ok &= stop_session(&p.input);
    ok &= stop_session(&p.gui);
    ok &= stop_session(&p.portal);
    ok &= stop_session(&p.backend);
    ok &= stop_wayland(&p.w);
    if (!ok || interrupted)
        return 1;
    g_print("Dismissed via external GTK portal:\n%s\n%s\n", titles[0], titles[1]);
    return 0;
}
