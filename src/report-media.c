#include "report-media.h"
#include "tex.h"

#include <glycin.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENCODED (16 * 1024 * 1024)
#define MAX_PIXELS (8 * 1024 * 1024)
#define MAX_SIDE 8192u

void ioc_report_media_init(IocReportMedia *media, GCancellable *cancel)
{
    *media = (IocReportMedia){ .cancel = cancel, .pixels_left = 64 * 1024 * 1024,
                               .deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND };
}

static gboolean admit(const IocReportMedia *media, guint attempts)
{
    return attempts < 128 && media->pixels_left && !g_cancellable_is_cancelled(media->cancel) &&
           g_get_monotonic_time() < media->deadline;
}

/* Accept nbformat's two multiline spellings, but never a partial value. */
GString *ioc_report_payload(yyjson_val *value, gsize limit)
{
    if (yyjson_is_str(value)) {
        gsize len = yyjson_get_len(value);
        return len && len <= limit ? g_string_new_len(yyjson_get_str(value), len) : NULL;
    }
    if (!yyjson_is_arr(value) || yyjson_arr_size(value) > 65536)
        return NULL;
    g_autoptr(GString) text = g_string_new(NULL);
    size_t i, n;
    yyjson_val *part;
    yyjson_arr_foreach(value, i, n, part) {
        if (!yyjson_is_str(part) || yyjson_get_len(part) > limit - text->len)
            return NULL;
        g_string_append_len(text, yyjson_get_str(part), yyjson_get_len(part));
    }
    return text->len ? g_steal_pointer(&text) : NULL;
}

yyjson_val *ioc_report_attachment(yyjson_val *attachments, const char *src, gsize len)
{
    static const char prefix[] = "attachment:";
    if (!attachments || !src || len < sizeof prefix || len > 4096 ||
        memcmp(src, prefix, sizeof prefix - 1) || memchr(src, 0, len))
        return NULL;
    g_autofree char *name = g_strndup(src + sizeof prefix - 1, len - (sizeof prefix - 1));
    yyjson_val *bundle = yyjson_obj_get(attachments, name);
    if (bundle)
        return bundle;
    g_autofree char *decoded = g_uri_unescape_string(name, NULL);
    return decoded ? yyjson_obj_get(attachments, decoded) : NULL;
}

gboolean ioc_report_math(IocReportMedia *media, const GString *tex, gboolean display,
                         double width, IocFigure *figure)
{
    *figure = (IocFigure){0};
    if (!tex || tex->len > IOC_TEX_LIMIT || !isfinite(width) || width < 0 || !admit(media, media->formulas))
        return FALSE;
    media->formulas++;
    IocTexSize size;
    guint scale = IOC_TEX_SCALE;
    g_autoptr(GBytes) pixels = width > 0
        ? ioc_tex_render_print(tex, display, media->pixels_left, &size, &scale, media->cancel)
        : ioc_tex_render(tex, display, display ? 20 : 17, &size, media->cancel);
    if (!pixels || g_bytes_get_size(pixels) / 4 > media->pixels_left)
        return FALSE;
    media->pixels_left -= g_bytes_get_size(pixels) / 4;
    guint w = size.width * scale, h = size.height * scale;
    figure->texture = gdk_memory_texture_new(w, h, GDK_MEMORY_DEFAULT, pixels, w * 4);
    figure->width = width > 0 ? MIN(width, size.width * 12.0 / IOC_TEX_PRINT_EM) : size.width;
    double unit = figure->width / size.width;
    figure->height = size.height * unit;
    figure->baseline = size.baseline * unit;
    return TRUE;
}

static GBytes *image_bytes(yyjson_val *value, const char *mime)
{
    g_autoptr(GString) text = ioc_report_payload(value, MAX_ENCODED);
    if (!text || memchr(text->str, 0, text->len))
        return NULL;
    /* Unlike raster alternatives, nbformat stores SVG as XML text. */
    if (g_str_equal(mime, "image/svg+xml")) {
        const char *s = text->str;
        if (g_str_has_prefix(s, "\xef\xbb\xbf"))
            s += 3;
        if (s[strspn(s, " \t\r\n")] != '<')
            return NULL;
        return g_string_free_to_bytes(g_steal_pointer(&text));
    }
    gsize n = 0;
    for (gsize j = 0; j < text->len; j++)
        if (!g_ascii_isspace(text->str[j]))
            text->str[n++] = text->str[j];
    if (!n || n % 4)
        return NULL;
    text->str[n] = 0;
    gsize len;
    g_autofree guchar *raw = g_base64_decode(text->str, &len);
    if (len < 8)
        return NULL;
    /* GLib ignores non-alphabet characters. Require canonical padding
     * and a matching raster signature before even invoking the loader. */
    gboolean png = g_str_equal(mime, "image/png") && !memcmp(raw, "\x89PNG\r\n\x1a\n", 8);
    gboolean gif = g_str_equal(mime, "image/gif") && (!memcmp(raw, "GIF87a", 6) || !memcmp(raw, "GIF89a", 6));
    gboolean jpeg = g_str_equal(mime, "image/jpeg") && !memcmp(raw, "\xff\xd8\xff", 3);
    if (!png && !gif && !jpeg)
        return NULL;
    g_autofree char *canonical = g_base64_encode(raw, len);
    if (!g_str_equal(canonical, text->str))
        return NULL;
    return g_bytes_new_take(g_steal_pointer(&raw), len);
}

static gboolean timed_out(gpointer data)
{
    g_cancellable_cancel(data);
    return G_SOURCE_REMOVE;
}

static void cancelled(GCancellable *source, gpointer data)
{
    (void)source;
    g_cancellable_cancel(data);
}

static void ready(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    GAsyncResult **slot = data;
    *slot = g_object_ref(result);
}

static gboolean valid_size(guint w, guint h)
{
    return w && h && w <= MAX_SIDE && h <= MAX_SIDE && w * h <= MAX_PIXELS;
}

/* Glycin's synchronous calls have no cancellable. Drive only this worker's
 * two requests, never the GTK context. A timeout still drains the callback. */
static gboolean decode(IocReportMedia *media, GBytes *bytes, const char *mime, double width,
                       GCancellable *cancel, IocFigure *figure)
{
    g_autoptr(GMainContext) context = g_main_context_new();
    g_autoptr(GMainContextPusher) push = g_main_context_pusher_new(context);
    g_autoptr(GSource) timeout = g_timeout_source_new(5000);
    g_source_set_callback(timeout, timed_out, g_object_ref(cancel), g_object_unref);
    g_source_attach(timeout, context);
    g_autoptr(GlyLoader) loader = gly_loader_new_for_bytes(bytes);
    gly_loader_set_sandbox_selector(loader, GLY_SANDBOX_SELECTOR_BWRAP);
    gly_loader_set_accepted_memory_formats(loader, GLY_MEMORY_SELECTION_R8G8B8A8);
    g_autoptr(GAsyncResult) loaded = NULL;
    gly_loader_load_async(loader, cancel, ready, &loaded);
    while (!loaded)
        g_main_context_iteration(context, TRUE);
    g_autoptr(GlyImage) image = gly_loader_load_finish(loader, loaded, NULL);
    if (!image || g_cancellable_is_cancelled(cancel))
        return FALSE;
    const char *detected = gly_image_get_mime_type(image);
    if (g_strcmp0(mime, detected) && !(g_str_equal(mime, "image/png") && !g_strcmp0(detected, "image/apng")))
        return FALSE;
    guint w = gly_image_get_width(image), h = gly_image_get_height(image);
    if (!valid_size(w, h))
        return FALSE;

    g_autoptr(GlyFrameRequest) request = gly_frame_request_new();
    gly_frame_request_set_loop_animation(request, FALSE);
    guint rw = w, rh = h;
    double logical = width > 0 ? MIN(width, w * 72.0 / 96) : w;
    gboolean scaled = width > 0 && g_str_equal(mime, "image/svg+xml");
    if (scaled) {
        /* Glycin fits inside both bounds. Round the short edge outward so
         * it cannot shrink the long edge; allow one extra row for rounding. */
        guint edge = MAX(w, h), other = MIN(w, h);
        double limit = MIN((double)MAX_SIDE / edge, sqrt((double)(MAX_PIXELS - MAX_SIDE) / (w * h)));
        logical = MIN(width, w * limit * 72.0 / 300);
        /* Even a hairline must have at least one pixel on its short edge. */
        guint minimum = (edge + other - 1) / other;
        guint target = MAX(minimum, floor(logical * 300 * edge / (72 * w)));
        rw = (target * w + edge - 1) / edge;
        rh = (target * h + edge - 1) / edge;
        gly_frame_request_set_scale(request, rw, rh);
    }
    /* Reserve before asking for pixels, even if decoding subsequently fails. */
    gsize available = media->pixels_left;
    if (!valid_size(rw, rh) || rw * rh > available)
        return FALSE;
    media->pixels_left -= rw * rh;
    g_autoptr(GAsyncResult) decoded = NULL;
    gly_image_get_specific_frame_async(image, request, cancel, ready, &decoded);
    while (!decoded)
        g_main_context_iteration(context, TRUE);
    g_autoptr(GlyFrame) frame = gly_image_get_specific_frame_finish(image, decoded, NULL);
    if (!frame || g_cancellable_is_cancelled(cancel) || gly_frame_get_memory_format(frame) != GLY_MEMORY_R8G8B8A8)
        return FALSE;
    guint fw = gly_frame_get_width(frame), fh = gly_frame_get_height(frame);
    int tolerance = scaled ? 1 : 0;
    if (!valid_size(fw, fh) || abs((int)fw - (int)rw) > tolerance || abs((int)fh - (int)rh) > tolerance)
        return FALSE;
    guint stride = gly_frame_get_stride(frame);
    guint64 length = (guint64)stride * fh;
    GBytes *pixels = gly_frame_get_buf_bytes(frame);
    if (!pixels || stride < fw * 4 || length > MAX_PIXELS * 4 || g_bytes_get_size(pixels) < length)
        return FALSE;
    gsize cost = (length + 3) / 4;
    media->pixels_left = available - MIN(available, cost);
    if (cost > available)
        return FALSE;
    figure->texture = gdk_memory_texture_new(fw, fh, GDK_MEMORY_R8G8B8A8, pixels, stride);
    figure->width = logical;
    figure->height = logical * h / w;
    figure->baseline = figure->height;
    figure->animation = gly_frame_get_delay(frame) > 0;
    return TRUE;
}

gboolean ioc_report_image(IocReportMedia *media, yyjson_val *data, double width, IocFigure *figure)
{
    static const char *const types[] = { "image/svg+xml", "image/png", "image/apng", "image/gif", "image/jpeg" };
    *figure = (IocFigure){0};
    if (!data || !isfinite(width) || width < 0)
        return FALSE;
    /* HTML tries SVG last; print prefers a scalable plot to its bitmap. */
    for (guint i = 0; i < G_N_ELEMENTS(types) && admit(media, media->images); i++) {
        const char *mime = types[(i + (width == 0)) % G_N_ELEMENTS(types)];
        yyjson_val *value = yyjson_obj_get(data, mime);
        if (!value)
            continue;
        media->images++;
        if (g_str_equal(mime, "image/apng"))
            mime = "image/png";
        g_autoptr(GBytes) bytes = image_bytes(value, mime);
        if (!bytes)
            continue;
        g_autoptr(GCancellable) cancel = g_cancellable_new();
        gulong id = media->cancel ? g_cancellable_connect(media->cancel, G_CALLBACK(cancelled), cancel, NULL) : 0;
        gboolean ok = !g_cancellable_is_cancelled(cancel) && decode(media, bytes, mime, width, cancel, figure);
        if (id)
            g_cancellable_disconnect(media->cancel, id);
        if (ok)
            return TRUE;
    }
    return FALSE;
}
