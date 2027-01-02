#include "nbjson.h"
#include "results.h"
#include "gui-wait.h"

#include <adwaita.h>
#include <string.h>

#define WAIT_UNTIL(condition) GUI_WAIT(condition, 10, #condition)

static void quit(gpointer loop)
{
    g_main_loop_quit(loop);
}

static void settle(guint ms)
{
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add_once(ms, quit, loop);
    g_main_loop_run(loop);
}

static char *png(int width, int height, guint8 red)
{
    guint32 *pixels = g_new(guint32, width * height);
    for (int i = 0; i < width * height; i++)
        pixels[i] = GUINT32_TO_BE(((guint32)red << 24) | (i % 37 ? 0x4280ff : 0xe43190));
    g_autoptr(GBytes) bytes = g_bytes_new_take(pixels, width * height * 4);
    g_autoptr(GdkTexture) texture = gdk_memory_texture_new(width, height, GDK_MEMORY_R8G8B8A8, bytes, width * 4);
    g_autoptr(GBytes) encoded = gdk_texture_save_to_png_bytes(texture);
    return g_base64_encode(g_bytes_get_data(encoded, NULL), g_bytes_get_size(encoded));
}

/* Nothing from the input document survives even the first decode. */
static GtkWidget *result(const char *image, guint revision, GtkWidget *old)
{
    g_autofree char *json = g_strdup_printf("[{\"output_type\":\"display_data\",\"data\":{\"image/png\":\"%s\","
        "\"text/plain\":\"plot\"},\"metadata\":{\"image/png\":{\"width\":480}}}]", image);
    g_autoptr(yyjson_doc) doc = yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW);
    g_autoptr(GPtrArray) blocks = ioc_output_saved_blocks(yyjson_doc_get_root(doc));
    IocBlock *block = g_ptr_array_index(blocks, 0);
    block->revision = revision;
    return ioc_result_render(block, old);
}

static GtkWindow *open_window(GtkBox **column, GtkAdjustment **adj)
{
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_decorated(window, FALSE);
    gtk_window_set_default_size(window, 640, 320);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *view = gtk_viewport_new(NULL, NULL);
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(view), GTK_SCROLL_NATURAL);
    *column = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 8));
    gtk_viewport_set_child(GTK_VIEWPORT(view), GTK_WIDGET(*column));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    gtk_window_set_child(window, scroll);
    return window;
}

static GdkPaintable *paintable(GtkWidget *slot)
{
    GtkWidget *picture = adw_clamp_get_child(ADW_CLAMP(slot));
    if (GTK_IS_OVERLAY(picture))
        picture = gtk_overlay_get_child(GTK_OVERLAY(picture));
    g_assert_true(GTK_IS_PICTURE(picture));
    return gtk_picture_get_paintable(GTK_PICTURE(picture));
}

static const char *caption(GtkWidget *slot)
{
    GtkWidget *overlay = adw_clamp_get_child(ADW_CLAMP(slot));
    g_assert_true(GTK_IS_OVERLAY(overlay));
    GtkWidget *label = gtk_widget_get_last_child(overlay);
    g_assert_true(GTK_IS_LABEL(label));
    g_assert_true(gtk_widget_get_mapped(label));
    g_assert_true(gtk_overlay_get_clip_overlay(GTK_OVERLAY(overlay), label));
    return gtk_label_get_text(GTK_LABEL(label));
}

static GBytes *pixels(GtkWidget *slot)
{
    GdkTexture *texture = GDK_TEXTURE(paintable(slot));
    g_assert_cmpint(gdk_texture_get_width(texture), ==, 1024);
    g_assert_cmpint(gdk_texture_get_height(texture), ==, 768);
    g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(texture);
    gsize stride;
    return gdk_texture_downloader_download_bytes(download, &stride);
}

static void low_pressure(void)
{
    GtkBox *column;
    GtkAdjustment *adj;
    GtkWindow *window = open_window(&column, &adj);
    g_autofree char *image = png(1024, 768, 90);
    GtkWidget *slot = result(image, 0, NULL);
    gtk_box_append(column, slot);
    GtkWidget *space = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(space, -1, 5000);
    gtk_box_append(column, space);
    gtk_window_present(window);
    WAIT_UNTIL(!ioc_result_pending(slot) && gtk_widget_get_height(slot) > 0);
    GdkPaintable *original = paintable(slot);
    g_assert_true(GDK_IS_TEXTURE(original));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
    settle(4200);
    g_assert_true(paintable(slot) == original);
    gtk_window_destroy(window);
}

static void released(gpointer data, GObject *object)
{
    (void)object;
    g_atomic_int_inc((gint *)data);
}

static void painted(GdkFrameClock *clock, gboolean *done)
{
    (void)clock;
    *done = TRUE;
}

static void scroll_restore(void)
{
    GtkBox *column;
    GtkAdjustment *adj;
    GtkWindow *window = open_window(&column, &adj);
    g_autofree char *first = png(1024, 768, 30);
    g_autofree char *other = png(1024, 768, 160);
    g_autofree char *small = png(128, 96, 230);
    GtkWidget *top = result(first, 0, NULL);
    gtk_box_append(column, top);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *folded = result(other, 0, NULL);
    gtk_box_append(GTK_BOX(row), folded);
    gtk_box_append(column, row);
    GtkWidget *live = result(first, 1, NULL), *plot = result(small, 0, NULL);
    gtk_box_append(column, live);
    gtk_box_append(column, plot);
    GtkWidget *plots[24];
    for (guint i = 0; i < G_N_ELEMENTS(plots); i++) {
        plots[i] = result(other, 0, NULL);
        gtk_box_append(column, plots[i]);
    }
    GtkWidget *bottom = plots[G_N_ELEMENTS(plots) - 1];
    gtk_window_present(window);
    WAIT_UNTIL(!ioc_result_pending(bottom) && gtk_widget_get_height(bottom) > 0);
    settle(1400);
    /* Observe finalization, not just detachment from the picture. Leave
     * a generous margin around the bottom of the viewport. */
    gint gone = 0;
    for (guint i = 0; i < G_N_ELEMENTS(plots); i++) {
        g_assert_true(GDK_IS_TEXTURE(paintable(plots[i])));
        if (i < 20)
            g_object_weak_ref(G_OBJECT(paintable(plots[i])), released, &gone);
    }
    g_autoptr(GBytes) before = pixels(top);
    g_autofree char *long_alt = g_strnfill(1024, 'x');
    gtk_picture_set_alternative_text(GTK_PICTURE(adw_clamp_get_child(ADW_CLAMP(top))), long_alt);
    gtk_picture_set_alternative_text(GTK_PICTURE(adw_clamp_get_child(ADW_CLAMP(folded))), " \t\n ");
    g_object_weak_ref(G_OBJECT(paintable(top)), released, &gone);
    double upper = gtk_adjustment_get_upper(adj), page = gtk_adjustment_get_page_size(adj);
    int height = gtk_widget_get_height(top);
    g_assert_cmpfloat(upper, >, 10 * page);
    gtk_adjustment_set_value(adj, upper);
    settle(100);
    gtk_adjustment_set_value(adj, 0);
    settle(100);
    gtk_adjustment_set_value(adj, upper);
    settle(2200);
    g_assert_true(gtk_widget_get_mapped(top));
    g_assert_cmpint(g_atomic_int_get(&gone), ==, 0);
    g_assert_true(GDK_IS_TEXTURE(paintable(top)));

    WAIT_UNTIL(!GDK_IS_TEXTURE(paintable(top)));
    settle(100);
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(paintable(top)), ==, 1024);
    g_assert_cmpint(gdk_paintable_get_intrinsic_height(paintable(top)), ==, 768);
    g_assert_false(GDK_IS_TEXTURE(paintable(folded)));
    g_assert_true(g_str_has_prefix(caption(top), "xxx"));
    g_assert_cmpuint(strlen(caption(top)), <=, 256);
    g_assert_cmpstr(caption(folded), ==, "[Image unavailable]");
    g_assert_true(GDK_IS_TEXTURE(paintable(live)));
    g_assert_true(GDK_IS_TEXTURE(paintable(plot)));
    g_assert_true(GDK_IS_TEXTURE(paintable(bottom)));
    g_assert_cmpint(gtk_widget_get_height(top), ==, height);
    g_assert_cmpfloat(gtk_adjustment_get_upper(adj), ==, upper);
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, upper - page);

    /* GL can retain the last frame's entire render tree until something
     * visible changes. Scroll within the still-resident bottom page and
     * verify the old textures actually die before reloading any of them. */
    gtk_adjustment_set_value(adj, upper - page - 40);
    WAIT_UNTIL(g_atomic_int_get(&gone) == 21);

    /* Approach without intersecting the top picture. Reveal its neighbour
     * without another scroll, as when expanding a folded section. */
    gtk_widget_set_visible(row, FALSE);
    gtk_adjustment_set_value(adj, height + page / 2);
    WAIT_UNTIL(GDK_IS_TEXTURE(paintable(top)));
    g_assert_true(GTK_IS_PICTURE(adw_clamp_get_child(ADW_CLAMP(top))));
    g_assert_cmpfloat(gtk_adjustment_get_value(adj), >, height);
    g_autoptr(GBytes) after = pixels(top);
    g_assert_true(g_bytes_equal(before, after));
    g_assert_false(GDK_IS_TEXTURE(paintable(folded)));
    gtk_widget_set_visible(row, TRUE);
    WAIT_UNTIL(GDK_IS_TEXTURE(paintable(folded)) && gtk_adjustment_get_upper(adj) == upper);
    g_assert_cmpint(gtk_widget_get_height(top), ==, height);

    /* The normal staged live swap must still retire the saved slot. */
    g_autoptr(GtkWidget) old = g_object_ref(top);
    g_assert_true(result(small, 2, top) == top);
    WAIT_UNTIL(!gtk_widget_get_parent(old));
    GtkWidget *replacement = gtk_widget_get_first_child(GTK_WIDGET(column));
    g_assert_cmpint(gdk_paintable_get_intrinsic_width(paintable(replacement)), ==, 128);

    /* Close just after the scroll frame submits more decodes. */
    gpointer middle = plots[10];
    g_assert_false(GDK_IS_TEXTURE(paintable(middle)));
    g_object_add_weak_pointer(G_OBJECT(middle), &middle);
    GdkFrameClock *clock = gtk_widget_get_frame_clock(GTK_WIDGET(window));
    gboolean done = FALSE;
    gulong id = g_signal_connect_after(clock, "after-paint", G_CALLBACK(painted), &done);
    gtk_adjustment_set_value(adj, upper / 2);
    WAIT_UNTIL(done);
    g_signal_handler_disconnect(clock, id);
    gtk_window_destroy(window);
    WAIT_UNTIL(!middle);
    settle(250);
}

static gboolean ready(GtkWidget **slots, guint count)
{
    for (guint i = 0; i < count; i++) {
        if (ioc_result_pending(slots[i]) || (gtk_widget_get_mapped(slots[i]) && !gtk_widget_get_height(slots[i])))
            return FALSE;
    }
    return TRUE;
}

static gboolean visible_texture(GtkWidget *slot)
{
    GtkWidget *view = gtk_widget_get_ancestor(slot, GTK_TYPE_VIEWPORT);
    graphene_rect_t bounds;
    return gtk_widget_compute_bounds(slot, view, &bounds) && bounds.origin.y < gtk_widget_get_height(view) &&
           bounds.origin.y + bounds.size.height > 0 && GDK_IS_TEXTURE(paintable(slot));
}

static void initial_pressure(void)
{
    g_autofree char *first = png(1024, 768, 30);
    g_autofree char *other = png(1024, 768, 160);
    for (guint pass = 0; pass < 2; pass++) {
        GtkBox *column;
        GtkAdjustment *adj;
        GtkWindow *window = open_window(&column, &adj);
        GtkWidget *plots[96];
        for (guint i = 0; i < G_N_ELEMENTS(plots); i++) {
            plots[i] = result(i && i + 1 < G_N_ELEMENTS(plots) ? other : first, 0, NULL);
            gtk_box_append(column, plots[i]);
        }
        /* First force all 288 MiB of decodes through before allocation. On
         * reopen let GTK lay out the pictures as the decodes arrive. */
        if (!pass)
            WAIT_UNTIL(ready(plots, G_N_ELEMENTS(plots)));
        gtk_window_present(window);
        GtkWidget *top = plots[0], *last = plots[G_N_ELEMENTS(plots) - 1];
        WAIT_UNTIL(ready(plots, G_N_ELEMENTS(plots)) && gtk_widget_get_height(last) > 0 && visible_texture(top));
        double upper = gtk_adjustment_get_upper(adj);
        int height = gtk_widget_get_height(top);
        guint resident = 0;
        GtkWidget *missing = NULL;
        for (guint i = 0; i < G_N_ELEMENTS(plots); i++) {
            GdkPaintable *p = paintable(plots[i]);
            g_assert_cmpint(gdk_paintable_get_intrinsic_width(p), ==, 1024);
            g_assert_cmpint(gdk_paintable_get_intrinsic_height(p), ==, 768);
            g_assert_cmpint(gtk_widget_get_height(plots[i]), ==, height);
            if (GDK_IS_TEXTURE(p))
                resident++;
            else if (plots[i] != last)
                missing = plots[i];
        }
        g_assert_cmpuint(resident, <=, 85);
        g_assert_nonnull(missing);
        g_assert_cmpstr(caption(missing), ==, "plot");
        if (!pass) {
            g_autoptr(GBytes) before = pixels(top);
            gtk_adjustment_set_value(adj, upper);
            WAIT_UNTIL(visible_texture(last));
            g_autoptr(GBytes) end = pixels(last);
            g_assert_true(g_bytes_equal(before, end));
            gtk_adjustment_set_value(adj, 0);
            WAIT_UNTIL(visible_texture(top));
            g_autoptr(GBytes) after = pixels(top);
            g_assert_true(g_bytes_equal(before, after));
        } else {
            /* Neither adjustment changes when an empty row moves to the
             * top. The previous top is still within the keep margin. */
            GdkPaintable *original = paintable(top);
            gtk_box_reorder_child_after(column, missing, NULL);
            WAIT_UNTIL(visible_texture(missing));
            g_assert_true(GTK_IS_PICTURE(adw_clamp_get_child(ADW_CLAMP(missing))));
            g_assert_cmpfloat(gtk_adjustment_get_value(adj), ==, 0);
            g_assert_true(paintable(top) == original);
        }
        g_assert_cmpfloat(gtk_adjustment_get_upper(adj), ==, upper);
        g_assert_cmpint(gtk_widget_get_height(last), ==, height);

        gpointer weak = missing;
        g_object_add_weak_pointer(G_OBJECT(missing), &weak);
        gtk_window_destroy(window);
        WAIT_UNTIL(!weak);
    }
}

int main(void)
{
    /* Broadway can warn about duplicate frame timings during long idle
     * periods. Keep the runner's fatal-criticals policy, not g_test_init's
     * fatal warnings. */
    /* Broadway's renderer can retain the previous window's textures when
     * the viewport also contains text, even a single plain label. */
    if (!g_strcmp0(g_getenv("GDK_BACKEND"), "broadway"))
        g_setenv("GSK_RENDERER", "cairo", TRUE);
    adw_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    low_pressure();
    g_print("ok /residency/low-pressure\n");
    scroll_restore();
    g_print("ok /residency/scroll-restore\n");
    initial_pressure();
    g_print("ok /residency/initial-pressure\n");
    return 0;
}
