/* Standalone M2.5-B probe: one sandboxed decode, no playback or GTK. */
#include <glib/gstdio.h>
#include <glycin.h>

#define MAX_ENCODED (16 * 1024 * 1024)
#define MAX_SIDE 8192u
#define MAX_DECODED (64 * 1024 * 1024)
#define MAX_FRAMES 100u
#define TIMEOUT_MS 10000

typedef struct {
    GMainLoop *loop;
    GCancellable *cancel;
    GlyFrameRequest *request;
    guint frames;
    guint64 decoded;
    const char *end;
} Probe;

static GBytes *read_input(const char *path)
{
    GStatBuf st;
    if (g_stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > MAX_ENCODED) {
        g_printerr("Expected a nonempty regular file of at most 16 MiB\n");
        return NULL;
    }

    /* Bound the read even if the file grows after stat. */
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFileInputStream) input = g_file_read(file, NULL, NULL);
    g_autofree guint8 *data = g_malloc(st.st_size + 1);
    gsize len;
    if (!input || !g_input_stream_read_all(G_INPUT_STREAM(input), data, st.st_size + 1, &len, NULL, NULL) ||
        len != (gsize)st.st_size) {
        g_printerr("Could not read input or its size changed\n");
        return NULL;
    }
    return g_bytes_new_take(g_steal_pointer(&data), len);
}

static gboolean valid_size(guint width, guint height)
{
    return width && height && width <= MAX_SIDE && height <= MAX_SIDE && width * height <= MAX_DECODED / 4;
}

static void decode_error(const char *stage, const GError *error)
{
    /* Decoder messages may quote the input. */
    if (error)
        g_printerr("%s failed (%s, code %d)\n", stage, g_quark_to_string(error->domain), error->code);
    else
        g_printerr("%s failed\n", stage);
}

static gboolean emit_frame(Probe *probe, GlyFrame *frame)
{
    /* Only a returned frame counts: request 101 may instead report EOF. */
    if (probe->frames == MAX_FRAMES) {
        g_printerr("Animation exceeds 100 frames\n");
        return FALSE;
    }
    guint width = gly_frame_get_width(frame), height = gly_frame_get_height(frame);
    guint stride = gly_frame_get_stride(frame);
    guint64 bytes = (guint64)stride * height;
    if (!valid_size(width, height) || gly_frame_get_memory_format(frame) != GLY_MEMORY_R8G8B8A8 ||
        stride < width * 4) {
        g_printerr("Invalid frame dimensions, format or stride\n");
        return FALSE;
    }
    if (bytes > MAX_DECODED - probe->decoded) {
        g_printerr("Decoded frames exceed 64 MiB\n");
        return FALSE;
    }
    GBytes *buffer = gly_frame_get_buf_bytes(frame);
    if (!buffer || g_bytes_get_size(buffer) < bytes) {
        g_printerr("Short frame buffer\n");
        return FALSE;
    }
    const guint8 *pixels = g_bytes_get_data(buffer, NULL);
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    for (guint y = 0; y < height; y++)
        g_checksum_update(checksum, pixels + (gsize)y * stride, width * 4);

    gint64 delay = gly_frame_get_delay(frame);
    g_print("{\"delay_us\":%" G_GINT64_FORMAT ",\"sha256\":\"%s\"}\n", delay, g_checksum_get_string(checksum));
    probe->decoded += bytes;
    probe->frames++;
    if (probe->frames == 1 && !delay)
        probe->end = "still";
    return TRUE;
}

static void frame_ready(GObject *object, GAsyncResult *result, gpointer data)
{
    Probe *probe = data;
    GlyImage *image = GLY_IMAGE(object);
    g_autoptr(GError) error = NULL;
    g_autoptr(GlyFrame) frame = gly_image_get_specific_frame_finish(image, result, &error);
    if (!frame) {
        if (probe->frames && g_error_matches(error, GLY_LOADER_ERROR, GLY_LOADER_ERROR_NO_MORE_FRAMES))
            probe->end = "eof";
        else
            decode_error("Frame request", error);
    } else if (emit_frame(probe, frame) && !probe->end) {
        gly_image_get_specific_frame_async(image, probe->request, probe->cancel, frame_ready, probe);
        return;
    }
    g_main_loop_quit(probe->loop);
}

static void image_ready(GObject *object, GAsyncResult *result, gpointer data)
{
    Probe *probe = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GlyImage) image = gly_loader_load_finish(GLY_LOADER(object), result, &error);
    if (!image) {
        decode_error("Image load", error);
        g_main_loop_quit(probe->loop);
        return;
    }
    guint width = gly_image_get_width(image), height = gly_image_get_height(image);
    const char *mime = gly_image_get_mime_type(image);
    if (!valid_size(width, height) || !mime || !*mime) {
        g_printerr("Invalid image dimensions or missing MIME type\n");
        g_main_loop_quit(probe->loop);
        return;
    }
    g_print("{\"mime\":\"%s\",\"width\":%u,\"height\":%u}\n", mime, width, height);
    gly_image_get_specific_frame_async(image, probe->request, probe->cancel, frame_ready, probe);
}

static void timed_out(gpointer data)
{
    Probe *probe = data;
    g_cancellable_cancel(probe->cancel);
    g_main_loop_quit(probe->loop);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: animation-probe FILE\n");
        return 2;
    }
    g_log_writer_default_set_use_stderr(TRUE);
    g_autoptr(GBytes) bytes = read_input(argv[1]);
    if (!bytes)
        return 1;
    g_autoptr(GlyLoader) loader = gly_loader_new_for_bytes(bytes);
    gly_loader_set_sandbox_selector(loader, GLY_SANDBOX_SELECTOR_BWRAP);
    gly_loader_set_accepted_memory_formats(loader, GLY_MEMORY_SELECTION_R8G8B8A8);
    g_autoptr(GlyFrameRequest) request = gly_frame_request_new();
    gly_frame_request_set_loop_animation(request, FALSE);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    Probe probe = { .loop = loop, .cancel = cancel, .request = request };
    gint64 deadline = g_get_monotonic_time() + TIMEOUT_MS * 1000;
    guint timeout = g_timeout_add_once(TIMEOUT_MS, timed_out, &probe);
    gly_loader_load_async(loader, cancel, image_ready, &probe);
    g_main_loop_run(loop);
    if (!g_cancellable_is_cancelled(cancel))
        g_source_remove(timeout);
    if (g_cancellable_is_cancelled(cancel) || g_get_monotonic_time() >= deadline) {
        g_printerr("Decode timed out after 10 seconds\n");
        return 1;
    }
    if (!probe.end)
        return 1;
    g_print("{\"end\":\"%s\"}\n", probe.end);
    return 0;
}
