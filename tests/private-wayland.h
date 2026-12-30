#pragma once

#include "private-run.h"
#include <X11/Xauth.h>
#include <X11/Xlib.h>

#include <stdio.h>
#include <sys/random.h>
#include <sys/socket.h>

typedef struct {
    char *runtime, *address;
    char display[24];
    GStrv env;
    GPid bus, mutter, xwayland;
} Wayland;


static gboolean stop_wayland(Wayland *w)
{
    gboolean ok = stop_session(&w->xwayland);
    ok &= stop_session(&w->mutter);
    ok &= stop_session(&w->bus);
    g_strfreev(w->env);
    g_free(w->address);
    ok &= remove_scratch(w->runtime);
    g_free(w->runtime);
    return ok;
}

/* An empty number matches the display Xwayland will allocate. Never consult
 * the login's authority file or pass its cookies to this server. */
static gboolean make_authority(const char *path)
{
    char cookie[16], host[256];
    if (gethostname(host, sizeof host) || getrandom(cookie, sizeof cookie, 0) != sizeof cookie)
        return FALSE;
    Xauth auth = {
        .family = FamilyLocal, .address_length = strlen(host), .address = host,
        .number_length = 0, .number = "", .name_length = 18, .name = "MIT-MAGIC-COOKIE-1",
        .data_length = sizeof cookie, .data = cookie,
    };
    FILE *file = g_fopen(path, "wb");
    if (!file)
        return FALSE;
    gboolean ok = XauWriteAuth(file, &auth);
    return fclose(file) == 0 && ok;
}

/* Check the peer on every connection used for input, not just at startup:
 * Xwayland can exit and the display number can be recycled. */
static Display *private_display(const Wayland *w)
{
    const char *auth = g_environ_getenv(w->env, "XAUTHORITY");
    if (!auth || !w->xwayland || setenv("XAUTHORITY", auth, 1) || unsetenv("XAUTHLOCALHOSTNAME"))
        return NULL;
    g_autofree char *name = g_strconcat("unix/", w->display, NULL);
    Display *d = XOpenDisplay(name);
    struct ucred peer;
    socklen_t size = sizeof peer;
    if (d && (getsockopt(ConnectionNumber(d), SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
              peer.pid != w->xwayland || DisplayWidth(d, 0) != 1280 || DisplayHeight(d, 0) != 960)) {
        XCloseDisplay(d);
        return NULL;
    }
    return d;
}

static inline void use_x11(Wayland *w)
{
    w->env = g_environ_unsetenv(w->env, "WAYLAND_DISPLAY");
    w->env = g_environ_setenv(w->env, "DISPLAY", w->display, TRUE);
    w->env = g_environ_setenv(w->env, "GDK_BACKEND", "x11", TRUE);
    w->env = g_environ_setenv(w->env, "GTK_IM_MODULE", "gtk-im-context-simple", TRUE);
}

static gboolean check_screen(Wayland *w, int fd, gint64 until)
{
    w->display[0] = ':';
    gsize n = 1;
    for (;;) {
        GPollFD pollfd = { .fd = fd, .events = G_IO_IN };
        gint64 left = until - g_get_monotonic_time();
        char c;
        if (interrupted || left <= 0 || g_poll(&pollfd, 1, (left + 999) / 1000) != 1 || read(fd, &c, 1) != 1)
            return FALSE;
        if (c == '\n')
            break;
        if (!g_ascii_isdigit(c) || n + 1 >= sizeof w->display)
            return FALSE;
        w->display[n++] = c;
    }
    w->display[n] = 0;
    int status;
    if (n == 1 || !running(&w->xwayland, &status))
        return FALSE;

    /* Keep blocking Xlib calls inside the same 15 s startup deadline. */
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == -1)
        return FALSE;
    if (!pid) {
        private_session(GINT_TO_POINTER(parent));
        signal(SIGTERM, SIG_DFL);
        Display *d = private_display(w);
        if (!d)
            _exit(1);
        XWarpPointer(d, None, DefaultRootWindow(d), 0, 0, 0, 0, 1250, 950);
        XSync(d, False);
        XCloseDisplay(d);
        _exit(0);
    }
    return wait_for(pid, "private Xwayland screen", until, 0);
}

static gboolean start_wayland(Wayland *w, const char *pattern)
{
    g_autoptr(GError) error = NULL;
    w->runtime = g_dir_make_tmp(pattern, &error);
    if (!w->runtime) {
        g_printerr("Private runtime: %s\n", error->message);
        return FALSE;
    }
    gint64 until = deadline(15);
    char *base[] = { "PATH=/bin:/usr/bin", "LANG=C.UTF-8", "GSETTINGS_BACKEND=memory",
                     "GIO_USE_VFS=local", "LIBGL_ALWAYS_SOFTWARE=1", "GTK_A11Y=none", NULL };
    w->env = g_strdupv(base);
    w->env = g_environ_setenv(w->env, "HOME", w->runtime, TRUE);
    w->env = g_environ_setenv(w->env, "TMPDIR", w->runtime, TRUE);
    w->env = g_environ_setenv(w->env, "XDG_RUNTIME_DIR", w->runtime, TRUE);
    g_autofree char *socket = g_build_filename(w->runtime, "mutter-bus", NULL);
    g_autofree char *escaped = g_dbus_address_escape_value(socket);
    w->address = g_strconcat("unix:path=", escaped, NULL);
    g_autofree char *option = g_strconcat("--address=", w->address, NULL);
    const char *bus[] = { "dbus-daemon", "--session", "--nofork", option, NULL };
    w->bus = launch(w->runtime, bus, w->env, NULL);
    if (!wait_socket(&w->bus, socket, until))
        return FALSE;
    w->env = g_environ_setenv(w->env, "DBUS_SESSION_BUS_ADDRESS", w->address, TRUE);
    const char *mutter[] = { "mutter", "--headless", "--no-x11", "--wayland-display=benchmark",
                             "--virtual-monitor=1280x960", NULL };
    g_autofree char *display = g_build_filename(w->runtime, "benchmark", NULL);
    w->mutter = launch(w->runtime, mutter, w->env, NULL);
    if (!wait_socket(&w->mutter, display, until))
        return FALSE;

    g_autofree char *auth = g_build_filename(w->runtime, "Xauthority", NULL);
    if (!make_authority(auth)) {
        g_printerr("Could not create private Xauthority\n");
        return FALSE;
    }
    w->env = g_environ_setenv(w->env, "XAUTHORITY", auth, TRUE);
    w->env = g_environ_setenv(w->env, "WAYLAND_DISPLAY", "benchmark", TRUE);
    const char *xserver[] = { "Xwayland", "-geometry", "1280x960", "-shm", "-noreset", "-nolisten", "tcp",
                              "-auth", auth, "-displayfd", "1", NULL };
    g_autofd int fd = -1;
    w->xwayland = launch(w->runtime, xserver, w->env, &fd);
    int status;
    if (!w->xwayland || !check_screen(w, fd, until) || !running(&w->xwayland, &status)) {
        g_printerr("Private Xwayland display failed to start\n");
        return FALSE;
    }
    w->env = g_environ_setenv(w->env, "DBUS_SESSION_BUS_ADDRESS", "disabled:", TRUE);
    w->env = g_environ_setenv(w->env, "GDK_BACKEND", "wayland", TRUE);
    w->env = g_environ_setenv(w->env, "GDK_SCALE", "1", TRUE);
    w->env = g_environ_setenv(w->env, "GDK_DPI_SCALE", "1", TRUE);
    w->env = g_environ_setenv(w->env, "GSK_RENDERER", "cairo", TRUE);
    w->env = g_environ_setenv(w->env, "GTK_IM_MODULE", "wayland", TRUE);
    w->env = g_environ_setenv(w->env, "G_DEBUG", "fatal-criticals", TRUE);
    return TRUE;
}
