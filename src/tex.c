#include "tex.h"
#include "render-dir.h"

#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static gboolean expired(gpointer data)
{
    g_cancellable_cancel(data);
    return G_SOURCE_REMOVE;
}

static void ready(GObject *object, GAsyncResult *result, gpointer data)
{
    (void)object;
    GAsyncResult **slot = data;
    *slot = g_object_ref(result);
}

static gboolean read_exact(GInputStream *stream, void *dest, gsize len, GCancellable *deadline)
{
    g_autoptr(GAsyncResult) result = NULL;
    g_input_stream_read_all_async(stream, dest, len, G_PRIORITY_DEFAULT, deadline, ready, &result);
    while (!result)
        g_main_context_iteration(g_main_context_get_thread_default(), TRUE);
    gsize n = 0;
    return g_input_stream_read_all_finish(stream, result, &n, NULL) && n == len;
}

static GBytes *render(const GString *tex, gboolean display, int em, gsize print_pixels,
                      IocTexSize *size, guint *print_scale, GCancellable *cancel)
{
    if (!tex->len || tex->len > IOC_TEX_LIMIT || memchr(tex->str, 0, tex->len) ||
        g_cancellable_is_cancelled(cancel))
        return NULL;
    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (!exe)
        return NULL;
    g_autofree char *bin = g_path_get_dirname(exe);
    /* A build tree can itself be named bin. Both layouts are anchored at
     * the executable, never the notebook directory or PATH. */
    g_autofree char *renderer = g_build_filename(bin, "iocaste-render", NULL);
    if (g_str_has_suffix(bin, "/bin") && !g_file_test(renderer, G_FILE_TEST_IS_DIR)) {
        g_free(renderer);
        renderer = g_canonicalize_filename(IOC_RENDER_DIR, bin);
    }
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
    /* Notebook contents never enter argv or a named file. */
    int fd = memfd_create("iocaste-tex", MFD_CLOEXEC);
    if (fd < 0)
        return NULL;
    g_subprocess_launcher_take_stdin_fd(launcher, fd);
    if (write(fd, tex->str, tex->len) != (ssize_t)tex->len || lseek(fd, 0, SEEK_SET) != 0)
        return NULL;
    char pixels[8], limit[32];
    g_snprintf(pixels, sizeof pixels, "%d", em);
    g_snprintf(limit, sizeof limit, "%" G_GSIZE_FORMAT, print_pixels);
    g_autoptr(GSubprocess) process = g_subprocess_launcher_spawn(launcher, NULL,
        "/usr/bin/bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
        "--ro-bind", "/usr/lib", "/usr/lib", "--symlink", "usr/lib", "/lib64", "--symlink", "usr/lib", "/lib",
        "--ro-bind", "/usr/share/fonts", "/usr/share/fonts", "--ro-bind", "/usr/share/fontconfig", "/usr/share/fontconfig",
        "--ro-bind", "/etc/fonts", "/etc/fonts", "--ro-bind-try", "/var/cache/fontconfig", "/var/cache/fontconfig",
        "--dev", "/dev", "--proc", "/proc", "--ro-bind", renderer, "/app", "--chdir", "/app",
#ifdef __SANITIZE_ADDRESS__
        "--setenv", "ASAN_OPTIONS", "detect_leaks=0",
#endif
        "/app/math", display ? "display" : "inline", pixels, print_pixels ? limit : NULL, NULL);
    if (!process)
        return NULL;
    /* Killing bwrap during its startup handshake can strand its namespace
     * child. Obsolete previews discard output, but only the independent wall
     * deadline can force exit. Drive the timer here, not on the GTK thread. */
    g_autoptr(GMainContext) context = g_main_context_new();
    g_autoptr(GMainContextPusher) push = g_main_context_pusher_new(context);
    g_autoptr(GCancellable) deadline = g_cancellable_new();
    g_autoptr(GSource) timeout = g_timeout_source_new(5000);
    g_source_set_callback(timeout, expired, g_object_ref(deadline), g_object_unref);
    g_source_attach(timeout, context);

    GInputStream *stream = g_subprocess_get_stdout_pipe(process);
    g_autoptr(GBytes) pixels_out = NULL;
    guint scale = 0;
    if (!g_cancellable_is_cancelled(cancel) && read_exact(stream, size, sizeof *size, deadline) &&
        !g_cancellable_is_cancelled(cancel))
        scale = ioc_tex_scale(*size, print_pixels);
    if (scale) {
        if (print_scale)
            *print_scale = scale;
        gsize bytes = size->width * size->height * scale * scale * 4;
        g_autofree guint8 *data = g_malloc(bytes);
        if (read_exact(stream, data, bytes, deadline))
            pixels_out = g_bytes_new_take(g_steal_pointer(&data), bytes);
    }
    g_input_stream_close(stream, NULL, NULL);
    /* A wait started after the read timed out can miss the cancellation
     * signal and block until the child exits on its own. */
    if (!g_cancellable_is_cancelled(deadline)) {
        g_autoptr(GAsyncResult) result = NULL;
        g_subprocess_wait_check_async(process, deadline, ready, &result);
        while (!result)
            g_main_context_iteration(context, TRUE);
        gboolean ok = g_subprocess_wait_check_finish(process, result, NULL);
        if (!g_cancellable_is_cancelled(deadline))
            return ok && !g_cancellable_is_cancelled(cancel) ? g_steal_pointer(&pixels_out) : NULL;
    }
    g_subprocess_force_exit(process);
    g_subprocess_wait(process, NULL, NULL);
    return NULL;
}

GBytes *ioc_tex_render(const GString *tex, gboolean display, int em, IocTexSize *size, GCancellable *cancel)
{
    return render(tex, display, em, 0, size, NULL, cancel);
}

GBytes *ioc_tex_render_print(const GString *tex, gboolean display, gsize pixels_left,
                             IocTexSize *size, guint *scale, GCancellable *cancel)
{
    if (!pixels_left)
        return NULL;
    return render(tex, display, IOC_TEX_PRINT_EM, pixels_left, size, scale, cancel);
}

static gboolean position(GtkOverlay *overlay, GtkWidget *picture, GdkRectangle *rect, gpointer data)
{
    (void)data;
    GtkLabel *label = GTK_LABEL(gtk_overlay_get_child(overlay));
    guint start = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(picture), "tex-offset"));
    PangoRectangle pos;
    pango_layout_index_to_pos(gtk_label_get_layout(label), start, &pos);
    /* Layout offsets start inside the label's CSS padding, not at the overlay. */
    int x, y;
    gtk_label_get_layout_offsets(label, &x, &y);
    graphene_point_t point = GRAPHENE_POINT_INIT(x + MIN(pos.x, pos.x + pos.width) / (float)PANGO_SCALE,
                                                 y + pos.y / (float)PANGO_SCALE);
    if (!gtk_widget_compute_point(GTK_WIDGET(label), GTK_WIDGET(overlay), &point, &point))
        return FALSE;
    rect->x = lroundf(point.x);
    rect->y = lroundf(point.y);
    rect->width = PANGO_PIXELS(ABS(pos.width));
    rect->height = PANGO_PIXELS(pos.height);
    return TRUE;
}

GtkWidget *ioc_tex_overlay(GtkLabel *label)
{
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(label));
    g_signal_connect(overlay, "get-child-position", G_CALLBACK(position), NULL);
    return overlay;
}

static void insert(PangoAttrList *attrs, PangoAttribute *attr, guint start, guint end)
{
    attr->start_index = start;
    attr->end_index = end;
    pango_attr_list_insert(attrs, attr);
}

static void theme(AdwStyleManager *manager, GParamSpec *spec, GtkWidget *picture)
{
    (void)spec;
    if (adw_style_manager_get_dark(manager))
        gtk_widget_add_css_class(picture, "math-dark");
    else
        gtk_widget_remove_css_class(picture, "math-dark");
}

static void copy_math(GSimpleAction *action, GVariant *parameter, GtkWidget *picture)
{
    (void)parameter;
    if (!gtk_widget_get_mapped(picture))
        return;
    const char *text = g_str_equal(g_action_get_name(G_ACTION(action)), "copy-latex")
        ? gtk_picture_get_alternative_text(GTK_PICTURE(picture))
        : g_object_get_data(G_OBJECT(picture), "math-plain");
    gdk_clipboard_set_text(gtk_widget_get_clipboard(picture), text);
}

static void math_menu(GtkWidget *picture, int x, int y)
{
    if (!gtk_widget_get_mapped(picture))
        return;
    GtkWidget *menu = g_object_get_data(G_OBJECT(picture), "math-menu");
    if (!menu) {
        g_autoptr(GMenu) model = g_menu_new();
        g_menu_append(model, "Copy LaTeX", "math.copy-latex");
        if (g_object_get_data(G_OBJECT(picture), "math-plain"))
            g_menu_append(model, "Copy Plain Text", "math.copy-plain");
        menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(model));
        gtk_popover_set_has_arrow(GTK_POPOVER(menu), FALSE);
        gtk_widget_set_parent(menu, picture);
        g_object_set_data(G_OBJECT(picture), "math-menu", menu);
    }
    gtk_popover_set_pointing_to(GTK_POPOVER(menu), &(GdkRectangle){ x, y, 1, 1 });
    gtk_popover_popup(GTK_POPOVER(menu));
}

static void unmap_math(GtkWidget *picture, gpointer data)
{
    (void)data;
    /* GtkPicture doesn't own a popover in its dispose implementation. */
    GtkWidget *menu = g_object_steal_data(G_OBJECT(picture), "math-menu");
    if (menu)
        gtk_widget_unparent(menu);
}

static void context_click(GtkGestureClick *gesture, int n, double x, double y, GtkWidget *picture)
{
    (void)n;
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    gtk_widget_grab_focus(picture);
    math_menu(picture, x, y);
}

static gboolean context_key(GtkWidget *picture, GVariant *args, gpointer data)
{
    (void)args;
    (void)data;
    GtkWidget *view = gtk_widget_get_parent(picture);
    graphene_point_t center = GRAPHENE_POINT_INIT(gtk_widget_get_width(view) / 2, gtk_widget_get_height(view) / 2);
    if (gtk_widget_compute_point(view, picture, &center, &center))
        math_menu(picture, center.x, center.y);
    return TRUE;
}

static void install_copy(GtkWidget *picture, const char *plain)
{
    if (plain)
        g_object_set_data_full(G_OBJECT(picture), "math-plain", g_ref_string_new_intern(plain),
                               (GDestroyNotify)g_ref_string_release);
    g_autoptr(GSimpleActionGroup) group = g_simple_action_group_new();
    const char *names[] = { "copy-latex", "copy-plain" };
    for (guint i = 0; i < (plain ? 2u : 1u); i++) {
        g_autoptr(GSimpleAction) action = g_simple_action_new(names[i], NULL);
        g_signal_connect_object(action, "activate", G_CALLBACK(copy_math), picture, 0);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
    }
    gtk_widget_insert_action_group(picture, "math", G_ACTION_GROUP(group));
    gtk_widget_set_focusable(picture, TRUE);
    gtk_widget_set_tooltip_text(picture, "Right-click or Shift+F10 to copy · Ctrl+C copies LaTeX");
    g_signal_connect(picture, "unmap", G_CALLBACK(unmap_math), NULL);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    g_signal_connect_object(click, "pressed", G_CALLBACK(context_click), picture, 0);
    gtk_widget_add_controller(picture, GTK_EVENT_CONTROLLER(click));

    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys), gtk_shortcut_new(
        gtk_shortcut_trigger_parse_string("Menu|<Shift>F10"), gtk_callback_action_new(context_key, NULL, NULL)));
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys), gtk_shortcut_new(
        gtk_keyval_trigger_new(GDK_KEY_c, GDK_CONTROL_MASK), gtk_named_action_new("math.copy-latex")));
    gtk_widget_add_controller(picture, keys);
}

/* AUTOMATIC can take the bar's height out of the equation on the first
 * frame. Keep the viewport scrollable, but show the bar only when GTK
 * also reserves its space (unless the desktop uses overlay scrollbars). */
static GtkPolicyType equation_policy(GtkAdjustment *pan)
{
    return gtk_adjustment_get_upper(pan) > gtk_adjustment_get_page_size(pan) ? GTK_POLICY_ALWAYS : GTK_POLICY_EXTERNAL;
}

static gboolean equation_scrollbar(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)clock;
    (void)data;
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(widget);
    GtkAdjustment *pan = gtk_scrolled_window_get_hadjustment(scroll);
    gtk_scrolled_window_set_policy(scroll, equation_policy(pan), GTK_POLICY_NEVER);
    return G_SOURCE_REMOVE;
}

static void equation_width(GtkAdjustment *pan, GtkScrolledWindow *scroll)
{
    /* Changing policy inside allocation would invalidate the current layout. */
    GtkPolicyType policy;
    gtk_scrolled_window_get_policy(scroll, &policy, NULL);
    if (policy != equation_policy(pan))
        gtk_widget_add_tick_callback(GTK_WIDGET(scroll), equation_scrollbar, NULL, NULL);
}

void ioc_tex_show(GtkWidget *slot, GdkTexture *texture, const char *tex, char *plain, guint start, IocTexSize size)
{
    GtkWidget *picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(texture));
    gtk_picture_set_alternative_text(GTK_PICTURE(picture), tex);
    AdwStyleManager *manager = adw_style_manager_get_default();
    g_signal_connect_object(manager, "notify::dark", G_CALLBACK(theme), picture, 0);
    theme(manager, NULL, picture);
    if (ADW_IS_CLAMP(slot)) {
        install_copy(picture, plain);
        g_free(plain);
        adw_clamp_set_maximum_size(ADW_CLAMP(slot), size.width);
        adw_clamp_set_tightening_threshold(ADW_CLAMP(slot), size.width);
        /* The texture is supersampled. Keep the logical box at every zoom
         * level and pan only the equation when its column is narrower. */
        gtk_widget_set_size_request(picture, size.width, size.height);
        gtk_widget_set_halign(picture, GTK_ALIGN_CENTER);
        GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
        gtk_scrolled_window_set_policy(scroll, GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
        gtk_scrolled_window_set_child(scroll, picture);
        g_signal_connect_object(gtk_scrolled_window_get_hadjustment(scroll), "changed",
                                G_CALLBACK(equation_width), scroll, 0);
        gtk_viewport_set_scroll_to_focus(GTK_VIEWPORT(gtk_scrolled_window_get_child(scroll)), FALSE);
        adw_clamp_set_child(ADW_CLAMP(slot), GTK_WIDGET(scroll));
        return;
    }
    /* Shape only the opening dollar as a box. The rest takes no space,
     * but selection, copying and accessibility still see the complete TeX. */
    GtkLabel *label = GTK_LABEL(gtk_overlay_get_child(GTK_OVERLAY(slot)));
    guint end = start + strlen(tex);
    PangoAttrList *old = gtk_label_get_attributes(label);
    g_autoptr(PangoAttrList) attrs = old ? pango_attr_list_copy(old) : pango_attr_list_new();
    PangoRectangle empty = {0};
    PangoRectangle box = { 0, -(int)size.baseline * PANGO_SCALE, size.width * PANGO_SCALE, size.height * PANGO_SCALE };
    insert(attrs, pango_attr_shape_new(&empty, &box), start, start + 1);
    insert(attrs, pango_attr_shape_new(&empty, &empty), start + 1, end);
    insert(attrs, pango_attr_allow_breaks_new(FALSE), start, end);
    gtk_label_set_attributes(label, attrs);
    gtk_widget_set_can_target(picture, FALSE);
    g_object_set_data(G_OBJECT(picture), "tex-offset", GUINT_TO_POINTER(start));
    gtk_overlay_add_overlay(GTK_OVERLAY(slot), picture);
}
