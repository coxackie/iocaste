#include "image.h"
#include "window.h"
#include "animation.h"
#include "results.h"
#include "nbjson.h"
#include "tex.h"

#include <adwaita.h>
#include <glycin-gtk4.h>
#include <string.h>

#define MAX_ENCODED (16 * 1024 * 1024)

#define MAX_SIDE 8192u
#define MAX_PIXELS (16 * 1024 * 1024)
#define MAX_BUFFERED (128 * 1024 * 1024)
#define MAX_RETAINED (256 * 1024 * 1024)
#define MAX_ANIMATION_BYTES (64 * 1024 * 1024)
#define MAX_FRAMES 100u
#define MAX_DECODERS 2
#define MAX_PENDING 1024
#define TIMEOUT_MS 10000

#define TRIM_AFTER_MS 3500
#define TRIM_PRESSURE (64 * 1024 * 1024)
#define MIN_LARGE_PNG (2 * 1024 * 1024)
#define MAX_PNG_COST (1024 * 1024)
#define MAX_SAVED_PNGS 128
#define MAX_SAVED_BYTES (16 * 1024 * 1024)

/* M2: preference is independent of the order of keys in the MIME bundle. */
typedef enum { SVG, PNG, APNG, GIF, JPEG, TEX } Format;
static const char *const mime[] = {
    [SVG] = "image/svg+xml", [PNG] = "image/png", [APNG] = "image/apng",
    [GIF] = "image/gif", [JPEG] = "image/jpeg", [TEX] = "text/latex"
};

typedef struct {
    Format format;
    GString *encoded;
    guint width, height;
    guint apng_frames;
    guint inline_em, start;
    IocTexSize size;
} Source;

typedef struct {
    GWeakRef subtree;
    void (*ready)(GtkWidget *);
} Batch;

typedef struct {
    GBytes *bytes;
    gsize cost;
    guint width, height, scale;
    gboolean busy;
} Svg;

typedef struct {
    GtkWidget *slot;  /* Weak, GTK thread only. The queue or the current callback owns the job. */
    Batch *batch;
    char *fallback;
    char *plain;
    GArray *spans;
    gboolean notice, notify_parent;
    Source sources[G_N_ELEMENTS(mime)];
    guint current, count;
    gsize cost;
    GCancellable *cancel;
    gulong on_map;
    guint timeout;
    GArray *frames;
    guint frame_bytes;  /* Animation total, saved PNG charge or in-flight restore estimate. */
    enum { DECODE, SAVED_RESULT, RESTORE_PNG, REFRESH_SVG } kind;
    GBytes *png;
    Svg svg;
} Job;

static GQueue pending = G_QUEUE_INIT, active = G_QUEUE_INIT;
static gsize buffered;
/* A texture's last reference may be dropped off the GTK thread. */
static gint retained, non_evictable, waiting_for_pixels;

static void restore_nearby(void);

static guint hint(yyjson_val *size, const char *key)
{
    guint64 n;
    return unsigned_field(yyjson_obj_get(size, key), &n) && n && n <= MAX_SIDE ? n : MAX_SIDE;
}

static gboolean valid_size(guint width, guint height)
{
    return width && height && width <= MAX_SIDE && height <= MAX_SIDE && width * height <= MAX_PIXELS;
}

static guint32 read_be32(const guint8 *p)
{
    guint32 word;
    memcpy(&word, p, sizeof word);
    return GUINT32_FROM_BE(word);
}

/* Only inspect PNG control chunks here. The sandboxed loader decodes the
 * image. Chunk names inside arbitrary compressed bytes must not count. */
static gboolean check_png(Source *source, const guint8 *bytes, gsize len)
{
    if (len < 33 || read_be32(bytes + 8) != 13 || memcmp(bytes + 12, "IHDR", 4))
        return FALSE;
    guint depth = bytes[24], declared = 0, controls = 0;
    gboolean idat = FALSE, previous = FALSE, over = FALSE;
    for (gsize pos = 33; len - pos >= 12;) {
        guint32 size = read_be32(bytes + pos);
        if (size > len - pos - 12)
            return FALSE;
        const guint8 *tag = bytes + pos + 4, *data = tag + 4;
        pos += 12 + size;
        if (!memcmp(tag, "IHDR", 4)) {
            return FALSE;
        } else if (!memcmp(tag, "acTL", 4)) {
            if (idat || declared || size != 8 || depth == 16)
                return FALSE;
            declared = read_be32(data);
            if (!declared || declared > MAX_FRAMES)
                return FALSE;
        } else if (!memcmp(tag, "fcTL", 4)) {
            if (++controls > declared || size != 26 || data[24] > 2 || data[25] > 1)
                return FALSE;
            /* Glycin 2.2.6 can leave stale pixels when PREVIOUS disposal
             * and OVER blending occur even on different frames (M2.5b). */
            previous |= data[24] == 2;
            over |= data[25] == 1;
            if (previous && over)
                return FALSE;
        } else if (!memcmp(tag, "IDAT", 4)) {
            idat = TRUE;
        } else if (!memcmp(tag, "fdAT", 4)) {
            if (!idat || !controls || size < 4)
                return FALSE;
        } else if (!memcmp(tag, "IEND", 4)) {
            if (!idat || size || pos != len || controls != declared || (source->format == APNG && !declared))
                return FALSE;
            source->apng_frames = declared;
            return TRUE;
        }
    }
    return FALSE;
}

gboolean ioc_image_decode_payload(GString *text, const char *type)
{
    char *s = text->str;
    if (memchr(s, 0, text->len))
        return FALSE;
    if (g_str_equal(type, mime[SVG])) {
        if (g_str_has_prefix(s, "\xef\xbb\xbf"))
            s += 3;
        return s[strspn(s, " \t\r\n")] == '<';
    }

    /* GLib skips invalid characters. Check the alphabet, padding and unused
     * low bits of the final digit before decoding in the owned buffer. */
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    gsize len = 0;
    for (gsize i = 0; i < text->len; i++) {
        if (!g_ascii_isspace(s[i]))
            s[len++] = s[i];
    }
    s[len] = 0;
    gsize body = len;
    while (body && s[body - 1] == '=')
        body--;
    gsize pad = len - body;
    if (!body || len % 4 || pad > 2 || strspn(s, alphabet) != body)
        return FALSE;
    guint last = strchr(alphabet, s[body - 1]) - alphabet;
    if (last & ((1u << (2 * pad)) - 1))
        return FALSE;

    g_base64_decode_inplace(s, &len);
    g_string_truncate(text, len);
    if (g_str_equal(type, mime[PNG]) || g_str_equal(type, mime[APNG]))
        return len >= 8 && !memcmp(s, "\x89PNG\r\n\x1a\n", 8);
    if (g_str_equal(type, mime[GIF]))
        return len >= 6 && (!memcmp(s, "GIF87a", 6) || !memcmp(s, "GIF89a", 6));
    return g_str_equal(type, mime[JPEG]) && len >= 3 && !memcmp(s, "\xff\xd8\xff", 3);
}

static gboolean validate(Source *source, GString *text)
{
    if (!ioc_image_decode_payload(text, mime[source->format]))
        return FALSE;
    if (source->format == PNG || source->format == APNG)
        return check_png(source, (const guint8 *)text->str, text->len);
    return TRUE;
}

GBytes *ioc_image_bytes(yyjson_val *data, const char *type)
{
    for (guint i = PNG; i <= JPEG; i++) {
        if (g_strcmp0(type, mime[i]))
            continue;
        g_autoptr(GString) text = join_payload(yyjson_obj_get(data, type), MAX_ENCODED, MAX_ENCODED);
        Source source = { .format = i };
        if (!text || !validate(&source, text))
            return NULL;
        /* Reject header-only or obviously incomplete files. This is an
         * original-byte export, not a second in-process image decoder. */
        if (i == JPEG && (text->len < 12 || memcmp(text->str + text->len - 2, "\xff\xd9", 2)))
            return NULL;
        if (i == GIF && (text->len < 14 || text->str[text->len - 1] != ';'))
            return NULL;
        return g_string_free_to_bytes(g_steal_pointer(&text));
    }
    return NULL;
}

static void prepare(GTask *task, gpointer object, gpointer data, GCancellable *cancel)
{
    (void)object;
    Source *source = data;
    if (source->format == TEX) {
        GBytes *pixels = ioc_tex_render(source->encoded, !source->inline_em,
                                       source->inline_em ? source->inline_em : 20, &source->size, cancel);
        g_task_return_pointer(task, pixels, (GDestroyNotify)g_bytes_unref);
        return;
    }
    g_autoptr(GString) text = g_steal_pointer(&source->encoded);
    GBytes *bytes = NULL;
    if (!g_cancellable_is_cancelled(cancel) && validate(source, text))
        bytes = g_string_free_to_bytes(g_steal_pointer(&text));
    g_task_return_pointer(task, bytes, (GDestroyNotify)g_bytes_unref);
}

static void pixels_available(gpointer data)
{
    (void)data;
    restore_nearby();
}

static void release_pixels(gpointer data)
{
    g_atomic_int_add(&retained, -GPOINTER_TO_INT(data));
    /* The last renderer reference can outlive both layout and paint. Wake
     * the GTK thread only for a blocked restore, never capture a slot. */
    if (g_atomic_int_compare_and_exchange(&waiting_for_pixels, TRUE, FALSE))
        g_idle_add_once(pixels_available, NULL);
}

static gboolean fits_pixels(guint64 bytes)
{
    return bytes && bytes <= (guint64)(MAX_RETAINED - g_atomic_int_get(&retained));
}

static void release_fixed_pixels(gpointer data)
{
    g_atomic_int_add(&non_evictable, -GPOINTER_TO_INT(data));
    release_pixels(data);
}

static GdkTexture *retain(GdkTexture *texture, guint bytes, gboolean evictable)
{
    if (texture) {
        g_atomic_int_add(&retained, (gint)bytes);
        if (!evictable)
            g_atomic_int_add(&non_evictable, (gint)bytes);
        g_object_set_data_full(G_OBJECT(texture), "ioc-image-bytes", GINT_TO_POINTER((gint)bytes),
                               evictable ? release_pixels : release_fixed_pixels);
    }
    return texture;
}

static void show_fallback(AdwClamp *slot, const char *fallback, GArray *spans, const char *plain)
{
    adw_clamp_set_child(slot, ioc_result_text(*fallback ? fallback : "[Image unavailable]", spans, plain, NULL));
}

static void show_picture(AdwClamp *slot, GdkPaintable *image, guint width, const char *fallback, GArray *frames)
{
    GtkWidget *picture = gtk_picture_new_for_paintable(image);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_SCALE_DOWN);
    gtk_picture_set_alternative_text(GTK_PICTURE(picture), *fallback ? fallback : "Notebook image");
    if (frames && frames->len > 1) {
        ioc_animation_show(slot, picture, width, frames);
        return;
    }
    adw_clamp_set_maximum_size(slot, width);
    adw_clamp_set_tightening_threshold(slot, width);
    adw_clamp_set_child(slot, picture);
}

/* A saved slot owns its validated PNG, never the notebook or a texture.
 * The queue is just a bounded index of those slots, not work to decode. */
typedef struct {
    GtkWidget *slot;
    GBytes *png;
    gsize cost;
    guint pixels;
    enum { RESIDENT, EVICTED, RESTORING } state;
} Saved;

static GQueue saved = G_QUEUE_INIT;
static gsize saved_bytes;
static guint trim_source, evicted, restoring_pixels;

/* GtkViewport maps even very distant children. Keep a wider margin on
 * eviction than on prefetch so a boundary never causes decode churn. */
static double pages_away(GtkWidget *slot)
{
    GtkWidget *view = gtk_widget_get_ancestor(slot, GTK_TYPE_VIEWPORT);
    if (!view || !gtk_widget_get_mapped(view))
        return 0;
    if (!gtk_widget_get_mapped(slot))
        return G_MAXDOUBLE;
    graphene_rect_t bounds;
    int height = gtk_widget_get_height(view);
    if (!height || !gtk_widget_compute_bounds(slot, view, &bounds))
        return 0;
    return MAX(bounds.origin.y - height, -bounds.origin.y - bounds.size.height) / height;
}

static gboolean current(GtkWidget *slot)
{
    /* results.c can stage a live replacement behind the displayed slot. */
    return !g_object_get_data(G_OBJECT(slot), "revision") && !ioc_result_pending(slot);
}

static void evict(Saved *item)
{
    item->state = EVICTED;
    evicted++;
    AdwClamp *slot = ADW_CLAMP(item->slot);
    GtkWidget *child = adw_clamp_get_child(slot);
    if (GTK_IS_OVERLAY(child))
        return;  /* A restore lost the race for pixels. Keep its caption. */
    g_autoptr(GtkPicture) picture = g_object_ref(GTK_PICTURE(child));
    GdkPaintable *p = gtk_picture_get_paintable(picture);
    if (GDK_IS_TEXTURE(p)) {
        g_autoptr(GdkPaintable) empty = gdk_paintable_new_empty(gdk_paintable_get_intrinsic_width(p),
                                                               gdk_paintable_get_intrinsic_height(p));
        gtk_picture_set_paintable(picture, empty);
    }

    /* Nearby images can pin the budget indefinitely. Only the empty picture
     * measures the slot; keep even multiline alternatives inside its bounds. */
    const char *alt = gtk_picture_get_alternative_text(picture);
    g_autofree char *text = alt ? g_utf8_substring(alt, 0, g_utf8_strlen(alt, 256)) : NULL;
    const char *caption = text ? g_strdelimit(text, "\r\n\t", ' ') : "";
    while (*caption && !g_unichar_isgraph(g_utf8_get_char(caption)))
        caption = g_utf8_next_char(caption);
    if (!*caption || g_str_equal(caption, "Notebook image"))
        caption = "[Image unavailable]";
    GtkWidget *label = gtk_label_new(caption);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_can_target(label, FALSE);
    GtkWidget *overlay = gtk_overlay_new();
    adw_clamp_set_child(slot, overlay);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), child);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), label);
    gtk_overlay_set_clip_overlay(GTK_OVERLAY(overlay), label, TRUE);
}

/* Prefer the far end, not the next row in a scroll. Bound the trim by
 * bytes detached, but count only actual texture releases for admission. */
static gboolean make_room(guint bytes)
{
    if (bytes > (guint)(MAX_RETAINED - g_atomic_int_get(&non_evictable)))
        return FALSE;
    guint room = MAX_RETAINED - g_atomic_int_get(&retained);
    while (room < bytes) {
        Saved *victim = NULL;
        double farthest = 2;
        for (GList *l = saved.head; l; l = l->next) {
            Saved *item = l->data;
            if (item->state != RESIDENT || !current(item->slot))
                continue;
            double distance = pages_away(item->slot);
            if (distance > farthest) {
                farthest = distance;
                victim = item;
            }
        }
        if (!victim)
            break;
        room += victim->pixels;
        evict(victim);
    }
    return fits_pixels(bytes);
}

static void trim_images(gpointer data)
{
    (void)data;
    trim_source = 0;
    if (g_atomic_int_get(&retained) <= TRIM_PRESSURE)
        return;
    for (GList *l = saved.head; l; l = l->next) {
        Saved *item = l->data;
        if (item->state == RESIDENT && current(item->slot) && pages_away(item->slot) > 2)
            evict(item);
    }
}

static void delay_trim(void)
{
    g_clear_handle_id(&trim_source, g_source_remove);
    if (saved.length && g_atomic_int_get(&retained) > TRIM_PRESSURE)
        trim_source = g_timeout_add_once(TRIM_AFTER_MS, trim_images, NULL);
}

static void view_changed(GtkAdjustment *adj, GtkWidget *view)
{
    (void)adj;
    (void)view;
    delay_trim();
}

static void after_layout(GdkFrameClock *clock, GtkWidget *view)
{
    /* Reordering rows can bring a picture into view without scrolling.
     * Adding captions can request another layout before the same paint
     * releases the evicted textures. Don't evict again on each pass. */
    if (!evicted || !gtk_widget_get_mapped(view))
        return;
    gint64 *last = g_object_get_data(G_OBJECT(view), "ioc-png-watch");
    gint64 frame = gdk_frame_clock_get_frame_counter(clock);
    if (*last == frame)
        return;
    *last = frame;
    restore_nearby();
}

static void watch_view(GtkWidget *slot, Saved *item)
{
    (void)item;
    if (!gtk_widget_get_mapped(slot)) {
        delay_trim();
        return;
    }
    GtkWidget *view = gtk_widget_get_ancestor(slot, GTK_TYPE_VIEWPORT);
    if (!view)
        return;
    GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    if (!g_object_get_data(G_OBJECT(view), "ioc-png-watch")) {
        g_signal_connect_object(adj, "value-changed", G_CALLBACK(view_changed), view, 0);
        g_signal_connect_object(adj, "changed", G_CALLBACK(view_changed), view, 0);
        g_signal_connect_object(gtk_widget_get_frame_clock(view), "layout", G_CALLBACK(after_layout), view, G_CONNECT_AFTER);
        gint64 *last = g_new(gint64, 1);
        *last = -1;
        g_object_set_data_full(G_OBJECT(view), "ioc-png-watch", last, g_free);
    }
    delay_trim();
}

static void saved_free(gpointer data)
{
    Saved *item = data;
    g_queue_remove(&saved, item);
    if (!saved.length) {
        g_clear_handle_id(&trim_source, g_source_remove);
        g_atomic_int_set(&waiting_for_pixels, FALSE);
    }
    if (item->state == EVICTED)
        evicted--;
    saved_bytes -= item->cost;
    g_bytes_unref(item->png);
    g_free(item);
}

static void forget_png(Saved *item)
{
    g_signal_handlers_disconnect_by_data(item->slot, item);
    g_object_set_data(G_OBJECT(item->slot), "ioc-saved-png", NULL);
}

static void saved_parent(GtkWidget *slot, GParamSpec *spec, Saved *item)
{
    (void)spec;
    if (!gtk_widget_get_parent(slot))
        forget_png(item);
}

static gboolean cacheable_png(Job *job, guint64 bytes)
{
    /* A placeholder cannot help if even releasing every cached PNG would
     * leave too little room. Keep the normal MIME fallback in that case. */
    if (!job->png || bytes < MIN_LARGE_PNG || bytes > (guint64)(MAX_RETAINED - g_atomic_int_get(&non_evictable)))
        return FALSE;
    if (job->kind == RESTORE_PNG)
        return current(job->slot);
    /* Charge the full original allocation, not the shorter decoded length:
     * g_string_free_to_bytes can keep base64 padding and spare capacity. */
    return saved.length < MAX_SAVED_PNGS && job->cost <= MAX_PNG_COST && job->cost <= MAX_SAVED_BYTES - saved_bytes;
}

static void remember_png(Job *job, GdkPaintable *image)
{
    if (!job->png || !job->frame_bytes)
        return;
    GtkWidget *slot = job->slot;
    Saved *item = g_new0(Saved, 1);
    item->slot = slot;
    item->png = g_steal_pointer(&job->png);
    item->cost = job->cost;
    item->pixels = job->frame_bytes;
    if (!GDK_IS_TEXTURE(image))
        evict(item);
    saved_bytes += item->cost;
    g_queue_push_tail(&saved, item);
    g_object_set_data_full(G_OBJECT(slot), "ioc-saved-png", item, saved_free);
    g_signal_connect(slot, "notify::parent", G_CALLBACK(saved_parent), item);
    g_signal_connect(slot, "map", G_CALLBACK(watch_view), item);
    g_signal_connect(slot, "unmap", G_CALLBACK(watch_view), item);
    watch_view(slot, item);
}

static void restored(GtkWidget *slot, GdkPaintable *image)
{
    Saved *item = g_object_get_data(G_OBJECT(slot), "ioc-saved-png");
    if (!current(slot)) {
        forget_png(item);
        return;
    }
    if (GDK_IS_TEXTURE(image)) {
        GtkOverlay *overlay = GTK_OVERLAY(adw_clamp_get_child(ADW_CLAMP(slot)));
        g_autoptr(GtkWidget) picture = g_object_ref(gtk_overlay_get_child(overlay));
        item->state = RESIDENT;
        gtk_picture_set_paintable(GTK_PICTURE(picture), image);
        gtk_overlay_set_child(overlay, NULL);
        adw_clamp_set_child(ADW_CLAMP(slot), picture);
        delay_trim();
    } else if (image) {
        evict(item);
    } else {
        forget_png(item);
    }
}

/* Whole multiples of the intrinsic dimensions preserve the exact aspect
 * ratio across swaps. A smaller MIME hint needs fewer pixels. */
static guint svg_scale(GtkWidget *slot, const Svg *svg, guint width)
{
    guint density = MIN(4u * 400, ioc_page_density(slot));  /* 4× display at 400% slide zoom */
    guint scale = 1 + (width * density - 1) / (100 * svg->width);
    while (scale > 1 && !valid_size(svg->width * scale, svg->height * scale))
        scale--;
    return scale;
}

static void enqueue(Job *job, GtkWidget *slot, const char *fallback, gboolean defer);

static void refresh_svg(GtkWidget *slot)
{
    Svg *svg = g_object_get_data(G_OBJECT(slot), "ioc-svg");
    if (svg->busy || !gtk_widget_get_mapped(slot) || pending.length >= MAX_PENDING || svg->cost > MAX_BUFFERED - buffered)
        return;
    guint width = adw_clamp_get_maximum_size(ADW_CLAMP(slot));
    guint scale = svg_scale(slot, svg, width);
    if (scale == svg->scale)
        return;
    svg->busy = TRUE;
    Job *job = g_new0(Job, 1);
    job->kind = REFRESH_SVG;
    job->cost = svg->cost;
    job->svg.bytes = g_bytes_ref(svg->bytes);
    job->svg.scale = scale;
    job->sources[job->count++] = (Source){ .format = SVG, .width = width, .height = MAX_SIDE };
    enqueue(job, slot, NULL, FALSE);
}

static void svg_mapped(GtkWidget *slot)
{
    ioc_page_watch(slot, G_CALLBACK(refresh_svg));
    refresh_svg(slot);
}

static void svg_free(gpointer data)
{
    Svg *svg = data;
    saved_bytes -= svg->cost;
    g_bytes_unref(svg->bytes);
    g_free(svg);
}

static void remember_svg(Job *job)
{
    if (job->svg.cost > MAX_SAVED_BYTES - saved_bytes)
        return;
    Svg *svg = g_memdup2(&job->svg, sizeof *svg);
    job->svg.bytes = NULL;
    saved_bytes += svg->cost;
    g_object_set_data_full(G_OBJECT(job->slot), "ioc-svg", svg, svg_free);
    g_signal_connect(job->slot, "map", G_CALLBACK(svg_mapped), NULL);
    if (gtk_widget_get_mapped(job->slot))
        svg_mapped(job->slot);
}

static void refreshed_svg(Job *job, GdkPaintable *image)
{
    GtkWidget *slot = job->slot;
    Svg *svg = g_object_get_data(G_OBJECT(slot), "ioc-svg");
    guint width = adw_clamp_get_maximum_size(ADW_CLAMP(slot));
    /* Keep the old picture through errors and coalesce zoom changes during
     * decoding into one request for the latest density. */
    if (job->svg.scale != svg_scale(slot, svg, width)) {
        refresh_svg(slot);
    } else if (image) {
        svg->scale = job->svg.scale;
        GtkWidget *picture = adw_clamp_get_child(ADW_CLAMP(slot));
        gtk_picture_set_paintable(GTK_PICTURE(picture), image);
    }
}

static void batch_done(gpointer data)
{
    Batch *batch = data;
    g_autoptr(GtkWidget) root = g_weak_ref_get(&batch->subtree);
    g_weak_ref_clear(&batch->subtree);
    if (root)
        batch->ready(root);
}

void ioc_image_when_ready(GtkWidget *subtree, void (*ready)(GtkWidget *))
{
    Batch *batch = g_rc_box_new(Batch);
    g_weak_ref_init(&batch->subtree, subtree);
    batch->ready = ready;
    /* A paragraph can have several jobs on one overlay. Count the jobs,
     * including MIME retries, not slots or unrelated work in other windows. */
    GList *lists[] = { active.head, pending.head };
    for (guint i = 0; i < G_N_ELEMENTS(lists); i++) {
        for (GList *l = lists[i]; l; l = l->next) {
            Job *job = l->data;
            if (job->slot && gtk_widget_is_ancestor(job->slot, subtree)) {
                g_assert(!job->batch);
                job->batch = g_rc_box_acquire(batch);
            }
        }
    }
    g_rc_box_release_full(batch, batch_done);
}

static void job_free(Job *job)
{
    buffered -= job->cost;
    for (guint i = 0; i < job->count; i++) {
        if (job->sources[i].encoded)
            g_string_free(job->sources[i].encoded, TRUE);
    }
    g_clear_pointer(&job->frames, g_array_unref);
    g_clear_pointer(&job->png, g_bytes_unref);
    g_clear_pointer(&job->svg.bytes, g_bytes_unref);
    g_free(job->fallback);
    g_free(job->plain);
    g_clear_pointer(&job->spans, g_array_unref);
    if (job->batch)
        g_rc_box_release_full(job->batch, batch_done);
    g_free(job);
}

static void slot_gone(gpointer data, GObject *object)
{
    (void)object;
    Job *job = data;
    job->slot = NULL;
    if (job->cancel) {
        g_cancellable_cancel(job->cancel);
    } else {
        g_queue_remove(&pending, job);
        job_free(job);
    }
}

static void detach(Job *job)
{
    if (job->kind == REFRESH_SVG) {
        Svg *svg = g_object_get_data(G_OBJECT(job->slot), "ioc-svg");
        svg->busy = FALSE;
    }
    if (job->on_map)
        g_object_set_data(G_OBJECT(job->slot), "ioc-deferred-image", NULL);
    g_object_weak_unref(G_OBJECT(job->slot), slot_gone, job);
    g_signal_handlers_disconnect_by_data(job->slot, job);
}

static void parent_changed(GtkWidget *slot, GParamSpec *spec, gpointer data)
{
    (void)spec;
    /* A removed output may still have other owners. Don't wait for disposal. */
    if (!gtk_widget_get_parent(slot)) {
        detach(data);
        slot_gone(data, G_OBJECT(slot));
    }
}

static void dispatch(void);

static void complete(Job *job, GdkPaintable *image)
{
    g_clear_handle_id(&job->timeout, g_source_remove);
    g_clear_object(&job->cancel);
    g_queue_remove(&active, job);
    if (job->kind == RESTORE_PNG)
        restoring_pixels -= job->frame_bytes;
    if (job->slot && !image && ++job->current < job->count) {
        g_clear_pointer(&job->frames, g_array_unref);
        g_clear_pointer(&job->png, g_bytes_unref);
        g_clear_pointer(&job->svg.bytes, g_bytes_unref);
        job->frame_bytes = 0;
        g_queue_push_tail(&pending, job);
    } else {
        if (job->slot) {
            g_autoptr(GtkWidget) slot = g_object_ref(job->slot);
            detach(job);
            if (job->kind == REFRESH_SVG) {
                refreshed_svg(job, image);
            } else if (job->kind == RESTORE_PNG) {
                restored(slot, image);
            } else if (!image) {
                if (ADW_IS_CLAMP(slot))
                    show_fallback(ADW_CLAMP(slot), job->fallback, job->spans, job->plain);
            } else {
                Source *source = &job->sources[job->current];
                if (source->format == TEX)
                    ioc_tex_show(slot, GDK_TEXTURE(image), source->encoded->str, g_steal_pointer(&job->plain),
                                 source->start, source->size);
                else {
                    show_picture(ADW_CLAMP(slot), image, source->width, job->notice ? "" : job->fallback, job->frames);
                    if (source->format == SVG)
                        remember_svg(job);
                    else
                        remember_png(job, image);
                }
            }
            if (job->kind != RESTORE_PNG && job->kind != REFRESH_SVG)
                ioc_result_ready(job->notify_parent ? gtk_widget_get_parent(slot) : slot);
        }
        job_free(job);
    }
    dispatch();
    restore_nearby();
}

static void frame_ready(GObject *object, GAsyncResult *result, gpointer data);

static void request_frame(Job *job, GlyImage *image, guint scale)
{
    g_autoptr(GlyFrameRequest) request = gly_frame_request_new();
    gly_frame_request_set_loop_animation(request, FALSE);
    if (scale > 1)
        gly_frame_request_set_scale(request, gly_image_get_width(image) * scale, gly_image_get_height(image) * scale);
    gly_image_get_specific_frame_async(image, request, job->cancel, frame_ready, job);
}

static void release_frame(gpointer data)
{
    IocFrame *frame = data;
    g_object_unref(frame->texture);
}

static gboolean cache_frame(Job *job, GlyImage *image, GlyFrame *frame, guint64 bytes)
{
    guint w = gly_image_get_width(image), h = gly_image_get_height(image);
    gint64 delay = gly_frame_get_delay(frame);
    if (job->frames->len >= MAX_FRAMES || bytes > MAX_ANIMATION_BYTES - job->frame_bytes ||
        gly_frame_get_width(frame) != w || gly_frame_get_height(frame) != h ||
        gly_frame_get_memory_format(frame) != GLY_MEMORY_R8G8B8A8 || gly_frame_get_stride(frame) < w * 4 ||
        delay < 0 || delay > (gint64)G_MAXUINT * 1000)
        return FALSE;
    GBytes *buf = gly_frame_get_buf_bytes(frame);
    if (!buf || g_bytes_get_size(buf) < bytes)
        return FALSE;
    IocFrame item = { retain(gly_gtk_frame_get_texture(frame), bytes, FALSE), MAX(20, (delay + 999) / 1000) };
    if (!item.texture)
        return FALSE;
    g_array_append_val(job->frames, item);
    job->frame_bytes += bytes;
    return TRUE;
}

static GdkPaintable *still_frame(Job *job, GlyFrame *frame, guint64 bytes)
{
    if (!frame || gly_frame_get_delay(frame) || !valid_size(gly_frame_get_width(frame), gly_frame_get_height(frame)))
        return NULL;
    gboolean saved_png = cacheable_png(job, bytes);
    if (saved_png) {
        if (job->kind == SAVED_RESULT)
            job->frame_bytes = bytes;
        /* No allocation yet, or GTK still holds the detached pixels. Keep
         * the validated source and geometry, not a permanent fallback. */
        if (!make_room(bytes))
            return gdk_paintable_new_empty(gly_frame_get_width(frame), gly_frame_get_height(frame));
    } else if (!fits_pixels(bytes)) {
        return NULL;
    }
    return GDK_PAINTABLE(retain(gly_gtk_frame_get_texture(frame), bytes, saved_png));
}

static void frame_ready(GObject *object, GAsyncResult *result, gpointer data)
{
    Job *job = data;
    GlyImage *image = GLY_IMAGE(object);
    g_autoptr(GError) error = NULL;
    g_autoptr(GlyFrame) frame = gly_image_get_specific_frame_finish(image, result, &error);
    if (g_cancellable_is_cancelled(job->cancel)) {
        complete(job, NULL);
        return;
    }
    guint64 bytes = frame ? (guint64)gly_frame_get_stride(frame) * gly_frame_get_height(frame) : 0;
    if (!job->frames) {
        g_autoptr(GdkPaintable) picture = still_frame(job, frame, bytes);
        complete(job, picture);
        return;
    }
    if (frame) {
        if (!fits_pixels(bytes) || !cache_frame(job, image, frame, bytes)) {
            complete(job, NULL);
            return;
        }
        /* A still GIF has zero delay. Otherwise request EOF even after
         * frame 100: never publish a truncated or partially decoded loop. */
        if (job->frames->len != 1 || gly_frame_get_delay(frame)) {
            request_frame(job, image, 1);
            return;
        }
    } else if (!g_error_matches(error, GLY_LOADER_ERROR, GLY_LOADER_ERROR_NO_MORE_FRAMES)) {
        complete(job, NULL);
        return;
    }
    guint declared = job->sources[job->current].apng_frames;
    gboolean valid = job->frames->len && (!declared || declared == job->frames->len);
    complete(job, valid ? GDK_PAINTABLE(g_array_index(job->frames, IocFrame, 0).texture) : NULL);
}

static void image_ready(GObject *object, GAsyncResult *result, gpointer data)
{
    Job *job = data;
    Source *source = &job->sources[job->current];
    g_autoptr(GlyImage) image = gly_loader_load_finish(GLY_LOADER(object), result, NULL);
    const char *detected = image ? gly_image_get_mime_type(image) : NULL;
    gboolean matched = !g_strcmp0(detected, mime[source->format]);
    if (source->format == PNG || source->format == APNG)
        matched = !g_strcmp0(detected, mime[PNG]) || !g_strcmp0(detected, mime[APNG]);
    if (!matched || g_cancellable_is_cancelled(job->cancel)) {
        complete(job, NULL);
        return;
    }
    guint w = gly_image_get_width(image), h = gly_image_get_height(image);
    /* Reject impossible caches before requesting any frames. Still account
     * for the actual stride of each texture as it arrives. */
    if (!valid_size(w, h) || (guint64)w * h * 4 * source->apng_frames > MAX_ANIMATION_BYTES) {
        complete(job, NULL);
        return;
    }
    source->width = MIN(source->width, (w * MIN(h, source->height) + h - 1) / h);
    guint scale = 1;
    if (source->format == SVG) {
        job->svg.width = w;
        job->svg.height = h;
        scale = svg_scale(job->slot, &job->svg, source->width);
        if (job->kind != REFRESH_SVG) {
            while (scale > 1 && !fits_pixels((guint64)w * h * scale * scale * 4))
                scale--;
        } else if (!fits_pixels((guint64)w * h * scale * scale * 4)) {
            complete(job, NULL);
            return;
        }
        job->svg.scale = scale;
    }
    request_frame(job, image, scale);
}

static void timed_out(gpointer data)
{
    Job *job = data;
    job->timeout = 0;
    g_cancellable_cancel(job->cancel);
}

static void load_image(Job *job, GBytes *bytes)
{
    Source *source = &job->sources[job->current];
    g_autoptr(GlyLoader) loader = gly_loader_new_for_bytes(bytes);
    gly_loader_set_sandbox_selector(loader, GLY_SANDBOX_SELECTOR_BWRAP);
    if (source->format == GIF || source->apng_frames) {
        gly_loader_set_accepted_memory_formats(loader, GLY_MEMORY_SELECTION_R8G8B8A8);
        job->frames = g_array_new(FALSE, FALSE, sizeof(IocFrame));
        g_array_set_clear_func(job->frames, release_frame);
    }
    job->timeout = g_timeout_add_once(TIMEOUT_MS, timed_out, job);
    gly_loader_load_async(loader, job->cancel, image_ready, job);
}

static void bytes_ready(GObject *object, GAsyncResult *result, gpointer data)
{
    if (object)
        g_application_release(G_APPLICATION(object));
    Job *job = data;
    g_autoptr(GBytes) bytes = g_task_propagate_pointer(G_TASK(result), NULL);
    if (!bytes) {
        complete(job, NULL);
        return;
    }
    Source *source = &job->sources[job->current];
    if (source->format == TEX) {
        guint width = source->size.width * IOC_TEX_SCALE;
        guint height = source->size.height * IOC_TEX_SCALE;
        gsize cost = g_bytes_get_size(bytes);
        /* The picture owns both the texture and the optional copy payload.
         * Never reject an otherwise renderable formula just for plain text. */
        gsize total = job->plain ? cost + strlen(job->plain) + 1 : cost;
        gboolean with_plain = fits_pixels(total);
        g_autoptr(GdkTexture) texture = NULL;
        if (fits_pixels(cost))
            texture = retain(gdk_memory_texture_new(width, height, GDK_MEMORY_DEFAULT, bytes, width * 4),
                             with_plain ? total : cost, FALSE);
        if (texture && !with_plain)
            g_clear_pointer(&job->plain, g_free);
        complete(job, GDK_PAINTABLE(texture));
        return;
    }
    if (source->format == SVG)
        job->svg.bytes = g_bytes_ref(bytes);
    if (job->kind == SAVED_RESULT && source->format == PNG && !source->apng_frames)
        job->png = g_bytes_ref(bytes);
    load_image(job, bytes);
}

static void dispatch(void)
{
    while (active.length < MAX_DECODERS && !g_queue_is_empty(&pending)) {
        g_queue_push_tail_link(&active, g_queue_pop_head_link(&pending));
        Job *job = g_queue_peek_tail(&active);
        job->cancel = g_cancellable_new();
        if (job->kind == RESTORE_PNG || job->kind == REFRESH_SVG) {
            load_image(job, job->png ? job->png : job->svg.bytes);
            continue;
        }
        /* Closing the last window must not interrupt a math sandbox launch.
         * Only dispatched jobs hold the application, never queued formulas. */
        GApplication *app = job->sources[job->current].format == TEX ? g_application_get_default() : NULL;
        if (app)
            g_application_hold(app);
        g_autoptr(GTask) task = g_task_new(app, job->cancel, bytes_ready, job);
        g_task_set_task_data(task, &job->sources[job->current], NULL);
        g_task_run_in_thread(task, prepare);
    }
}

static void start_alternative(GtkWidget *slot, Job *job)
{
    if (job->on_map) {
        g_object_set_data(G_OBJECT(slot), "ioc-deferred-image", NULL);
        g_clear_signal_handler(&job->on_map, slot);
    }
    g_queue_push_tail(&pending, job);
    dispatch();
}

gboolean ioc_image_start_alternative(GtkWidget *slot, gboolean notify_parent)
{
    Job *job = g_object_get_data(G_OBJECT(slot), "ioc-deferred-image");
    if (!job)
        return FALSE;
    job->notify_parent = notify_parent;
    start_alternative(slot, job);
    return TRUE;
}

static void enqueue(Job *job, GtkWidget *slot, const char *fallback, gboolean defer)
{
    job->slot = slot;
    job->fallback = g_strdup(fallback);
    buffered += job->cost;
    g_object_weak_ref(G_OBJECT(slot), slot_gone, job);
    g_signal_connect(slot, "notify::parent", G_CALLBACK(parent_changed), job);
    /* Reserve the encoded bytes now, but don't start an image sandbox for
     * a hidden alternative that might never be requested. */
    if (defer) {
        g_object_set_data(G_OBJECT(slot), "ioc-deferred-image", job);
        job->on_map = g_signal_connect(slot, "map", G_CALLBACK(start_alternative), job);
    } else {
        start_alternative(slot, job);
    }
}

/* Only fill free decoder slots. Recheck the current viewport on completion
 * instead of building a backlog for positions scrolled past. */
static void restore_nearby(void)
{
    if (!evicted || active.length == MAX_DECODERS || pending.length)
        return;
    for (GList *l = saved.head; l; l = l->next) {
        Saved *item = l->data;
        if (item->state != EVICTED || !gtk_widget_get_mapped(item->slot) || !gtk_widget_get_height(item->slot) ||
            !current(item->slot) || pages_away(item->slot) > 1 || item->cost > MAX_BUFFERED - buffered)
            continue;
        /* Don't launch two decodes for the same free space. Recheck after
         * arming the wakeup in case a renderer released pixels concurrently. */
        guint needed = restoring_pixels + item->pixels;
        if (!make_room(needed)) {
            g_atomic_int_set(&waiting_for_pixels, TRUE);
            if (!fits_pixels(needed))
                continue;
        }
        item->state = RESTORING;
        evicted--;
        Job *job = g_new0(Job, 1);
        job->cost = item->cost;
        job->kind = RESTORE_PNG;
        job->frame_bytes = item->pixels;
        restoring_pixels += item->pixels;
        job->png = g_bytes_ref(item->png);
        job->sources[job->count++] = (Source){ .format = PNG };
        enqueue(job, item->slot, NULL, FALSE);
        if (active.length == MAX_DECODERS)
            break;
    }
}

static GtkWidget *display_slot(void)
{
    GtkWidget *slot = adw_clamp_new();
    adw_clamp_set_unit(ADW_CLAMP(slot), ADW_LENGTH_UNIT_PX);
    return slot;
}

static void queue_formula(GtkWidget *slot, const char *tex, guint len, guint start, int inline_em)
{
    g_autoptr(GString) text = len <= IOC_TEX_LIMIT ? g_string_new_len(tex, len) : NULL;
    gsize cost = sizeof(Job) + sizeof(GString) + (inline_em ? 0 : len + 1);
    if (!text || pending.length >= MAX_PENDING || cost + text->allocated_len > MAX_BUFFERED - buffered) {
        if (!inline_em)
            show_fallback(ADW_CLAMP(slot), tex, NULL, NULL);
        return;
    }
    Job *job = g_new0(Job, 1);
    job->cost = cost + text->allocated_len;
    job->sources[job->count++] = (Source){ .format = TEX, .encoded = g_steal_pointer(&text),
                                           .inline_em = inline_em, .start = start };
    enqueue(job, slot, inline_em ? NULL : tex, FALSE);
}

GtkWidget *ioc_display_math(const char *tex)
{
    GtkWidget *slot = display_slot();
    queue_formula(slot, tex, strlen(tex), 0, 0);
    return slot;
}

void ioc_inline_math(GtkOverlay *overlay, guint start, guint len)
{
    GtkWidget *label = gtk_overlay_get_child(overlay);
    const char *text = gtk_label_get_text(GTK_LABEL(label));
    if (len < 3 || start + len > strlen(text) || text[start] != '$' || text[start + len - 1] != '$')
        return;
    g_autoptr(PangoLayout) sample = gtk_widget_create_pango_layout(label, "M");
    int height;
    pango_layout_get_pixel_size(sample, NULL, &height);
    queue_formula(GTK_WIDGET(overlay), text + start, len, start, CLAMP(height, 12, 64));
}

static GtkWidget *image_new(const IocBlock *block, const char *fallback, const char *plain,
                            gboolean notice, IocImageMode mode, const char *only)
{
    GArray *spans = block->spans;
    g_autofree Job *job = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(mime); i++) {
        if (i == TEX && mode == IOC_IMAGE_ATTACHMENT)
            break;
        if (only && (i < PNG || i > JPEG || !g_str_equal(only, mime[i])))
            continue;
        yyjson_val *value = yyjson_obj_get(block->data, mime[i]);
        if (!value)
            continue;
        if (!job) {
            job = g_new0(Job, 1);
            job->notice = notice;
            job->kind = mode == IOC_IMAGE_RESULT && !block->revision ? SAVED_RESULT : DECODE;
            job->cost = sizeof *job + strlen(fallback) + 1;
            if (spans)
                job->cost += sizeof(GArray) + spans->len * sizeof(IocSpan);
        }
        if (pending.length >= MAX_PENDING || job->cost + sizeof(GString) >= MAX_BUFFERED - buffered)
            break;
        gsize room = MAX_BUFFERED - buffered - job->cost - sizeof(GString);
        gsize limit = MIN(room, i == TEX ? IOC_TEX_LIMIT : MAX_ENCODED);
        g_autoptr(GString) text = join_payload(value, limit, limit);
        if (!text || !text->len || text->allocated_len > room)
            continue;
        job->cost += sizeof(GString) + text->allocated_len;
        /* A refresh retains just this allocation, not its MIME siblings. */
        if (i == SVG)
            job->svg.cost = sizeof(Job) + text->allocated_len;
        yyjson_val *size = yyjson_obj_get(block->metadata, mime[i]);
        job->sources[job->count++] = (Source){
            .format = i, .encoded = g_steal_pointer(&text), .width = hint(size, "width"), .height = hint(size, "height")
        };
    }
    if (!job)
        return NULL;

    GtkWidget *slot = display_slot();
    if (!job->count)
        show_fallback(ADW_CLAMP(slot), fallback, spans, plain);
    else {
        /* No borrowed JSON survives submission. Both math success and the
         * last-resort literal view may need the original plain sibling. */
        if (plain && strlen(plain) < MAX_BUFFERED - buffered - job->cost) {
            job->plain = g_strdup(plain);
            job->cost += strlen(plain) + 1;
        }
        job->spans = spans ? g_array_ref(spans) : NULL;
        if (mode == IOC_IMAGE_RESULT)
            ioc_result_loading(slot);
        enqueue(g_steal_pointer(&job), slot, fallback, mode == IOC_IMAGE_ALTERNATIVE);
    }
    return slot;
}

GtkWidget *ioc_image_new(yyjson_val *data, yyjson_val *metadata, const char *fallback, IocImageMode mode)
{
    IocBlock block = { .data = data, .metadata = metadata };
    g_autofree char *plain = mode == IOC_IMAGE_ATTACHMENT ? NULL : ioc_output_copy_plain(data);
    return image_new(&block, fallback, plain, FALSE, mode, NULL);
}

GtkWidget *ioc_image_result(const IocBlock *block, const char *plain, const char *notice, IocImageMode mode)
{
    return image_new(block, notice ? notice : block->text, plain, notice != NULL, mode, NULL);
}

GtkWidget *ioc_image_selected(const IocBlock *block, const char *type)
{
    if (!type)
        return NULL;
    g_autofree char *plain = ioc_output_copy_plain(block->data);
    return image_new(block, *block->text ? block->text : "[Image unavailable]", plain,
                     !*block->text, IOC_IMAGE_RESULT, type);
}
