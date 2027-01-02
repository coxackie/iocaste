#include "window.h"

/* Scale the live GTK subtree, not a picture of it. Give the column the
 * corresponding logical width so text wraps and GTK can pick child widgets
 * with the same transform it uses to draw them. */
typedef struct {
    GtkWidget parent;
    double wheel;
    guint percent;
} IocPage;
typedef GtkWidgetClass IocPageClass;
G_DEFINE_FINAL_TYPE(IocPage, ioc_page, GTK_TYPE_WIDGET)


static guint zoom_changed;

static GtkSizeRequestMode request_mode(GtkWidget *page)
{
    (void)page;
    return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static int logical(int size, guint percent)
{
    return size < 0 ? -1 : MIN((gint64)size * 100 / percent, G_MAXINT);
}

static void measure(GtkWidget *page, GtkOrientation direction, int for_size, int *minimum, int *natural,
                    int *min_baseline, int *nat_baseline)
{
    (void)min_baseline;
    (void)nat_baseline;
    guint percent = ((IocPage *)page)->percent;
    gtk_widget_measure(gtk_widget_get_first_child(page), direction, logical(for_size, percent),
                       minimum, natural, NULL, NULL);
    *minimum = MIN(((gint64)*minimum * percent + 99) / 100, G_MAXINT);
    *natural = MIN(((gint64)*natural * percent + 99) / 100, G_MAXINT);
}

static void allocate(GtkWidget *page, int width, int height, int baseline)
{
    (void)baseline;
    guint percent = ((IocPage *)page)->percent;
    float factor = percent / 100.f;
    gtk_widget_allocate(gtk_widget_get_first_child(page), logical(width, percent), logical(height, percent), -1,
                        percent == 100 ? NULL : gsk_transform_scale(NULL, factor, factor));
}

static void dispose(GObject *object)
{
    GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(object));
    if (child)
        gtk_widget_unparent(child);
    G_OBJECT_CLASS(ioc_page_parent_class)->dispose(object);
}

static void ioc_page_class_init(IocPageClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = dispose;
    klass->get_request_mode = request_mode;
    klass->measure = measure;
    klass->size_allocate = allocate;
    gtk_widget_class_set_accessible_role(klass, GTK_ACCESSIBLE_ROLE_GENERIC);
    zoom_changed = g_signal_new("zoom-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                                NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void ioc_page_init(IocPage *page)
{
    page->percent = 100;
}

static void reset_wheel(IocPage *page)
{
    page->wheel = 0;
}

static gboolean margin_scroll(GtkEventControllerScroll *scroll, double dx, double dy, IocPage *page)
{
    (void)dx;
    GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(scroll));
    if (!dy || (state & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK) {
        reset_wheel(page);
        return FALSE;
    }
    /* DISCRETE would also swallow small *unmodified* touchpad deltas. */
    if (gtk_event_controller_scroll_get_unit(scroll) == GDK_SCROLL_UNIT_SURFACE)
        dy /= 40.;
    if (dy * page->wheel < 0)
        reset_wheel(page);
    page->wheel += dy;
    if (page->wheel >= 1 || page->wheel <= -1) {
        gtk_widget_activate_action(GTK_WIDGET(page), dy < 0 ? "win.zoom-in" : "win.zoom-out", NULL);
        reset_wheel(page);
    }
    return TRUE;
}

/* Texture-backed children need the page transform as well as GTK's scale.
 * Detached slides carry a numeric hint, never a pointer back to the window. */
guint ioc_page_density(GtkWidget *widget)
{
    GtkWidget *top = widget;
    for (GtkWidget *p = widget; p; p = gtk_widget_get_parent(p)) {
        if (G_TYPE_CHECK_INSTANCE_TYPE(p, ioc_page_get_type()))
            return ((IocPage *)p)->percent * gtk_widget_get_scale_factor(p);
        top = p;
    }
    guint hint = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(top), "ioc-page-density"));
    return hint ? hint : 100u * gtk_widget_get_scale_factor(widget);
}

void ioc_page_stage(GtkWidget *page, GtkWidget *column)
{
    g_object_set_data(G_OBJECT(column), "ioc-page-density", GUINT_TO_POINTER(ioc_page_density(page)));
}

static void unwatch(GtkWidget *child, GtkWidget *page)
{
    g_signal_handlers_disconnect_by_data(page, child);
    g_signal_handlers_disconnect_by_data(child, page);
}

void ioc_page_watch(GtkWidget *child, GCallback changed)
{
    GtkWidget *page = gtk_widget_get_ancestor(child, ioc_page_get_type());
    if (page) {
        g_signal_connect_object(page, "zoom-changed", changed, child, G_CONNECT_SWAPPED);
        g_signal_connect_object(page, "notify::scale-factor", changed, child, G_CONNECT_SWAPPED);
        g_signal_connect_object(child, "unmap", G_CALLBACK(unwatch), page, 0);
    }
}

void ioc_page_set_zoom(GtkWidget *page, guint percent)
{
    g_return_if_fail(percent > 0);
    if (((IocPage *)page)->percent != percent) {
        ((IocPage *)page)->percent = percent;
        gtk_widget_queue_resize(page);
        g_signal_emit(page, zoom_changed, 0);
    }
}

GtkWidget *ioc_page_new(GtkWidget *clamp, gboolean margin_zoom)
{
    GtkWidget *page = g_object_new(ioc_page_get_type(), NULL);
    gtk_widget_set_parent(clamp, page);
    if (!margin_zoom)
        return page;
    /* Only the empty margins target the clamp itself. Leave the column,
     * including gaps, plots and live controls, to its own wheel handlers. */
    GtkEventController *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_TARGET);
    g_signal_connect_object(wheel, "scroll", G_CALLBACK(margin_scroll), page, 0);
    g_signal_connect_object(wheel, "scroll-end", G_CALLBACK(reset_wheel), page, G_CONNECT_SWAPPED);
    gtk_widget_add_controller(clamp, wheel);
    return page;
}
