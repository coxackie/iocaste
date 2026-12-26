/* Opt-in Linux probe. From the project root, with a trusted local python3
 * kernel providing ipykernel and ipywidgets:
 *   make build/m10-lifetime
 *   python3 -B tests/broadway.py --live python3 build/m10-lifetime
 * Append --repeat for rerun and interrupt checks instead of latency samples.
 * For native frame checks use the private display from tests/benchmark.py's
 * desktop() with GDK_BACKEND=wayland, WAYLAND_DISPLAY=benchmark, GSK_RENDERER=gl,
 * IOC_LIVE_KERNEL=python3 and JUPYTER_RUNTIME_DIR set to its temporary runtime. */
#define main gui_suite_main
#include "test-gui.c"
#undef main

/* Inspect the actual registry, not a mirror of the wire protocol. Link without
 * widgets.o. Disambiguate two static helpers shared in name only. */
#define preview(...) registry_preview(__VA_ARGS__)
#define matches registry_matches
#include "widgets.c"
#undef matches
#undef preview

static gboolean wayland;

static const char setup[] =
    "import gc, ipykernel, ipywidgets as w, json, sys, time\n"
    "from IPython.display import display\n"
    "print(sys.version.split()[0], ipykernel.__version__, w.__version__)\n"
    "def show_panel():\n"
    "    global times\n"
    "    times = []\n"
    "    power = w.Dropdown(description='Power', options=[('Square',2), ('Cube',3)])\n"
    "    title = w.Text(description='label', value='y')\n"
    "    fit = w.RadioButtons(description='Fit', options=[('Constant',0), ('Linear',1)])\n"
    "    grid = w.SelectionSlider(description='Grid', options=[('Coarse',4), ('Fine',16)])\n"
    "    rows = w.IntRangeSlider(description='Rows', min=0, max=10, value=(2,8))\n"
    "    band = w.FloatRangeSlider(description='Band', min=0, max=10, step=0.5, value=(2,8))\n"
    "    out = w.Output()\n"
    "    controls = [power, title, fit, grid, rows, band]\n"
    "    def update(event=None):\n"
    "        start = time.perf_counter_ns()\n"
    "        n = 2**power.value + (title.value == 'Δ') + fit.value + grid.value\n"
    "        n += rows.value[1]-rows.value[0] + int(2*(band.value[1]-band.value[0]))\n"
    "        computed = time.perf_counter_ns()\n"
    "        text = f'{title.value}: {n}'\n"
    "        svg = (f'<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"24\">'\n"
    "               f'<rect width=\"{n}\" height=\"24\" fill=\"#168889\"/></svg>')\n"
    "        pair = tuple(dict(output_type='display_data', data=data, metadata={}) for data in\n"
    "                     ({'text/plain':text}, {'text/plain':text, 'image/svg+xml':svg}))\n"
    "        formatted = time.perf_counter_ns()\n"
    "        out.outputs = pair\n"
    "        sent = time.perf_counter_ns()\n"
    "        if event is not None:\n"
    "            times.append([computed-start, formatted-computed, sent-formatted])\n"
    "    for c in controls: c.observe(update, names='value')\n"
    "    update()\n"
    "    panel = w.VBox([*controls, out])\n"
    "    display(panel, panel)\n"
    "def finish_panel():\n"
    "    w.Widget.close_all()\n"
    "    gc.collect()\n"
    "    print(json.dumps(times))";

static const char *const controls[] = {
    "Dropdown", "Text", "RadioButtons", "SelectionSlider", "IntRangeSlider", "FloatRangeSlider"
};
static const char *const results[] = { "y: 26", "y: 30", "Δ: 31", "Δ: 32", "Δ: 44", "Δ: 42", "Δ: 40" };
enum { CYCLES = 20, VIEWS = 2, EDITS = G_N_ELEMENTS(controls), NODES = EDITS + 2, FRAMES = EDITS + 1 };
enum { QUEUED, RESPONSE, REDRAW, DECODE, READY, COMPUTE, FORMAT, ASSIGN, METRICS };
static const char *const stages[] = {
    "edit-send", "send-output", "redraw", "decode-promote", "edit-ready",
    "python-compute", "python-format", "python-assign"
};
typedef double Sample[METRICS];

typedef struct {
    GWeakRef slots[VIEWS], nodes[VIEWS * NODES];
    GWeakRef pictures[VIEWS * FRAMES], *textures;
} Watches;

/* A backend may outlive the picture. Keep watching the entire texture cohort
 * until window teardown, including the ones still alive at early checkpoints. */
static guint alive(GWeakRef *refs, guint n)
{
    guint count = 0;
    for (guint i = 0; i < n; i++) {
        g_autoptr(GObject) object = g_weak_ref_get(&refs[i]);
        count += object != NULL;
    }
    return count;
}

static void watch_panel(IocWindow *window, Watches *refs)
{
    check_widget_view(window, 0, VIEWS - 1, "display_data");
    g_assert_cmpuint(g_list_length(window->widgets->panels), ==, VIEWS);
    g_assert_cmpuint(window->widgets->views, ==, VIEWS * NODES);
    g_assert_cmpuint(g_hash_table_size(window->widgets->models), ==, NODES);
    for (guint i = 0; i < VIEWS; i++) {
        GtkWidget *slot = output_at(window, 0, i);
        GtkWidget *box = gtk_widget_get_first_child(slot);
        g_weak_ref_init(&refs->slots[i], slot);
        g_weak_ref_init(&refs->nodes[i * NODES], box);
        guint n = 1;
        for (GtkWidget *child = gtk_widget_get_first_child(box); child; child = gtk_widget_get_next_sibling(child)) {
            g_assert_cmpuint(n, <, NODES);
            g_assert_nonnull(g_object_get_data(G_OBJECT(child), "widget-id"));
            g_weak_ref_init(&refs->nodes[i * NODES + n++], child);
        }
        g_assert_cmpuint(n, ==, NODES);
    }
}

static GBytes *watch_frame(IocWindow *window, Watches *refs, guint frame)
{
    GBytes *first = NULL;
    for (guint i = 0; i < VIEWS; i++) {
        GtkWidget *out = widget_part(output_at(window, 0, i), GTK_TYPE_BOX, "widget-output");
        g_assert_nonnull(out);
        GtkWidget *label = gtk_widget_get_first_child(out), *slot = gtk_widget_get_last_child(out);
        g_assert_true(GTK_IS_LABEL(label));
        g_assert_true(gtk_widget_get_next_sibling(label) == slot);
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, results[frame]);
        GdkTexture *texture = panel_texture(slot, results[frame]);
        guint k = frame * VIEWS + i;
        g_weak_ref_init(&refs->pictures[k], widget_part(slot, GTK_TYPE_PICTURE, NULL));
        g_weak_ref_init(&refs->textures[k], texture);
        g_autoptr(GBytes) bytes = pixels(texture);
        if (first)
            g_assert_true(g_bytes_equal(first, bytes));
        else
            first = g_steal_pointer(&bytes);
    }
    return first;
}

static void edit(IocWindow *window, guint step)
{
    switch (step) {
    case 0:
        gtk_drop_down_set_selected(m10_dropdown(widget_input(window, 0, "Power"), 0, "Square"), 1);
        break;
    case 1:
        gtk_editable_set_text(GTK_EDITABLE(m10_entry(window, 0)), "Δ");
        break;
    case 2:
        gtk_check_button_set_active(m10_fit(window, 0, 0), TRUE);
        break;
    case 3:
        gtk_range_set_value(widget_scale(window, 0, "Grid", 0), 1);
        break;
    default: {
        GtkRange *ends[2];
        GtkWidget *input = widget_input(window, 0, step == 4 ? "Rows" : "Band");
        g_assert_nonnull(input);
        g_assert_cmpuint(m10_scales(gtk_widget_get_parent(input), ends, 0), ==, 2);
        gtk_range_set_value(ends[0], step == 4 ? 3 : 1.5);
        gtk_range_set_value(ends[1], step == 4 ? 7 : 6.5);
    }
    }
}

typedef struct {
    GtkWidget *out;
    const char *expected;
    GMainLoop *loop;
    gint64 painted;
    GtkWidget *viewport;
    GdkSurface *surface;
    gint64 frame;
} Paint;

static gboolean inside(GtkWidget *widget, GtkWidget *viewport, graphene_rect_t *bounds)
{
    return gtk_widget_get_mapped(widget) && gtk_widget_compute_bounds(widget, viewport, bounds) &&
           bounds->size.width > 0 && bounds->size.height > 0 && bounds->origin.x >= 0 && bounds->origin.y >= 0 &&
           bounds->origin.x + bounds->size.width <= gtk_widget_get_width(viewport) &&
           bounds->origin.y + bounds->size.height <= gtk_widget_get_height(viewport);
}

/* Observe render before GTK handles the signal. A frame-clock tick alone need
 * not contain a draw of our surface, and a mapped child can be offscreen. */
static gboolean rendering(GSignalInvocationHint *hint, guint n, const GValue *args, gpointer data)
{
    (void)hint;
    (void)n;
    Paint *paint = data;
    if (g_value_get_object(args) == paint->surface) {
        GtkWidget *label = gtk_widget_get_first_child(paint->out);
        if (GTK_IS_LABEL(label) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(label)), paint->expected))
            paint->frame = gdk_frame_clock_get_frame_counter(gdk_surface_get_frame_clock(paint->surface));
    }
    return TRUE;
}

static void check_visible_pair(Paint *paint, GtkWidget *label, GtkWidget *slot, GdkTexture *texture)
{
    GtkWidget *picture = widget_part(slot, GTK_TYPE_PICTURE, NULL);
    graphene_rect_t text, image;
    g_assert_true(gdk_surface_get_mapped(paint->surface));
    g_assert_true(gtk_widget_get_next_sibling(label) == slot);
    g_assert_true(inside(label, paint->viewport, &text));
    g_assert_true(inside(picture, paint->viewport, &image));

    /* Check the final 40-pixel bar itself, not just the new alternative text.
     * The preceding result is 42 pixels wide. The private monitor is 1x. */
    g_assert_cmpint(gdk_texture_get_width(texture), ==, 64);
    g_assert_cmpint(gdk_texture_get_height(texture), ==, 24);
    g_autoptr(GdkTextureDownloader) download = gdk_texture_downloader_new(texture);
    gdk_texture_downloader_set_format(download, GDK_MEMORY_A8);
    gsize stride;
    g_autoptr(GBytes) bytes = gdk_texture_downloader_download_bytes(download, &stride);
    const guint8 *alpha = g_bytes_get_data(bytes, NULL);
    for (guint x = 0; x < 64; x++)
        g_assert_cmpuint(alpha[12 * stride + x], ==, x < 40 ? 255 : 0);
    g_test_message("Wayland frame=%" G_GINT64_FORMAT " viewport=%dx%d label=%.1f,%.1f+%.1fx%.1f "
                   "picture=%.1f,%.1f+%.1fx%.1f bar=40", paint->frame,
                   gtk_widget_get_width(paint->viewport), gtk_widget_get_height(paint->viewport),
                   text.origin.x, text.origin.y, text.size.width, text.size.height,
                   image.origin.x, image.origin.y, image.size.width, image.size.height);
}

static void after_paint(GdkFrameClock *clock, Paint *paint)
{
    gint64 now = g_get_monotonic_time();
    if (paint->painted || (wayland && paint->frame != gdk_frame_clock_get_frame_counter(clock)))
        return;
    GtkWidget *label = gtk_widget_get_first_child(paint->out);
    if (!GTK_IS_LABEL(label) || g_strcmp0(gtk_label_get_text(GTK_LABEL(label)), paint->expected))
        return;
    GtkWidget *slot = gtk_widget_get_last_child(paint->out);
    GdkTexture *texture = panel_texture(slot, paint->expected);
    g_assert_true(gtk_widget_get_mapped(slot));
    if (wayland)
        check_visible_pair(paint, label, slot, texture);
    paint->painted = now;
    g_main_loop_quit(paint->loop);
}

/* One outstanding edit, one direct replacement. Observe state at main-context
 * boundaries; neither the send nor an idle notification proves delivery. */
static void measure_edit(IocWindow *window, guint step, Sample sample, double *last_paint)
{
    IocWidgets *w = window->widgets;
    /* Clientless Broadway can take ~1 s per frame. Sample only the last
     * replacement, never gate intermediate edits on that backend clock. */
    gboolean last = step == EDITS - 1;
    g_autoptr(GMainLoop) loop = last ? g_main_loop_new(NULL, FALSE) : NULL;
    Paint paint = { .out = widget_output(window, 0), .expected = results[step + 1], .loop = loop, .frame = -1 };
    guint render = 0;
    gulong hook = 0;
    if (last && wayland) {
        paint.surface = gtk_native_get_surface(GTK_NATIVE(window));
        paint.viewport = gtk_widget_get_ancestor(paint.out, GTK_TYPE_VIEWPORT);
        g_assert_nonnull(paint.viewport);
        /* Position the first result before starting the final edit's timer. */
        WAIT_UNTIL(!window->scroll_tick && gtk_widget_get_height(paint.out) > 0);
        gtk_viewport_scroll_to(GTK_VIEWPORT(paint.viewport), paint.out, NULL);
        graphene_rect_t bounds;
        WAIT_UNTIL(inside(paint.out, paint.viewport, &bounds));
        render = g_signal_lookup("render", GDK_TYPE_SURFACE);
        hook = g_signal_add_emission_hook(render, 0, rendering, &paint, NULL);
        g_assert_cmpuint(hook, >, 0);
    }
    GdkFrameClock *clock = gtk_widget_get_frame_clock(GTK_WIDGET(window));
    gulong handler = last ? g_signal_connect_after(clock, "after-paint", G_CALLBACK(after_paint), &paint) : 0;
    g_assert_false(ioc_widgets_pending(w));
    g_assert_null(w->request);
    gint64 start = g_get_monotonic_time();
    edit(window, step);
    WAIT_UNTIL(w->request);
    gint64 sent = g_get_monotonic_time();
    WAIT_UNTIL(w->redraw);
    gint64 received = g_get_monotonic_time();
    WAIT_UNTIL(!w->redraw);
    gint64 staged = g_get_monotonic_time();
    wait_widgets(window);
    gint64 ready = g_get_monotonic_time();
    if (last) {
        if (!paint.painted) {
            guint timeout = g_timeout_add_once(8000, end_sample, loop);
            g_main_loop_run(loop);
            g_assert_cmpint(paint.painted, >, 0);
            g_source_remove(timeout);
        }
        g_signal_handler_disconnect(clock, handler);
        if (hook)
            g_signal_remove_emission_hook(render, hook);
        *last_paint = (paint.painted - start) / 1000.;
    }
    sample[QUEUED] = (sent - start) / 1000.;
    sample[RESPONSE] = (received - sent) / 1000.;
    sample[REDRAW] = (staged - received) / 1000.;
    sample[DECODE] = (ready - staged) / 1000.;
    sample[READY] = (ready - start) / 1000.;
}

static void kernel_times(IocWindow *window, Sample *samples)
{
    g_autoptr(yyjson_doc) doc = parse(preview(window, 0));
    yyjson_val *rows = yyjson_doc_get_root(doc);
    g_assert_cmpuint(yyjson_arr_size(rows), ==, EDITS);
    for (guint i = 0; i < EDITS; i++) {
        yyjson_val *row = yyjson_arr_get(rows, i);
        g_assert_cmpuint(yyjson_arr_size(row), ==, 3);
        for (guint j = 0; j < 3; j++) {
            guint64 ns = 0;
            g_assert_true(unsigned_field(yyjson_arr_get(row, j), &ns));
            samples[i][COMPUTE + j] = ns / 1e6;
        }
    }
}

static int compare_ms(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void summary(const char *name, const char *metric, double *values, guint n)
{
    qsort(values, n, sizeof(double), compare_ms);
    g_test_message("%s %s n=%u median=%.4f p95=%.4f ms", name, metric, n,
                   (values[(n - 1) / 2] + values[n / 2]) / 2, values[(95 * n + 99) / 100 - 1]);
}

static void pause_loop(guint ms)
{
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add_once(ms, end_sample, loop);
    g_main_loop_run(loop);
}

static void idle_cpu(IocWindow *window, const char *stage)
{
    pause_loop(2000);
    memory(stage);
    double samples[5];
    for (guint i = 0; i < G_N_ELEMENTS(samples); i++) {
        g_assert_false(ioc_widgets_pending(window->widgets));
        gint64 start = g_get_monotonic_time();
        clock_t cpu = clock();
        pause_loop(1000);
        samples[i] = 1000. * (clock() - cpu) / CLOCKS_PER_SEC;
        g_test_message("%s idle %.3f ms CPU in %.3f s", stage, samples[i], (g_get_monotonic_time() - start) / 1e6);
    }
    g_assert_false(ioc_widgets_pending(window->widgets));
    summary(stage, "idle-CPU", samples, G_N_ELEMENTS(samples));
}

static void registry(IocWidgets *w, const char *stage)
{
    GHashTableIter iter;
    gpointer value;
    gsize output = 0;
    g_hash_table_iter_init(&iter, w->models);
    while (g_hash_table_iter_next(&iter, NULL, &value))
        output += ((Model *)value)->output_bytes;
    g_test_message("%s models=%u panels=%u nodes=%u retained=%zu B output=%zu B retired=%u", stage,
                   g_hash_table_size(w->models), g_list_length(w->panels), w->views, w->retained, output, w->retired.length);
}

static void lifetime(void)
{
    IocWindow *window = with_kernel();
    g_test_message("Display=%s renderer=%s", G_OBJECT_TYPE_NAME(gtk_widget_get_display(GTK_WIDGET(window))),
                   G_OBJECT_TYPE_NAME(gtk_native_get_renderer(GTK_NATIVE(window))));
    gtk_text_buffer_set_text(buffer(window, 0), setup, -1);
    gint64 start = g_get_monotonic_time();
    m7_run(window, 0, 1);
    g_test_message("Kernel + setup %.3f ms; Python ipykernel ipywidgets: %s", (g_get_monotonic_time() - start) / 1000.,
                   preview(window, 0));
    action(window, "win.clear");
    gtk_text_buffer_set_text(buffer(window, 0), "finish_panel()", -1);
    IocWidgets *w = window->widgets;
    registry(w, "Baseline");
    idle_cpu(window, "Baseline");
    GWeakRef textures[(CYCLES + 1) * VIEWS * FRAMES];
    Sample samples[CYCLES + 1][EDITS];
    double creation[CYCLES + 1], removal[CYCLES + 1], paints[CYCLES + 1];
    g_test_message("cycle control edit-send send-output redraw decode-promote edit-ready "
                   "python-compute python-format python-assign (ms)");
    for (guint cycle = 0; cycle <= CYCLES; cycle++) {
        Watches refs = { .textures = textures + cycle * VIEWS * FRAMES };
        start = g_get_monotonic_time();
        run_text(window, 0, "show_panel()");
        m7_finished(window, 0, 2 * cycle + 2);
        creation[cycle] = (g_get_monotonic_time() - start) / 1000.;
        watch_panel(window, &refs);
        g_autoptr(GBytes) previous = watch_frame(window, &refs, 0);
        g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
        if (!cycle) {
            registry(w, "Live");
            idle_cpu(window, "Live");
        }
        for (guint i = 0; i < EDITS; i++) {
            measure_edit(window, i, samples[cycle][i], &paints[cycle]);
            GBytes *next = watch_frame(window, &refs, i + 1);
            g_assert_false(g_bytes_equal(previous, next));
            g_bytes_unref(previous);
            previous = next;
        }
        g_clear_pointer(&previous, g_bytes_unref);
        check_unchanged(window, before);
        if (!cycle)
            registry(w, "Edited");
        start = g_get_monotonic_time();
        action(window, "win.clear");
        g_assert_null(output_at(window, 0, 0));
        g_assert_null(w->panels);
        g_assert_cmpuint(w->views, ==, 0);
        g_assert_cmpuint(g_hash_table_size(w->models), ==, NODES);
        if (!cycle)
            registry(w, "Cleared");
        run_text(window, 0, "finish_panel()");
        m7_finished(window, 0, 2 * cycle + 3);
        removal[cycle] = (g_get_monotonic_time() - start) / 1000.;
        kernel_times(window, samples[cycle]);
        action(window, "win.clear");
        pause_loop(100);
        g_assert_cmpuint(g_hash_table_size(w->models), ==, 0);
        g_assert_cmpuint(w->retained, ==, 0);
        guint slots = surviving(refs.slots, VIEWS), nodes = surviving(refs.nodes, VIEWS * NODES);
        guint pictures = surviving(refs.pictures, VIEWS * FRAMES);
        g_test_message("cycle %u create=%.3f remove=%.3f last-after-paint=%.3f ms surviving slots=%u nodes=%u "
                       "pictures=%u textures=%u prior-textures=%u", cycle, creation[cycle], removal[cycle], paints[cycle],
                       slots, nodes, pictures,
                       alive(refs.textures, VIEWS * FRAMES), alive(textures, cycle * VIEWS * FRAMES));
        g_assert_cmpuint(slots + nodes + pictures, ==, 0);

        for (guint i = 0; i < EDITS; i++) {
            double *s = samples[cycle][i];
            g_test_message("%u %s %.3f %.3f %.3f %.3f %.3f %.6f %.6f %.6f", cycle, controls[i],
                           s[QUEUED], s[RESPONSE], s[REDRAW], s[DECODE], s[READY],
                           s[COMPUTE], s[FORMAT], s[ASSIGN]);
        }
        if (cycle % 5 == 0) {
            registry(w, "Closed");
            memory("Closed");
        }
    }
    idle_cpu(window, "After");
    g_test_message("Textures after idle: %u/%zu", alive(textures, G_N_ELEMENTS(textures)), G_N_ELEMENTS(textures));
    m7_stop(window);
    pause_loop(500);
    memory("Window closed");
    guint left = surviving(textures, G_N_ELEMENTS(textures));
    g_test_message("Textures after window close: %u/%zu", left, G_N_ELEMENTS(textures));
    summary("warm", "create", creation + 1, CYCLES);
    summary("warm", "remove", removal + 1, CYCLES);
    summary(controls[EDITS - 1], "edit-after-paint", paints + 1, CYCLES);
    for (guint metric = 0; metric < METRICS; metric++) {
        double values[CYCLES * EDITS];
        for (guint i = 0; i < EDITS; i++) {
            for (guint k = 0; k < CYCLES; k++)
                values[i * CYCLES + k] = samples[k + 1][i][metric];
            if (metric == READY)
                summary(controls[i], stages[metric], values + i * CYCLES, CYCLES);
        }
        summary("all", stages[metric], values, G_N_ELEMENTS(values));
    }
    g_assert_cmpuint(left, ==, 0);
}

/* Interrupt after Output.__exit__ but before the callback returns. The
 * captured stream belongs to the completed capture, not the unsent edit. */
static void interrupt_capture(IocWindow *window, guint *count)
{
    run_text(window, 0,
        "from IPython.display import clear_output\n"
        "s = w.IntSlider(description='Ready')\n"
        "out = w.Output()\n"
        "panel = w.VBox([s, out])\n"
        "events = []\n"
        "def slow(change):\n"
        "    events.append(change.new)\n"
        "    if change.new == 1:\n"
        "        with out:\n"
        "            clear_output(wait=True)\n"
        "            print(len(events), flush=True)\n"
        "        try:\n"
        "            s.description = 'Waiting'\n"
        "            time.sleep(20)\n"
        "        except KeyboardInterrupt: s.description = 'Stopped'\n"
        "    else: s.description = 'Ready'\n"
        "s.observe(slow, names='value')\n"
        "display(panel, panel)");
    m7_finished(window, 0, ++*count);
    IocWidgets *w = window->widgets;
    for (guint i = 0; i < 5; i++) {
        g_autofree char *before = ioc_notebook_serialize(window->book, NULL);
        gtk_range_set_value(widget_scale(window, 0, "Ready", 0), 1);
        WAIT_UNTIL(widget_input(window, 0, "Waiting") && enabled(window, "interrupt"));
        g_assert_true(ioc_widgets_needs_sync(w));
        gtk_range_set_value(widget_scale(window, 0, "Waiting", 1), 3);
        action(window, "win.interrupt");
        WAIT_UNTIL(widget_input(window, 0, "Stopped"));
        wait_widgets(window);
        widget_scale(window, 0, "Stopped", 1);
        g_autofree char *text = g_strdup_printf("%u\n", 2 * i + 1);
        g_assert_cmpstr(widget_text(window, 0), ==, text);
        check_unchanged(window, before);

        run_text(window, 0, "print(s.value, [r['text'].strip() for r in out.outputs], events == [1,0] * (len(events)//2) + [1])");
        m7_finished(window, 0, ++*count);
        g_autofree char *expected = g_strdup_printf("1 ['%u'] True\n", 2 * i + 1);
        g_assert_cmpstr(preview(window, 0), ==, expected);
        g_assert_null(w->panels);
        g_assert_cmpuint(g_hash_table_size(w->models), ==, 3);
        run_text(window, 0, "display(panel, panel)");
        m7_finished(window, 0, ++*count);
        g_assert_cmpstr(widget_text(window, 0), ==, text);
        gtk_range_set_value(widget_scale(window, 0, "Stopped", 1), 0);
        wait_widgets(window);
        widget_scale(window, 0, "Ready", 0);
    }
    run_text(window, 0, "w.Widget.close_all()\nprint(events == [1,0] * 5)");
    m7_finished(window, 0, ++*count);
    g_assert_cmpstr(preview(window, 0), ==, "True\n");
    registry(w, "After interrupts");
}

/* Run the same cell again without an intervening Clear. Kernel comms
 * survive the view, unless the producer explicitly closes them. */
static void rerun_panels(IocWindow *window, guint *count)
{
    IocWidgets *w = window->widgets;
    g_autofree char *oldest = g_strdup(g_queue_peek_head(&w->retired));
    g_assert_nonnull(oldest);
    for (guint batch = 0; batch < 4; batch++) {
        gtk_text_buffer_set_text(buffer(window, 0), "w.Widget.close_all()\nshow_panel()", -1);
        for (guint i = 0; i < 64; i++) {
            m7_run(window, 0, ++*count);
            g_assert_cmpuint(g_hash_table_size(w->models), ==, NODES);
            g_assert_cmpuint(w->views, ==, VIEWS * NODES);
            edit(window, 0);
            wait_widgets(window);
            for (guint j = 0; j < VIEWS; j++) {
                GtkWidget *slot = output_at(window, 0, j);
                g_assert_nonnull(widget_part(slot, GTK_TYPE_LABEL, results[1]));
            }
        }
        run_text(window, 0, "w.Widget.close_all()\ngc.collect()\nprint(len(times))");
        m7_finished(window, 0, ++*count);
        g_assert_cmpstr(preview(window, 0), ==, "1\n");
        g_assert_null(w->panels);
        g_assert_cmpuint(g_hash_table_size(w->models), ==, 0);
        g_assert_cmpuint(w->retained, ==, 0);
        g_assert_cmpuint(w->retired.length, <=, MAX_RETIRED);
        g_assert_cmpuint(g_hash_table_size(w->seen), ==, w->retired.length);
        registry(w, "Closed");
        memory("Closed");
    }
    g_assert_cmpuint(w->retired.length, ==, MAX_RETIRED);
    g_assert_false(g_hash_table_contains(w->seen, oldest));
    gtk_text_buffer_set_text(buffer(window, 0), "show_panel()", -1);
    for (guint i = 1; i <= 32; i++) {
        m7_run(window, 0, ++*count);
        g_assert_cmpuint(g_hash_table_size(w->models), ==, i * NODES);
        g_assert_cmpuint(w->views, ==, VIEWS * NODES);
    }
    registry(w, "Without close");
    run_text(window, 0, "w.Widget.close_all()\ngc.collect()");
    m7_finished(window, 0, ++*count);
    g_assert_cmpuint(g_hash_table_size(w->models), ==, 0);
    g_assert_cmpuint(w->retained, ==, 0);
    registry(w, "Released");
}

static void repeated(void)
{
    IocWindow *window = with_kernel();
    gtk_text_buffer_set_text(buffer(window, 0), setup, -1);
    guint count = 1;
    m7_run(window, 0, count);
    interrupt_capture(window, &count);
    rerun_panels(window, &count);
    interrupt_capture(window, &count);
    g_test_message("Final execution count: %u", count);
    m7_stop(window);
}

int main(int argc, char **argv)
{
    kernel = g_getenv("IOC_LIVE_KERNEL");
    const char *backend = g_getenv("GDK_BACKEND");
    wayland = !g_strcmp0(backend, "wayland") && !g_strcmp0(g_getenv("WAYLAND_DISPLAY"), "benchmark");
    gboolean repeat = argc == 2 && !strcmp(argv[1], "--repeat");
    if ((argc != 1 && !repeat) || g_strcmp0(kernel, "python3") || (!wayland && g_strcmp0(backend, "broadway"))) {
        g_printerr("Use a trusted python3 kernel with ipywidgets on a private display:\n"
                   "  python3 -B tests/broadway.py --live python3 %s [--repeat]\n", argv[0]);
        return 2;
    }
    /* Standalone measurement, not a TAP pass. Leave Broadway's fatal-criticals
     * and stderr intact, including its viewerless frame timing warnings. */
    g_autoptr(AdwApplication) application = adw_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    app = GTK_APPLICATION(application);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    if (repeat)
        repeated();
    else
        lifetime();
    return 0;
}
