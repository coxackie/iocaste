#include "widgets.h"
#include "control.h"
#include "results.h"
#include "nbjson.h"

#include <string.h>

#define VIEW_MIME "application/vnd.jupyter.widget-view+json"
#define CONTROLS "@jupyter-widgets/controls"
#define OUTPUT "@jupyter-widgets/output"
#define REF "IPY_MODEL_"
#define MAX_MODEL_BYTES (8u << 20)
#define MAX_SESSION_BYTES (64u << 20)
#define MAX_MODELS 1024
#define MAX_VIEWS 1024
#define MAX_QUEUE 128
#define MAX_RETIRED 4096

/* A comm outlives any particular cell/view. Keep model data, not a GtkWidget,
 * in the registry. An Output's records live in the ordinary output accumulator. */
typedef struct {
    IocWidgets *owner;
    char *id;
    yyjson_doc *state, *preview;
    IocOutput *output;
    IocResultGroup *group;
    gsize bytes, output_bytes;
    gint64 sent_us, latency_us;
    guint records, repair_timeout;
    gboolean clear_pending, dirty, feedback;
} Model;

typedef struct {
    IocWidgets *owner;
    GtkWidget *slot;
    char *id, *data, *metadata, *text;
    gsize bytes;
    guint nodes;
} Panel;

typedef enum {
    VALUE = IOC_CONTROL_VALUE, INDEX = IOC_CONTROL_INDEX,
    CLICK = IOC_CONTROL_CLICK, SUBMIT = IOC_CONTROL_SUBMIT, SYNC, CLOSE, FETCH
} Action;
typedef struct {
    Action action;
    char *id, *value;
    GWeakRef origin;
} Pending;

struct IocWidgets {
    IocWindow *window;
    CylleneSession *session;
    GHashTable *models, *seen;
    GList *panels, *captures;
    guint views, redraw, pump;
    gsize retained;
    GQueue queue, retired;
    char *request, *sent_value_id, *parent, *parent_session;
    gboolean enabled, refreshing, sending_sync, saturated, pacing;
};

static void schedule(IocWidgets *w);
static yyjson_doc *edit_state(IocWidgets *w, Model *m, Action action, const char *value);
static void set_state(IocWidgets *w, Model *m, yyjson_doc *state);
static void preview(IocWidgets *w, Model *m, GtkWidget *except);
static void changed(GtkWidget *control, IocControlEdit edit, const char *value, gpointer data);
static void refresh(IocWidgets *w, Model *m, GtkWidget *except, gboolean rebuild);

static const char *identifier(yyjson_val *value)
{
    const char *s = yyjson_get_str(value);
    size_t n = yyjson_get_len(value);
    return s && n && n <= 256 && !memchr(s, 0, n) ? s : NULL;
}

static gboolean version(yyjson_val *v, guint expected)
{
    guint64 n;
    return unsigned_field(v, &n) && n == expected;
}

static gboolean matches(yyjson_val *state, const char *key, const char *expected)
{
    yyjson_val *v = yyjson_obj_get(state, key);
    return !v || yyjson_equals_str(v, expected);
}

static gboolean bounded(yyjson_val *v, unsigned depth)
{
    if (depth > 48)
        return FALSE;
    size_t i, n;
    yyjson_val *child, *key;
    if (yyjson_is_arr(v)) {
        yyjson_arr_foreach(v, i, n, child)
            if (!bounded(child, depth + 1))
                return FALSE;
    } else if (yyjson_is_obj(v)) {
        yyjson_obj_foreach(v, i, n, key, child)
            if (!bounded(child, depth + 1))
                return FALSE;
    }
    return TRUE;
}

static yyjson_doc *parse(const char *json)
{
    return json ? yyjson_read(json, strlen(json), YYJSON_READ_NUMBER_AS_RAW) : NULL;
}

static void model_free(gpointer data)
{
    Model *m = data;
    g_clear_handle_id(&m->repair_timeout, g_source_remove);
    g_free(m->id);
    yyjson_doc_free(m->state);
    yyjson_doc_free(m->preview);
    ioc_result_group_free(m->group);
    ioc_output_free(m->output);
    g_free(m);
}

static void pending_free(gpointer data)
{
    Pending *p = data;
    g_weak_ref_clear(&p->origin);
    g_free(p->id);
    g_free(p->value);
    g_free(p);
}

static void notify(IocWidgets *w, const char *message)
{
    AdwToast *toast = adw_toast_new(message);
    adw_toast_set_use_markup(toast, FALSE);
    adw_toast_overlay_add_toast(w->window->overlay, toast);
}

static gboolean trait_edit(Action action)
{
    return action == VALUE || action == INDEX;
}

static const char *trait_name(Action action)
{
    return action == INDEX ? "index" : "value";
}

/* A submit or click observes all preceding edits, even if a later edit
 * targets the same model. Sync records are serialized only at send. */
static gboolean enqueue(IocWidgets *w, Action action, const char *id, const char *value, GtkWidget *origin)
{
    if (trait_edit(action) || action == SYNC) {
        for (GList *l = w->queue.tail; l; l = l->prev) {
            Pending *old = l->data;
            if (trait_edit(action) && (old->action == CLICK || old->action == SUBMIT))
                break;
            if (action == old->action && g_str_equal(id, old->id)) {
                g_free(old->value);
                old->value = g_strdup(value);
                g_weak_ref_set(&old->origin, origin);
                return TRUE;
            }
        }
    }
    if (w->queue.length >= MAX_QUEUE) {
        if (origin || action == SYNC)
            notify(w, "Too many pending widget changes");
        return FALSE;
    }
    Pending *p = g_new0(Pending, 1);
    p->action = action;
    p->id = g_strdup(id);
    p->value = g_strdup(value);
    g_weak_ref_init(&p->origin, origin);
    g_queue_push_tail(&w->queue, p);
    schedule(w);
    return TRUE;
}

/* A cancelled or interrupted send may not have reached the model. Ask for
 * state once, never replay an edit or a click with ambiguous side effects. */
static void reconcile(IocWidgets *w)
{
    if (w->sent_value_id) {
        Model *m = g_hash_table_lookup(w->models, w->sent_value_id);
        if (m)
            m->sent_us = m->latency_us = 0;
        enqueue(w, FETCH, w->sent_value_id, NULL, NULL);
        g_clear_pointer(&w->sent_value_id, g_free);
    }
}

static void sent(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    IocWidgets *w = g_object_get_data(source, "ioc-widgets");
    g_autoptr(GError) error = NULL;
    if (!cyllene_session_send_comm_finish(CYLLENE_SESSION(source), result, &error) && w) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            notify(w, error->message);
        reconcile(w);
        schedule(w);
        ioc_window_update(w->window);
    }
}

static GList *next_sync(IocWidgets *w)
{
    for (GList *l = w->queue.head; l; l = l->next) {
        Pending *p = l->data;
        if (p->action == SYNC) {
            Model *m = g_hash_table_lookup(w->models, p->id);
            if (m && m->feedback)
                return l;
        }
    }
    return NULL;
}

gboolean ioc_widgets_needs_sync(IocWidgets *w)
{
    if (!w)
        return FALSE;
    CylleneCommState state = cyllene_session_comm_state(w->session);
    return state != CYLLENE_COMM_TIMED_OUT &&
           ((w->sending_sync && state != CYLLENE_COMM_READY) || next_sync(w));
}

/* A submit carries no text on the wire. If the preceding edit was rejected
 * locally or replaced by the producer, don't submit a different value. */
static gboolean submit_matches(yyjson_doc *state, const char *json)
{
    yyjson_val *value = yyjson_obj_get(yyjson_doc_get_root(state), "value");
    g_autoptr(yyjson_doc) expected = parse(json);
    return yyjson_equals_str(yyjson_doc_get_root(expected), value ? yyjson_get_str(value) : "");
}

static gboolean pump(gpointer data)
{
    IocWidgets *w = data;
    w->pump = 0;
    w->pacing = FALSE;
    gboolean syncing = w->window->phase == IOC_SYNC;
    if (syncing && !ioc_widgets_needs_sync(w)) {
        ioc_execution_resume(w->window);
        return G_SOURCE_REMOVE;
    }
    if ((!w->enabled && !syncing) || cyllene_session_comm_state(w->session) != CYLLENE_COMM_READY)
        return G_SOURCE_REMOVE;
    while (w->queue.length) {
        GList *link = next_sync(w);
        if (!link && syncing)
            break;
        if (!link)
            link = w->queue.head;
        Pending *p = link->data;
        g_queue_delete_link(&w->queue, link);
        Model *m = g_hash_table_lookup(w->models, p->id);
        g_autoptr(GtkWidget) origin = g_weak_ref_get(&p->origin);
        g_autofree char *body = NULL;
        g_autoptr(yyjson_doc) candidate = NULL;
        gboolean close = p->action == CLOSE;
        if (close && !m && g_hash_table_contains(w->seen, p->id)) {
            body = g_strdup("{}");
        } else if (m && p->action == FETCH) {
            body = g_strdup("{\"method\":\"request_state\"}");
        } else if (m && p->action == SYNC && m->output && m->feedback) {
            g_autofree char *outputs = ioc_output_feedback(m->output, MAX_MODEL_BYTES);
            if (outputs)
                body = g_strdup_printf("{\"method\":\"update\",\"state\":{\"outputs\":%s},\"buffer_paths\":[]}", outputs);
            else
                notify(w, "Widget output too large to send back to the kernel");
            m->feedback = FALSE;
        } else if (m && origin && gtk_widget_get_root(origin) == GTK_ROOT(w->window) &&
                   gtk_widget_is_sensitive(origin) && !m->repair_timeout) {
            if (trait_edit(p->action)) {
                candidate = edit_state(w, m, p->action, p->value);
                if (candidate)
                    body = g_strdup_printf("{\"method\":\"update\",\"state\":{\"%s\":%s},\"buffer_paths\":[]}",
                                           trait_name(p->action), p->value);
            } else if ((p->action == CLICK || p->action == SUBMIT) &&
                       ioc_control_allows(yyjson_doc_get_root(m->state), (IocControlEdit)p->action) &&
                       (p->action != SUBMIT || submit_matches(m->state, p->value))) {
                body = g_strdup_printf("{\"method\":\"custom\",\"content\":{\"event\":\"%s\"}}",
                                       p->action == SUBMIT ? "submit" : "click");
            }
        }
        if (body) {
            g_autoptr(yyjson_mut_doc) doc = yyjson_mut_doc_new(NULL);
            g_autofree char *quoted = yyjson_mut_val_write(yyjson_mut_str(doc, p->id), 0, NULL);
            g_autofree char *content = g_strdup_printf("{\"comm_id\":%s,\"data\":%s}", quoted, body);
            g_free(w->request);
            g_clear_pointer(&w->sent_value_id, g_free);
            w->sending_sync = p->action == SYNC;
            w->request = cyllene_session_send_comm_async(w->session, close ? "comm_close" : "comm_msg",
                                                         content, NULL, NULL, 0, 15000, sent, NULL);
            if (w->request && candidate) {
                w->sent_value_id = g_strdup(p->id);
                m->sent_us = ioc_control_continuous(origin) ? g_get_monotonic_time() : 0;
                set_state(w, m, g_steal_pointer(&candidate));
            }
        }
        if (m && trait_edit(p->action))
            preview(w, m, body && w->request ? origin : NULL);
        pending_free(p);
        if (body)
            return G_SOURCE_REMOVE;
    }
    if (syncing)
        ioc_execution_resume(w->window);
    return G_SOURCE_REMOVE;
}

/* Pace repeated values for one continuous control, not clicks, feedback or
 * independent controls. Count time already spent waiting for the kernel; a
 * slow callback must not incur a second callback's worth of delay. */
static guint pace_delay(IocWidgets *w)
{
    Pending *p = g_queue_peek_head(&w->queue);
    if (w->queue.length != 1 || !trait_edit(p->action))
        return 0;
    Model *m = g_hash_table_lookup(w->models, p->id);
    if (!m || !m->sent_us)
        return 0;
    g_autoptr(GtkWidget) origin = g_weak_ref_get(&p->origin);
    if (!origin || !ioc_control_continuous(origin))
        return 0;
    gint64 interval = CLAMP(m->latency_us * 5 / 4, 33000, 150000);
    gint64 remaining = m->sent_us + interval - g_get_monotonic_time();
    return remaining > 0 ? (remaining + 999) / 1000 : 0;
}

static void schedule(IocWidgets *w)
{
    if (w->pacing && (w->queue.length != 1 || w->window->phase == IOC_SYNC || !w->enabled)) {
        g_clear_handle_id(&w->pump, g_source_remove);
        w->pacing = FALSE;
    }
    if (w->pump)
        return;
    if (w->window->phase == IOC_SYNC) {
        if (!ioc_widgets_needs_sync(w) || cyllene_session_comm_state(w->session) == CYLLENE_COMM_READY)
            w->pump = g_idle_add(pump, w);
    } else if (w->enabled && w->queue.length && cyllene_session_comm_state(w->session) == CYLLENE_COMM_READY) {
        guint delay = pace_delay(w);
        w->pacing = delay != 0;
        w->pump = delay ? g_timeout_add(delay, pump, w) : g_idle_add(pump, w);
    }
}

static gboolean append_output(IocWidgets *w, Model *m, const char *type, const char *json)
{
    gsize size = strlen(json);
    gboolean clear = g_str_equal(type, "clear_output");
    gboolean replace = m->clear_pending && !clear && !g_str_equal(type, "update_display_data");
    if (clear) {
        g_autoptr(yyjson_doc) doc = parse(json);
        m->clear_pending = yyjson_is_true(yyjson_obj_get(yyjson_doc_get_root(doc), "wait"));
        replace = !m->clear_pending;
    }
    if (replace) {
        g_clear_pointer(&m->group, ioc_result_group_free);
        m->clear_pending = FALSE;
        w->retained -= m->output_bytes;
        m->output_bytes = m->records = 0;
    }
    if (!clear) {
        if (++m->records > 1024 || size > MAX_MODEL_BYTES - m->output_bytes ||
            size > MAX_SESSION_BYTES - w->retained)
            return FALSE;
        m->output_bytes += size;
        w->retained += size;
    }
    return ioc_output_push(m->output, type, json, NULL);
}


/* Widget updates replace top-level traits. JSON null is a value, not deletion.
 * Never merge an identity change, nor keep a second copy of large outputs. */
static yyjson_doc *patched(IocWidgets *w, Model *m, yyjson_val *patch)
{
    if (!yyjson_is_obj(patch) || yyjson_obj_size(patch) > 128 || !bounded(patch, 0))
        return NULL;
    g_autoptr(yyjson_mut_doc) doc = m->state ? yyjson_doc_mut_copy(m->state, NULL) : yyjson_mut_doc_new(NULL);
    if (!m->state)
        yyjson_mut_doc_set_root(doc, yyjson_mut_obj(doc));
    yyjson_mut_val *root = yyjson_mut_doc_get_root(doc);
    yyjson_val *state = yyjson_doc_get_root(m->state);
    size_t i, n;
    yyjson_val *key, *v;
    yyjson_obj_foreach(patch, i, n, key, v) {
        const char *name = identifier(key);
        if (!name || yyjson_obj_get(patch, name) != v)
            return NULL;
        if (state && (g_str_has_prefix(name, "_model_") || g_str_has_prefix(name, "_view_")) &&
            !g_str_equal(name, "_view_count") && !yyjson_equals(v, yyjson_obj_get(state, name)))
            return NULL;
        if (!g_str_equal(name, "outputs") &&
            !yyjson_mut_obj_put(root, yyjson_val_mut_copy(doc, key), yyjson_val_mut_copy(doc, v)))
            return NULL;
    }
    gsize len;
    g_autofree char *json = yyjson_mut_write(doc, 0, &len);
    if (!json || len > 65536 || yyjson_mut_obj_size(root) > 128 || len > MAX_SESSION_BYTES - w->retained + m->bytes)
        return NULL;
    return parse(json);
}

static void set_state(IocWidgets *w, Model *m, yyjson_doc *state)
{
    yyjson_doc_free(m->state);
    m->state = state;
    w->retained -= m->bytes;
    m->bytes = yyjson_doc_get_read_size(state);
    w->retained += m->bytes;
}

static yyjson_doc *edit_state(IocWidgets *w, Model *m, Action action, const char *value)
{
    if (!value || m->repair_timeout || !ioc_control_allows(yyjson_doc_get_root(m->state), (IocControlEdit)action))
        return NULL;
    /* Controls supply a single yyjson-encoded literal. Only the two fixed
     * traits above can be projected or sent, never an arbitrary state patch. */
    g_autofree char *json = g_strdup_printf("{\"%s\":%s}", trait_name(action), value);
    g_autoptr(yyjson_doc) patch = parse(json);
    if (yyjson_obj_size(yyjson_doc_get_root(patch)) != 1)
        return NULL;
    g_autoptr(yyjson_doc) candidate = patched(w, m, yyjson_doc_get_root(patch));
    yyjson_val *state = yyjson_doc_get_root(candidate);
    if (!ioc_control_valid(state) || yyjson_is_true(yyjson_obj_get(state, "disabled")))
        return NULL;
    return g_steal_pointer(&candidate);
}

/* Project the latest unsent intent over the last sent/kernel state. A slow
 * callback can change the value or bounds while another edit is queued. */
static void preview(IocWidgets *w, Model *m, GtkWidget *except)
{
    g_clear_pointer(&m->preview, yyjson_doc_free);
    for (GList *l = w->queue.tail; l; l = l->prev) {
        Pending *p = l->data;
        if (trait_edit(p->action) && g_str_equal(p->id, m->id)) {
            m->preview = edit_state(w, m, p->action, p->value);
            break;
        }
    }
    refresh(w, m, except, FALSE);
}

static void display_output(GtkWidget *box, Model *m)
{
    /* A newly built view joins the upcoming refresh, not a separate decode. */
    if (m->group && m->dirty)
        return;
    g_autoptr(GPtrArray) blocks = ioc_output_blocks(m->output, TRUE);
    if (m->group) {
        ioc_result_group_render(m->group, box, blocks);
        return;
    }
    GtkWidget *old = gtk_widget_get_first_child(box);
    for (guint i = 0; i < blocks->len; i++) {
        GtkWidget *next = old ? gtk_widget_get_next_sibling(old) : NULL;
        IocBlock *block = blocks->pdata[i];
        gboolean same = old && block->revision && !block->truncated &&
                        GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(old), "revision")) == block->revision;
        GtkWidget *widget = same ? old : ioc_result_render(block, old);
        if (block->truncated)
            g_object_set_data(G_OBJECT(widget), "revision", NULL);
        if (widget != old) {
            gtk_box_insert_child_after(GTK_BOX(box), widget, old ? gtk_widget_get_prev_sibling(old) :
                                       gtk_widget_get_last_child(box));
            if (old)
                gtk_box_remove(GTK_BOX(box), old);
        }
        old = next;
    }
    while (old) {
        GtkWidget *next = gtk_widget_get_next_sibling(old);
        gtk_box_remove(GTK_BOX(box), old);
        old = next;
    }
}

static GtkWidget *build(Panel *panel, const char *id, guint depth)
{
    IocWidgets *w = panel->owner;
    Model *m = g_hash_table_lookup(w->models, id);
    if (!m || depth > 8 || ++panel->nodes > 128 || panel->nodes + w->views > MAX_VIEWS)
        return NULL;
    yyjson_val *state = yyjson_doc_get_root(m->preview ? m->preview : m->state);
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    gboolean hbox = yyjson_equals_str(name, "HBoxModel");
    GtkWidget *widget;
    if (hbox || yyjson_equals_str(name, "VBoxModel")) {
        yyjson_val *children = yyjson_obj_get(state, "children");
        if (!matches(state, "_view_name", hbox ? "HBoxView" : "VBoxView") || !yyjson_is_arr(children))
            return NULL;
        widget = gtk_box_new(hbox ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL, 8);
        g_object_set_data(G_OBJECT(widget), "widget-box", GINT_TO_POINTER(1));
        size_t i, n;
        yyjson_val *v;
        yyjson_arr_foreach(children, i, n, v) {
            const char *ref = yyjson_get_str(v);
            GtkWidget *child = ref && yyjson_get_len(v) == strlen(ref) && g_str_has_prefix(ref, REF) ?
                               build(panel, ref + strlen(REF), depth + 1) : NULL;
            if (!child) {
                g_object_unref(g_object_ref_sink(widget));
                return NULL;
            }
            gtk_box_append(GTK_BOX(widget), child);
        }
    } else if (m->output) {
        widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(widget, "widget-output");
        display_output(widget, m);
    } else {
        widget = ioc_control_new(state, changed, NULL);
        if (!widget)
            return NULL;
    }
    g_object_set_data_full(G_OBJECT(widget), "widget-id", g_strdup(id), g_free);
    return widget;
}

static void unregister_panel(Panel *p)
{
    IocWidgets *w = p->owner;
    if (w) {
        w->views -= p->nodes;
        w->retained -= p->bytes;
        w->panels = g_list_remove(w->panels, p);
        p->owner = NULL;
    }
}

static void panel_free(gpointer data)
{
    Panel *p = data;
    unregister_panel(p);
    g_free(p->id);
    g_free(p->data);
    g_free(p->text);
    g_free(p->metadata);
    g_free(p);
}

/* Only the original alternative travels with a slot. Do not consult the
 * notebook here: a save worker may have exclusive access when a comm closes. */
static void fallback(Panel *p)
{
    GtkWidget *slot = p->slot;
    unregister_panel(p);
    GtkWidget *old = gtk_widget_get_first_child(slot);
    if (old)
        gtk_box_remove(GTK_BOX(slot), old);
    g_autoptr(yyjson_doc) data = parse(p->data);
    g_autoptr(yyjson_doc) meta = parse(p->metadata);
    IocBlock block = { .data = yyjson_doc_get_root(data), .metadata = yyjson_doc_get_root(meta), .text = p->text };
    gtk_box_append(GTK_BOX(slot), ioc_result_render(&block, NULL));
    gtk_widget_set_sensitive(slot, TRUE);
    g_object_set_data(G_OBJECT(slot), "widget-panel", NULL);
}

GtkWidget *ioc_widgets_view(IocWidgets *w, const IocBlock *block)
{
    if (!w || !block->data)
        return NULL;
    yyjson_val *view = yyjson_obj_get(block->data, VIEW_MIME);
    const char *id = identifier(yyjson_obj_get(view, "model_id"));
    if (!id || !version(yyjson_obj_get(view, "version_major"), 2) ||
        !version(yyjson_obj_get(view, "version_minor"), 0) || !g_hash_table_contains(w->models, id))
        return NULL;
    Panel *p = g_new0(Panel, 1);
    p->owner = w;
    p->id = g_strdup(id);
    p->data = yyjson_val_write(block->data, 0, NULL);
    p->metadata = yyjson_val_write(block->metadata, 0, NULL);
    p->text = g_strdup(block->text);
    p->bytes = strlen(p->text) + (p->data ? strlen(p->data) : 0) + (p->metadata ? strlen(p->metadata) : 0);
    GtkWidget *child = p->bytes <= MAX_SESSION_BYTES - w->retained ? build(p, id, 0) : NULL;
    if (!child) {
        p->owner = NULL;
        panel_free(p);
        return NULL;
    }
    w->panels = g_list_prepend(w->panels, p);
    w->retained += p->bytes;
    w->views += p->nodes;
    p->slot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_set_data_full(G_OBJECT(p->slot), "widget-panel", p, panel_free);
    gtk_box_append(GTK_BOX(p->slot), child);
    gtk_widget_set_sensitive(p->slot, w->enabled);
    return p->slot;
}

static gboolean update_view(GtkWidget *node, Model *m, GtkWidget *except, gboolean rebuild)
{
    if (node == except)
        return TRUE;
    if (!g_strcmp0(g_object_get_data(G_OBJECT(node), "widget-id"), m->id)) {
        if (rebuild)
            return FALSE;
        if (!m->output)
            return ioc_control_update(node, yyjson_doc_get_root(m->preview ? m->preview : m->state));
        display_output(node, m);
    } else if (g_object_get_data(G_OBJECT(node), "widget-box")) {
        for (GtkWidget *child = gtk_widget_get_first_child(node); child; child = gtk_widget_get_next_sibling(child))
            if (!update_view(child, m, except, rebuild))
                return FALSE;
    }
    return TRUE;
}

static void refresh(IocWidgets *w, Model *m, GtkWidget *except, gboolean rebuild)
{
    w->refreshing = TRUE;
    for (GList *l = w->panels, *next; l; l = next) {
        Panel *p = l->data;
        next = l->next;
        GtkWidget *root = gtk_widget_get_first_child(p->slot);
        if (update_view(root, m, except, rebuild))
            continue;
        w->views -= p->nodes;
        p->nodes = 0;
        GtkWidget *replacement = build(p, p->id, 0);
        w->views += p->nodes;
        if (replacement) {
            gtk_box_remove(GTK_BOX(p->slot), root);
            gtk_box_append(GTK_BOX(p->slot), replacement);
        } else {
            fallback(p);
        }
    }
    w->refreshing = FALSE;
}

static gboolean redraw(gpointer data)
{
    IocWidgets *w = data;
    w->redraw = 0;
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, w->models);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        Model *m = value;
        if (m->dirty) {
            m->dirty = FALSE;
            refresh(w, m, NULL, FALSE);
            if (m->group)
                ioc_result_group_commit(m->group);
        }
    }
    return G_SOURCE_REMOVE;
}

static void queue_redraw(IocWidgets *w, Model *m)
{
    /* A superseded decode can finish before the coalesced refresh. */
    if (m->group)
        ioc_result_group_hold(m->group);
    m->dirty = TRUE;
    if (!w->redraw)
        w->redraw = g_timeout_add(16, redraw, w);
}

static void changed(GtkWidget *control, IocControlEdit edit, const char *value, gpointer data)
{
    (void)data;
    GtkRoot *root = gtk_widget_get_root(control);
    IocWidgets *w = IOC_IS_WINDOW(root) ? IOC_WINDOW(root)->widgets : NULL;
    if (!w || !w->enabled || w->refreshing)
        return;
    const char *id = g_object_get_data(G_OBJECT(control), "widget-id");
    Model *m = id ? g_hash_table_lookup(w->models, id) : NULL;
    if (!m || m->repair_timeout || !gtk_widget_is_sensitive(control))
        return;
    Action action = (Action)edit;
    if (trait_edit(action)) {
        yyjson_doc *candidate = edit_state(w, m, action, value);
        if (candidate && enqueue(w, action, id, value, control)) {
            yyjson_doc_free(m->preview);
            m->preview = candidate;
            refresh(w, m, control, FALSE);
        } else {
            yyjson_doc_free(candidate);
            preview(w, m, NULL);
        }
    } else if (ioc_control_allows(yyjson_doc_get_root(m->state), edit) &&
               (action != SUBMIT || submit_matches(m->preview ? m->preview : m->state, value))) {
        enqueue(w, action, id, value, control);
    }
}

/* Only recent invalid/closed IDs need tombstones. Live IDs are protected by
 * the registry itself, even after thousands of unrelated style/layout opens. */
static void retire(IocWidgets *w, const char *id)
{
    if (g_hash_table_contains(w->seen, id))
        return;
    if (w->retired.length == MAX_RETIRED)
        g_hash_table_remove(w->seen, g_queue_pop_head(&w->retired));
    char *key = g_strdup(id);
    g_hash_table_add(w->seen, key);
    g_queue_push_tail(&w->retired, key);
}

static void discard_pending(IocWidgets *w, Model *m, gboolean indices_only)
{
    for (GList *l = w->queue.head, *next; l; l = next) {
        next = l->next;
        Pending *p = l->data;
        if ((!indices_only || p->action == INDEX) && g_str_equal(p->id, m->id)) {
            g_queue_delete_link(&w->queue, l);
            pending_free(p);
        }
    }
}

static void drop(IocWidgets *w, Model *m, gboolean opening)
{
    /* An invalidated capture stays on the stack as a discard marker. Otherwise
     * a subsequent clear_output would erase the parent cell or outer widget. */
    retire(w, m->id);
    discard_pending(w, m, FALSE);
    if (!g_strcmp0(w->sent_value_id, m->id))
        g_clear_pointer(&w->sent_value_id, g_free);
    w->retained -= m->bytes + m->output_bytes;
    g_hash_table_steal(w->models, m->id);
    g_clear_pointer(&m->group, ioc_result_group_free);
    if (!opening) {
        w->saturated = FALSE;
        refresh(w, m, NULL, TRUE);
    }
    model_free(m);
}

static void selection_expired(gpointer data)
{
    Model *m = data;
    m->repair_timeout = 0;
    drop(m->owner, m, FALSE);
}

static GList *capture(IocWidgets *w, const char *id)
{
    return g_list_find_custom(w->captures, id, (GCompareFunc)g_strcmp0);
}

static void release(IocWidgets *w, const char *id)
{
    GList *link = capture(w, id);
    if (!link)
        return;
    Model *m = g_hash_table_lookup(w->models, id);
    g_free(link->data);
    w->captures = g_list_delete_link(w->captures, link);
    if (m && m->feedback)
        enqueue(w, SYNC, m->id, NULL, NULL);
}

static void end_captures(IocWidgets *w)
{
    while (w->captures)
        release(w, w->captures->data);
    g_clear_pointer(&w->parent, g_free);
    g_clear_pointer(&w->parent_session, g_free);
}

static gboolean same_parent(IocWidgets *w, const CylleneCommEvent *event)
{
    return w->parent && !g_strcmp0(event->request, w->parent) &&
           !g_strcmp0(event->session, w->parent_session);
}

static gboolean apply_state(IocWidgets *w, Model *m, yyjson_val *patch, const CylleneCommEvent *event)
{
    gboolean opening = !m->state;
    g_autoptr(yyjson_doc) merged = patched(w, m, patch);
    if (!merged)
        return FALSE;
    yyjson_val *state = yyjson_doc_get_root(merged);
    yyjson_val *name = yyjson_obj_get(state, "_model_name");
    gboolean output = yyjson_equals_str(name, "OutputModel");
    const char *module = output ? OUTPUT : CONTROLS;
    const char *ver = output ? "1.0.0" : "2.0.0";
    if (!identifier(name) || !yyjson_equals_str(yyjson_obj_get(state, "_model_module"), module) ||
        !yyjson_equals_str(yyjson_obj_get(state, "_model_module_version"), ver) ||
        !matches(state, "_view_module", module) || !matches(state, "_view_module_version", ver))
        return FALSE;
    if (output) {
        yyjson_val *msg = yyjson_obj_get(patch, "msg_id");
        if (!matches(state, "_view_name", "OutputView") || (msg && !yyjson_is_str(msg)))
            return FALSE;
        gboolean start = same_parent(w, event) && yyjson_equals_str(msg, w->parent);
        GList *link = start ? capture(w, m->id) : NULL;
        if (start && !link && g_list_length(w->captures) >= MAX_MODELS)
            return FALSE;
        yyjson_val *records = yyjson_obj_get(patch, "outputs");
        if (records) {
            /* Both accumulators exist during validation. Charge the candidate
             * before releasing the old one; renderers enforce separate caps. */
            gsize room = MAX_SESSION_BYTES - w->retained;
            gsize bytes = yyjson_doc_get_read_size(merged), used;
            IocOutput *next = bytes <= room ? ioc_output_replacement(m->output, records,
                                              MIN(MAX_MODEL_BYTES, room - bytes), &used) : NULL;
            if (!next) {
                if (opening || msg || capture(w, m->id))
                    return FALSE;
                notify(w, "Invalid or oversized widget update; keeping previous output");
                return TRUE;
            }
            if (!m->group)
                m->group = ioc_result_group_new();
            ioc_output_free(m->output);
            m->output = next;
            w->retained = w->retained - m->output_bytes + used;
            m->output_bytes = used;
            m->records = yyjson_arr_size(records);
            m->clear_pending = m->feedback = FALSE;
            if (!opening)
                queue_redraw(w, m);
        } else if (opening) {
            m->output = ioc_output_new();
        }
        set_state(w, m, g_steal_pointer(&merged));
        if (start) {
            if (link) {
                w->captures = g_list_remove_link(w->captures, link);
                w->captures = g_list_concat(link, w->captures);
            } else {
                w->captures = g_list_prepend(w->captures, g_strdup(m->id));
            }
        } else if (same_parent(w, event) && yyjson_equals_str(msg, "")) {
            release(w, m->id);
        }
    } else {
        gboolean box = yyjson_equals_str(name, "VBoxModel") || yyjson_equals_str(name, "HBoxModel");
        if (!box) {
            /* A producer can publish labels and the new index separately.
             * Disable during that gap. Do not clamp, echo, or extend the
             * deadline on further inconsistent patches. */
            if (ioc_control_valid(state)) {
                g_clear_handle_id(&m->repair_timeout, g_source_remove);
            } else if (ioc_control_waiting(state)) {
                if (!m->repair_timeout)
                    m->repair_timeout = g_timeout_add_once(1000, selection_expired, m);
            } else {
                return FALSE;
            }
            /* An explicit same-index reset can remap a producer-side object
             * without changing its label. Never replay an older selection. */
            if (!opening && (yyjson_obj_get(patch, "_options_labels") || yyjson_obj_get(patch, "index") ||
                             yyjson_is_true(yyjson_obj_get(patch, "disabled"))))
                discard_pending(w, m, TRUE);
        }
        set_state(w, m, g_steal_pointer(&merged));
        if (!opening && box && yyjson_obj_get(patch, "children"))
            refresh(w, m, NULL, TRUE);
        else if (!opening && !box)
            preview(w, m, NULL);
    }
    return TRUE;
}

static void comm(IocWidgets *w, const CylleneCommEvent *event)
{
    g_autoptr(yyjson_doc) doc = parse(event->content_json);
    yyjson_val *content = yyjson_doc_get_root(doc);
    const char *id = identifier(yyjson_obj_get(content, "comm_id"));
    if (!id)
        return;
    Model *m = g_hash_table_lookup(w->models, id);
    if (g_str_equal(event->type, "comm_close")) {
        if (m)
            drop(w, m, FALSE);
        else
            retire(w, id);
        return;
    }
    yyjson_val *data = yyjson_obj_get(content, "data");
    gboolean opening = g_str_equal(event->type, "comm_open");
    if (opening) {
        if (m || g_hash_table_contains(w->seen, id) || capture(w, id))
            return;
        if (!yyjson_equals_str(yyjson_obj_get(content, "target_name"), "jupyter.widget")) {
            retire(w, id);
            enqueue(w, CLOSE, id, NULL, NULL);
            return;
        }
        g_autoptr(yyjson_doc) meta = parse(event->metadata_json);
        yyjson_val *ver = yyjson_obj_get(yyjson_doc_get_root(meta), "version");
        if (!yyjson_equals_str(ver, "2.1.0") && !yyjson_equals_str(ver, "2.0.0")) {
            retire(w, id);
            return;
        }
        if (g_hash_table_size(w->models) >= MAX_MODELS) {
            if (!w->saturated)
                notify(w, "Live widget limit reached; restart the kernel to release models");
            w->saturated = TRUE;
            retire(w, id);
            return;
        }
        m = g_new0(Model, 1);
        m->owner = w;
        m->id = g_strdup(id);
        g_hash_table_insert(w->models, m->id, m);
    } else if (!yyjson_equals_str(yyjson_obj_get(data, "method"), "update")) {
        /* Single owning frontend. Local edits are already applied; optional
         * echo_update must not undo newer changes or recapture our output. */
        return;
    }
    if (!m) {
        yyjson_val *msg = yyjson_obj_get(yyjson_obj_get(data, "state"), "msg_id");
        if (same_parent(w, event) && yyjson_equals_str(msg, ""))
            release(w, id);
        return;
    }
    yyjson_val *paths = yyjson_obj_get(data, "buffer_paths");
    if (event->n_buffers || (paths && (!yyjson_is_arr(paths) || yyjson_arr_size(paths))) ||
        yyjson_doc_get_read_size(doc) > MAX_MODEL_BYTES ||
        !apply_state(w, m, yyjson_obj_get(data, "state"), event)) {
        /* Even a rejected capture start must shield the enclosing cell from
         * subsequent clear_output until release or the end of the request. */
        yyjson_val *state = yyjson_obj_get(data, "state");
        if ((m->output || yyjson_equals_str(yyjson_obj_get(state, "_model_name"), "OutputModel")) &&
            same_parent(w, event) && yyjson_equals_str(yyjson_obj_get(state, "msg_id"), w->parent) &&
            !capture(w, id) && g_list_length(w->captures) < MAX_MODELS)
            w->captures = g_list_prepend(w->captures, g_strdup(id));
        drop(w, m, opening);
        if (same_parent(w, event) && yyjson_equals_str(yyjson_obj_get(state, "msg_id"), ""))
            release(w, id);
    }
}

static gboolean receive(const CylleneCommEvent *event, gpointer data)
{
    IocWidgets *w = data;
    if (g_str_has_prefix(event->type, "comm_")) {
        comm(w, event);
        return TRUE;
    }
    if (g_str_equal(event->type, "status")) {
        g_autoptr(yyjson_doc) doc = parse(event->content_json);
        yyjson_val *state = yyjson_obj_get(yyjson_doc_get_root(doc), "execution_state");
        if (yyjson_equals_str(state, "busy")) {
            end_captures(w);
            w->parent = g_strdup(event->request);
            w->parent_session = g_strdup(event->session);
        } else if (yyjson_equals_str(state, "idle") && same_parent(w, event)) {
            end_captures(w);
        }
        if (w->request) {
            if (cyllene_session_comm_state(w->session) == CYLLENE_COMM_READY) {
                Model *m = w->sent_value_id ? g_hash_table_lookup(w->models, w->sent_value_id) : NULL;
                if (m && m->sent_us && yyjson_equals_str(state, "idle") && !g_strcmp0(w->request, event->request)) {
                    gint64 elapsed = g_get_monotonic_time() - m->sent_us;
                    m->latency_us = m->latency_us ? (3 * m->latency_us + elapsed) / 4 : elapsed;
                }
                g_clear_pointer(&w->request, g_free);
                g_clear_pointer(&w->sent_value_id, g_free);
                w->sending_sync = FALSE;
            }
            ioc_window_update(w->window);
            schedule(w);
        }
        return FALSE;
    }
    if (!w->captures || !same_parent(w, event))
        return FALSE;
    Model *m = g_hash_table_lookup(w->models, w->captures->data);
    if (!m)
        return TRUE;
    if (!append_output(w, m, event->type, event->content_json)) {
        drop(w, m, FALSE);
        notify(w, "Invalid or oversized widget output");
    } else {
        /* A deferred clear leaves the previous frame intact. Re-decoding it
         * while the callback computes its replacement also wastes a sandbox. */
        if (!m->clear_pending || !g_str_equal(event->type, "clear_output")) {
            /* An appended stream must not tear apart an unfinished direct
             * prefix. Once shown, return to ordinary incremental updates. */
            if (!ioc_result_group_pending(m->group))
                g_clear_pointer(&m->group, ioc_result_group_free);
            m->feedback = TRUE;
            queue_redraw(w, m);
        }
    }
    return TRUE;
}

static void reset(IocWidgets *w)
{
    g_clear_handle_id(&w->pump, g_source_remove);
    w->pacing = FALSE;
    g_clear_handle_id(&w->redraw, g_source_remove);
    g_queue_clear_full(&w->queue, pending_free);
    g_list_free_full(w->captures, g_free);
    w->captures = NULL;
    g_clear_pointer(&w->sent_value_id, g_free);
    end_captures(w);
    w->refreshing = TRUE;
    g_hash_table_remove_all(w->models);
    while (w->panels)
        fallback(w->panels->data);
    w->refreshing = FALSE;
    w->saturated = FALSE;
    w->retained = 0;
}

static void discard_changes(IocWidgets *w)
{
    g_clear_handle_id(&w->pump, g_source_remove);
    w->pacing = FALSE;
    /* A capture may already have ended while its callback is still busy.
     * Keep its unsent feedback for the next Run, not the queued user edits. */
    for (GList *l = w->queue.head, *next; l; l = next) {
        next = l->next;
        Pending *p = l->data;
        if (p->action != SYNC) {
            g_queue_delete_link(&w->queue, l);
            pending_free(p);
        }
    }
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, w->models);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        Model *m = value;
        if (m->preview)
            preview(w, m, NULL);
    }
    reconcile(w);
}

static void comm_error(CylleneSession *session, const char *request, const GError *error, gpointer data)
{
    (void)session;
    IocWidgets *w = data;
    if (!request)
        reset(w);
    else
        discard_changes(w);
    notify(w, error->message);
    ioc_window_update(w->window);
}

IocWidgets *ioc_widgets_new(IocWindow *window, CylleneSession *session)
{
    IocWidgets *w = g_new0(IocWidgets, 1);
    w->session = session;
    w->window = window;
    w->models = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, model_free);
    w->seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_object_set_data(G_OBJECT(session), "ioc-widgets", w);
    g_signal_connect(session, "comm-error", G_CALLBACK(comm_error), w);
    cyllene_session_set_comm_handler(session, receive, w, NULL);
    return w;
}

void ioc_widgets_free(IocWidgets *w)
{
    cyllene_session_set_comm_handler(w->session, NULL, NULL, NULL);
    g_signal_handlers_disconnect_by_data(w->session, w);
    g_object_set_data(G_OBJECT(w->session), "ioc-widgets", NULL);
    reset(w);
    g_hash_table_unref(w->models);
    g_queue_clear(&w->retired);
    g_hash_table_unref(w->seen);
    g_free(w->request);
    g_free(w);
}

void ioc_widgets_enable(IocWidgets *w, gboolean enabled)
{
    if (!w)
        return;
    enabled = enabled && cyllene_session_comm_state(w->session) != CYLLENE_COMM_TIMED_OUT;
    if (w->enabled != enabled) {
        w->enabled = enabled;
        for (GList *l = w->panels; l; l = l->next) {
            Panel *p = l->data;
            gtk_widget_set_sensitive(p->slot, enabled);
        }
    }
    schedule(w);
}

gboolean ioc_widgets_pending(IocWidgets *w)
{
    if (!w)
        return FALSE;
    if (w->queue.length || w->redraw || w->pump || cyllene_session_comm_state(w->session) != CYLLENE_COMM_READY)
        return TRUE;
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, w->models);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        Model *m = value;
        if (ioc_result_group_pending(m->group))
            return TRUE;
    }
    return FALSE;
}

gboolean ioc_widgets_busy(IocWidgets *w)
{
    if (!w || !w->request)
        return FALSE;
    CylleneCommState state = cyllene_session_comm_state(w->session);
    return state == CYLLENE_COMM_BUSY || state == CYLLENE_COMM_TIMED_OUT;
}

gboolean ioc_widgets_interrupt(IocWidgets *w)
{
    if (!ioc_widgets_busy(w) || !cyllene_session_interrupt_comm(w->session, w->request))
        return FALSE;
    discard_changes(w);
    return TRUE;
}
