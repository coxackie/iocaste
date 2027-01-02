#include "viewer.h"
#include "window.h"

#include <string.h>

GdkTexture *ioc_plot_capture(GtkWidget *area, GError **error)
{
    GtkNative *native = gtk_widget_get_native(area);
    GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
    int scale = gtk_widget_get_scale_factor(area);
    gint64 width = (gint64)gtk_widget_get_width(area) * scale;
    gint64 height = (gint64)gtk_widget_get_height(area) * scale;
    if (width > IOC_PLOT_MAX_SIDE || height > IOC_PLOT_MAX_SIDE || width * height > IOC_PLOT_MAX_PIXELS) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Reduce the plot size before exporting.");
        return NULL;
    }
    if (renderer && gtk_widget_get_mapped(area) && width > 0 && height > 0) {
        /* The GL framebuffer alone misses Pango labels. The completed GTK
         * frame uses plot-local coordinates and excludes the controls. */
        g_autoptr(GdkPaintable) paintable = gtk_widget_paintable_new(area);
        GtkSnapshot *snapshot = gtk_snapshot_new();
        gdk_paintable_snapshot(paintable, snapshot, width, height);
        g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(snapshot);
        if (node && !gtk_gl_area_get_error(GTK_GL_AREA(area))) {
            graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, width, height);
            g_autoptr(GdkTexture) texture = gsk_renderer_render_texture(renderer, node, &bounds);
            if (texture) {
                /* Finish GPU readback here. Neither the chooser nor the PNG
                 * worker should depend on a still-live GL context. */
                g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(texture);
                gsize stride;
                gdk_texture_downloader_set_format(download, GDK_MEMORY_R8G8B8A8);
                g_autoptr(GBytes) rgba = gdk_texture_downloader_download_bytes(download, &stride);
                return gdk_memory_texture_new(width, height, GDK_MEMORY_R8G8B8A8, rgba, stride);
            }
        }
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The plot is not ready to capture.");
    return NULL;
}

gboolean ioc_plot_write_png(GdkTexture *image, GFile *file, GError **error)
{
    g_autofree char *path = g_file_get_path(file);
    const char *suffix = path ? strrchr(path, '.') : NULL;
    if (!suffix || g_ascii_strcasecmp(suffix, ".png") != 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Choose a local file ending in .png.");
        return FALSE;
    }
    g_autoptr(GBytes) png = gdk_texture_save_to_png_bytes(image);
    if (!png || !g_bytes_get_size(png)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not encode the plot as PNG.");
        return FALSE;
    }
    return g_file_set_contents_full(path, g_bytes_get_data(png, NULL), g_bytes_get_size(png),
                                    G_FILE_SET_CONTENTS_CONSISTENT, 0666, error);
}

typedef struct {
    GWeakRef window;
    GdkTexture *image;
    GFile *file;
} Export;

static void export_free(gpointer data)
{
    Export *job = data;
    g_weak_ref_clear(&job->window);
    g_clear_object(&job->file);
    g_object_unref(job->image);
    g_free(job);
}

static void write_png(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    Export *job = data;
    GError *error = NULL;
    if (ioc_plot_write_png(job->image, job->file, &error))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error);
}

static void written(GObject *app, GAsyncResult *result, gpointer data)
{
    Export *job = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(IocWindow) window = g_weak_ref_get(&job->window);
    if (!g_task_propagate_boolean(G_TASK(result), &error)) {
        if (window && gtk_widget_get_visible(GTK_WIDGET(window)))
            ioc_window_error(window, "Cannot Export Plot", error->message);
        else
            g_printerr("Cannot export plot: %s\n", error->message);
    }
    g_application_release(G_APPLICATION(app));
}

static void chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    Export *job = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(IocWindow) window = g_weak_ref_get(&job->window);
    job->file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    GtkApplication *app = window ? gtk_window_get_application(GTK_WINDOW(window)) : NULL;
    if (!app || !job->file) {
        if (app && error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            ioc_window_error(window, "Cannot Export Plot", error->message);
        export_free(job);
        return;
    }
    /* A confirmed write may outlive the last notebook window. */
    g_application_hold(G_APPLICATION(app));
    g_autoptr(GTask) task = g_task_new(app, NULL, written, job);
    g_task_set_task_data(task, job, export_free);
    g_task_run_in_thread(task, write_png);
}

void ioc_plot_export(GtkWidget *area)
{
    IocWindow *window = IOC_WINDOW(gtk_widget_get_root(area));
    if (!window)
        return;
    g_autoptr(GError) error = NULL;
    GdkTexture *image = ioc_plot_capture(area, &error);
    if (!image) {
        ioc_window_error(window, "Cannot Export Plot", error->message);
        return;
    }
    Export *job = g_new0(Export, 1);
    job->image = image;
    g_weak_ref_init(&job->window, window);
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Export Plot as PNG");
    gtk_file_dialog_set_initial_name(dialog, "Plot.png");
    g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "PNG images");
    gtk_file_filter_add_suffix(filter, "png");
    g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_save(dialog, GTK_WINDOW(window), NULL, chosen, job);
}
