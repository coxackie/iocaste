#include "window.h"
#include "cell-menu.h"
#include "commands.h"
#include "quick-bar.h"
#include "widgets.h"
#include "recovery.h"
#include "storage.h"
#include "find.h"
#include "outline.h"
#include "interaction.h"
#include "navigation.h"
#include "presentation.h"
#include "report-ui.h"
#include "slide-settings.h"

#include <string.h>

G_DEFINE_FINAL_TYPE(IocWindow, ioc_window, ADW_TYPE_APPLICATION_WINDOW)

/* Rows without a key start a section. Local keys belong to the focused
 * widget; listing them here must not install a window-wide binding. */
static const struct { const char *action, *key, *title, *hint; } keys[] = {
    { .title = "Navigation" },
    { "win.outline", "<Control><Shift>o", "Notebook Outline", NULL },
    { "win.go-cell", "<Control>g", "Go to Cell by Number", "Alt+A adds a cell, Alt+R removes it, Alt+T adds a range." },
    { "win.go-back", "<Alt>Left", "Back to Previous Location", NULL },
    { "win.reading", "<Control><Shift>r", "Toggle Reading Mode", NULL },
    { "win.present", "F5", "Present from Start", "Use slide markers or, if none, Markdown headings. Press Ctrl+? during a presentation for help." },
    { "win.present-here", "<Shift>F5", "Present from Current Cell", NULL },
    { "win.zoom-in", "<Control>plus", "Zoom In", "Or Ctrl+=. Ctrl+scroll in either side margin zooms the notebook." },
    { "win.zoom-out", "<Control>minus", "Zoom Out", NULL },
    { "win.zoom-reset", "<Control>0", "Reset Zoom", NULL },
    { "win.previous", "<Alt>Up", "Previous Cell", NULL },
    { "win.next", "<Alt>Down", "Next Cell", NULL },
    { NULL, "F6", "Switch Between Notebook and Toolbar", NULL },
    { NULL, "<Control>Tab", "Leave the Editor Without Indenting", NULL },
    { .title = "Search" },
    { "win.commands", "<Control><Shift>p", "Search Commands", NULL },
    { "win.find", "<Control>f", "Find in Notebook", "Turn on Outputs to include saved result text." },
    { "win.replace", "<Control>h", "Replace in Sources", NULL },
    { "win.find-next", "F3", "Next Match", NULL },
    { "win.find-previous", "<Shift>F3", "Previous Match", NULL },
    { .title = "Selecting and Moving Cells" },
    { "win.extend-up", "<Alt><Shift>Up", "Extend Selection Up", "Replace the selection with one range. Use Ctrl+G to add a range instead." },
    { "win.extend-down", "<Alt><Shift>Down", "Extend Selection Down", "Like Shift-click, this selects one range from the starting cell." },
    { NULL, "Escape", "Return to a Single Cell", "Ctrl-click toggles individual cells. Ctrl+Shift-click adds a range." },
    { "win.move-up", "<Control><Alt>Up", "Move Cells Up", NULL },
    { "win.move-down", "<Control><Alt>Down", "Move Cells Down", NULL },
    { .title = "Editing Cells" },
    { "win.cell-actions", "<Control>F10", "Cell Actions (Context Menu)", "Or right-click either margin beside a cell. Shift+F10 opens the editor menu in source text." },
    { "win.insert::code", "<Control><Alt>c", "Insert Code Cell Below", NULL },
    { "win.insert::markdown", "<Control><Alt>m", "Insert Markdown Cell Below", NULL },
    { "win.insert::raw", "<Control><Alt>r", "Insert Raw Cell Below", NULL },
    { "win.copy-cells", "<Control><Shift>c", "Copy Cells", NULL },
    { "win.cut-cells", "<Control><Shift>x", "Cut Cells", NULL },
    { "win.paste-cells", "<Control><Shift>v", "Paste Cells Below", NULL },
    { "win.duplicate", "<Control><Shift>d", "Duplicate Cells", NULL },
    { "win.undo-cells", "<Control><Alt>z", "Undo Cell Operation", "Use Ctrl+Z inside an editor to undo typing." },
    { "win.redo-cells", "<Control><Alt><Shift>z", "Redo Cell Operation", NULL },
    { .title = "Running and Previewing" },
    { "win.run", "<Control>Return", "Run or Preview Active Cell", "Keep the selection but act on the active cell only." },
    { "win.run-selected", "<Control><Shift>Return", "Run Selected Cells", "Run selected nonblank code cells in notebook order, skipping gaps." },
    { "win.run-next", "<Shift>Return", "Run or Preview and Advance", NULL },
    { "win.run-insert", "<Alt>Return", "Run or Preview and Insert Below", NULL },
    { NULL, "Return", "Edit a Markdown Preview", NULL },
    { .title = "Window" },
    { "win.new", "<Control>n", "New Notebook", NULL },
    { "win.open", "<Control>o", "Open Notebook", NULL },
    { "win.save", "<Control>s", "Save", NULL },
    { "win.save-as", "<Control><Shift>s", "Save As", NULL },
    { "win.close", "<Control>w", "Close Window", NULL },
    { NULL, "F10", "Main Menu", NULL },
    { "win.shortcuts", "<Control>question", "Keyboard Shortcuts", NULL },
};

static void shortcuts(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    AdwDialog *dialog = adw_shortcuts_dialog_new();
    AdwShortcutsSection *section = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (!keys[i].key) {
            section = adw_shortcuts_section_new(keys[i].title);
            adw_shortcuts_dialog_add(ADW_SHORTCUTS_DIALOG(dialog), section);
            continue;
        }
        AdwShortcutsItem *item = adw_shortcuts_item_new(keys[i].title, keys[i].key);
        if (keys[i].hint)
            adw_shortcuts_item_set_subtitle(item, keys[i].hint);
        adw_shortcuts_section_add(section, item);
    }
    adw_shortcuts_dialog_add(ADW_SHORTCUTS_DIALOG(dialog), ioc_assist_shortcuts());
    adw_shortcuts_dialog_add(ADW_SHORTCUTS_DIALOG(dialog), ioc_slides_shortcuts());
    adw_dialog_present(dialog, GTK_WIDGET(data));
}

static void about(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    AdwDialog *dialog = adw_about_dialog_new_from_appdata(
        "/io/github/coxackie/Iocaste/io.github.coxackie.Iocaste.metainfo.xml", NULL);
    AdwAboutDialog *info = ADW_ABOUT_DIALOG(dialog);
    adw_about_dialog_set_version(info, IOC_VERSION);
    adw_about_dialog_set_comments(info, "Edit Jupyter notebooks and run code with local kernels.");
    adw_about_dialog_set_copyright(info, "© 2026 Iocaste contributors");
    g_autoptr(GBytes) notice = g_resources_lookup_data("/io/github/coxackie/Iocaste/bakoma/LICENSE_BAKOMA",
                                                       G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
    g_autofree char *license = g_markup_escape_text(g_bytes_get_data(notice, NULL), g_bytes_get_size(notice));
    adw_about_dialog_add_legal_section(info, "BaKoMa Computer Modern fonts", NULL,
                                       GTK_LICENSE_CUSTOM, g_strstrip(license));
    adw_dialog_present(dialog, GTK_WIDGET(data));
}

void ioc_window_setup(GtkApplication *app)
{
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (!keys[i].action)
            continue;
        const char *accels[] = { keys[i].key, NULL, NULL, NULL };
        if (g_str_equal(keys[i].action, "win.zoom-in")) {
            accels[1] = "<Control>equal";
            accels[2] = "<Control>KP_Add";
        } else if (g_str_equal(keys[i].action, "win.zoom-out"))
            accels[1] = "<Control>KP_Subtract";
        else if (g_str_equal(keys[i].action, "win.zoom-reset"))
            accels[1] = "<Control>KP_0";
        gtk_application_set_accels_for_action(app, keys[i].action, accels);
    }
    g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        ".notebook-cell { border-radius: 8px; }"
        "button.slide-marker { min-width: 26px; min-height: 26px; padding: 0; margin-top: 4px; }"
        ".slide-marker.slide ~ .notebook-cell { border-top: 3px solid var(--accent-color); }"
        ".slide-marker.subslide ~ .notebook-cell { border-top: 2px solid alpha(var(--accent-color), 0.65); }"
        ".slide-marker.fragment ~ .notebook-cell { border-top: 1px dashed var(--accent-color); }"
        ".slide-marker.notes ~ .notebook-cell { background-color: alpha(var(--accent-bg-color), 0.07); }"
        ".slide-marker.skip ~ .notebook-cell { background-color: alpha(currentColor, 0.05); }"
        ".notebook-cell.selected:dir(ltr) { box-shadow: -4px 0 var(--accent-color); }"
        ".notebook-cell.selected:dir(rtl) { box-shadow: 4px 0 var(--accent-color); }"
        ".notebook-cell.selected:not(.active-cell) { background: color-mix(in srgb, var(--accent-bg-color) 10%, var(--card-bg-color)); }"
        ".notebook-cell.active-cell .input-rail { color: var(--accent-color); }"
        ".notebook-cell .cell-run { min-width: 24px; min-height: 24px; padding: 0; margin: 4px 0 0 4px; }"
        ".cell-quick-bar { border-radius: 9px; }"
        ".cell-quick-bar button { font-size: 0.90em; min-width: 26px; min-height: 26px; padding: 0 3px; }"
        ".cell-quick-bar button.text-button { padding: 0 8px; }"
        ".cell-quick-bar separator { margin: 4px 2px; }"
        ".cell-quick-bar button.cell-delete:hover:not(:disabled) { color: var(--destructive-color); }"
        ".notebook-cell textview, .notebook-cell textview text { background-color: transparent; }"
        ".notebook-cell .cell-input:focus-visible, .markdown-preview:focus-visible {"
        "  outline: 2px solid var(--accent-color); outline-offset: -2px; border-radius: 6px; }"
        ".notebook-cell picture:focus-visible, .notebook-cell glarea:focus-visible, .slide-plot:focus-within {"
        "  outline: 2px solid var(--accent-color); outline-offset: 2px; }"
        ".notebook-cell .source-row { background: alpha(currentColor, 0.045); }"
        ".notebook-cell .cell-rail { min-width: 36px; padding-top: 9px; font-weight: 600;"
        "                            color: alpha(currentColor, 0.82); }"
        ".notebook-cell .output-rail { min-width: 64px; }"
        ".notebook-title label { padding: 0; }"
        ".notebook-title .subtitle { opacity: 0.82; }"
        "button.zoom-reset { min-width: 3em; padding: 0; font-variant-numeric: tabular-nums; }"
        ".notebook-cell .cell-state { padding: 6px 12px; }"
        ".notebook-cell .result-row { border-top: 1px solid var(--border-color); }"
        ".notebook-cell .output, .notebook-cell .read-only { padding: 9px 12px; }"
        ".preview-grip { padding: 10px 24px; }"
        ".preview-grip > separator { min-width: 64px; min-height: 4px; border-radius: 2px;"
        "                            background: alpha(currentColor, 0.38); }"
        ".preview-grip:hover > separator { background: var(--accent-color); }"
        ".markdown-preview { padding: 8px 12px; }"
        ".math-dark { filter: invert(1); }"
        ".markdown-code { font-family: monospace; background: alpha(currentColor, 0.055);"
        "                 padding: 10px; border-radius: 6px; }"
        ".markdown-quote { border-left: 3px solid alpha(currentColor, 0.25); padding-left: 12px; }"
        ".markdown-table-cell { padding: 5px 8px; border-bottom: 1px solid alpha(currentColor, 0.15); }"
        ".markdown-table-cell.heading { background: alpha(currentColor, 0.055); }"
        ".slide-content { padding: 24px 32px; }"
        ".slide-black, .slide-white { border-radius: 0; outline: none; box-shadow: none; transition: none; }"
        ".slide-black { background: black; } .slide-white { background: white; }"
        ".cell-actions button.text-button { padding: 0 8px; }"
        ".cell-toolbar { padding: 2px 10px 6px; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

void ioc_window_enable(IocWindow *self, const char *name, gboolean enabled)
{
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(self), name);
    g_simple_action_set_enabled(G_SIMPLE_ACTION(action), enabled);
}

gboolean ioc_window_needs_save(IocWindow *self)
{
    return self->recovered || self->backing_conflict || ioc_notebook_uncertain(self->book) ||
           ioc_notebook_is_dirty(self->book);
}

static gboolean running(IocWindow *self)
{
    return (self->phase != IOC_OFF && self->phase != IOC_IDLE) || ioc_widgets_busy(self->widgets);
}

static void begin_close(IocWindow *self, IocClose decision);

static void update_toolbar(IocWindow *self);

static void zoom_actions(IocWindow *self, gboolean ready)
{
    ioc_window_enable(self, "zoom-in", ready && self->zoom < 200);
    ioc_window_enable(self, "zoom-out", ready && self->zoom > 50);
    ioc_window_enable(self, "zoom-reset", ready);
}

static void zoom(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    const char *name = g_action_get_name(G_ACTION(action));
    guint percent = g_str_equal(name, "zoom-in") ? self->zoom + 10 :
                    g_str_equal(name, "zoom-out") ? self->zoom - 10 : 100;
    if (self->zoom == percent)
        return;
    ioc_editor_anchor_page(self);
    self->zoom = percent;
    ioc_quick_bar_layout(self);
    ioc_page_set_zoom(self->page, percent);
    zoom_actions(self, TRUE);
    char label[16];
    g_snprintf(label, sizeof label, "%u%%", percent);
    gtk_button_set_label(self->zoom_reset, label);
    gtk_accessible_announce(GTK_ACCESSIBLE(self->scroll), label, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
}

void ioc_window_update(IocWindow *self)
{
    gboolean ready = !self->busy && !self->picker && !self->closing &&
                     !adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self));
    ioc_outline_update(self, ready);
    ioc_find_update(self, ready);
    ioc_structure_update(self, ready);
    GtkWidget *card = self->selected < self->rows->len ? g_ptr_array_index(self->rows, self->selected) : NULL;
    GtkWidget *output = card ? g_object_get_data(G_OBJECT(card), "output") : NULL;
    ioc_window_enable(self, "toggle-outputs", ready && output && gtk_bitset_get_size(self->selection) == 1 &&
                      gtk_widget_get_visible(output));
    ioc_window_enable(self, "go-cell", ready && self->rows->len);
    ioc_window_enable(self, "go-back", ready && self->back.length);
    ioc_window_enable(self, "go-edit", ready && self->last_edit && self->last_edit != card);
    ioc_window_enable(self, "line-numbers", ready);
    ioc_window_enable(self, "cell-numbers", ready && !self->reading);
    zoom_actions(self, ready);
    gboolean can_export = ready && self->book && !g_object_get_data(G_OBJECT(self), "ioc-report-export");
    ioc_window_enable(self, "export-report", can_export);
    ioc_window_enable(self, "export-slides", can_export && self->rows->len);
    ioc_window_enable(self, "export-html", can_export);
    ioc_window_enable(self, "export-html-no-code", can_export);
    ioc_window_enable(self, "reading", ready);
    ioc_window_enable(self, "present", ready && self->rows->len);
    ioc_window_enable(self, "present-here", ready && card);
    ioc_window_enable(self, "present-headings", ready && self->rows->len);
    ioc_window_enable(self, "slide-markers", ready && !self->reading);
    ioc_window_enable(self, "shortcuts", ready);
    ioc_window_enable(self, "about", ready);
    ioc_window_enable(self, "toggle-source", ready && self->reading && self->rows->len);
    ioc_window_enable(self, "save", ready);
    ioc_window_enable(self, "save-as", ready);
    ioc_window_enable(self, "drafts", ready && self->recovery && !self->recovered);
    ioc_window_enable(self, "open", ready);
    ioc_window_enable(self, "close", ready);
    ioc_execution_update(self, ready);
    ioc_interaction_update(self, ready);
    ioc_presentation_update(self, ready);
    ioc_commands_update(self, ready);
    update_toolbar(self);
    ioc_quick_bar_update(self, ready);
    gtk_widget_set_sensitive(self->scroll, !self->busy && !self->closing);
    gboolean spinning = self->busy || self->build_source || ioc_widgets_busy(self->widgets) || self->phase == IOC_SYNC;
    gtk_widget_set_visible(GTK_WIDGET(self->spinner), spinning);
    gtk_spinner_set_spinning(self->spinner, spinning);
    if (self->busy)
        return;
    gboolean dirty = ioc_window_needs_save(self);
    ioc_recovery_update(self, dirty);
    const char *path = ioc_notebook_path(self->book);
    g_autofree char *base = path ? g_filename_display_basename(path) :
                            g_strdup(self->recovered ? "Recovered Notebook" : "Untitled Notebook");
    const char *prefix = self->backing_conflict == IOC_BACKING_UNVERIFIED ? "• Original not verified — " :
                         self->backing_conflict ? "• Original changed or missing — " : dirty ? "• " : "";
    g_autofree char *title = g_strconcat(prefix, base, NULL);
    gtk_window_set_title(GTK_WINDOW(self), title);
    adw_window_title_set_title(self->title, title);

    guint total = ioc_notebook_count(self->book);
    guint first, end;
    ioc_editor_selection(self, &first, &end);
    guint n = gtk_bitset_get_size(self->selection);
    g_autofree char *position = n != end - first ? g_strdup_printf("%u of %u selected", n, total) :
                                n > 1 ? g_strdup_printf("Cells %u–%u of %u", first + 1, end, total) :
                                total ? g_strdup_printf("Cell %u of %u", self->selected + 1, total) : g_strdup("No cells");
    if (end > first + 1 && g_strcmp0(gtk_label_get_text(self->position), position))
        gtk_accessible_announce(GTK_ACCESSIBLE(self->position), position, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
    gtk_label_set_text(self->position, position);
    gtk_widget_set_visible(self->empty, !total);
}

void ioc_window_error(IocWindow *self, const char *heading, const char *body)
{
    AdwDialog *dialog = adw_alert_dialog_new(heading, body);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "_Close");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "close");
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

typedef struct {
    char *path;
    IocNotebook *save;
    gboolean running;
} FileJob;

static void job_free(gpointer data)
{
    FileJob *job = data;
    g_free(job->path);
    ioc_notebook_free(job->save);
    g_free(job);
}

static void file_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;
    FileJob *job = data;
    GError *error = NULL;
    if (job->save) {
        gboolean ok = job->path ? ioc_notebook_save_as(job->save, job->path, &error)
                                : ioc_notebook_save(job->save, &error);
        if (ok) {
            g_task_return_boolean(task, TRUE);
            return;
        }
    } else {
        IocNotebook *book = ioc_notebook_open(job->path, &error);
        if (book) {
            g_task_return_pointer(task, book, (GDestroyNotify)ioc_notebook_free);
            return;
        }
    }
    g_task_return_error(task, error);
}

static void file_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    IocWindow *self = IOC_WINDOW(source);
    GTask *task = G_TASK(result);
    FileJob *job = g_task_get_task_data(task);
    gboolean close = self->close_after_save;
    self->close_after_save = FALSE;
    self->busy = FALSE;
    g_autoptr(GError) error = NULL;
    if (job->save) {
        gboolean saved = g_task_propagate_boolean(task, &error);
        IocBacking conflict = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) ? IOC_BACKING_CHANGED :
                              g_error_matches(error, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED) ? IOC_BACKING_UNVERIFIED :
                              IOC_BACKING_OK;
        if (saved || ioc_notebook_uncertain(job->save)) {
            if (ioc_notebook_rebase(self->book, job->save)) {
                self->recovered = FALSE;
                self->backing_conflict = conflict;
            } else {
                saved = FALSE;
                if (!error)
                    g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                        "The saved copy no longer matches the open document. Use Save As.");
            }
        } else if (!job->path && conflict) {
            self->backing_conflict = conflict;
        }
        /* Rebase the exact published revision before replaying a pending paste. */
        ioc_editor_flush(self);
        if (saved) {
            gboolean dirty = ioc_window_needs_save(self);
            if (close && !dirty) {
                begin_close(self, IOC_CLOSE_CLEAN);
                return;
            }
            const char *message = dirty ? "Notebook saved. Newer changes are still unsaved." :
                                  job->running ? "Saved without unfinished results" : "Notebook saved";
            adw_toast_overlay_add_toast(self->overlay, adw_toast_new(message));
        }
    } else {
        IocNotebook *book = g_task_propagate_pointer(task, &error);
        ioc_editor_flush(self);
        if (book) {
            /* A clipboard request can complete during Open, even on failure. */
            if (ioc_window_needs_save(self)) {
                ioc_window_new_for_book(gtk_window_get_application(GTK_WINDOW(self)), book);
            } else {
                ioc_editor_reset(self, book);
                gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll)), 0);
            }
        }
    }
    ioc_window_update(self);
    ioc_editor_refocus(self);
    if (error)
        ioc_window_error(self, job->save ? "Could Not Save Notebook" : "Could Not Open Notebook", error->message);
}

static void run_job(IocWindow *self, const char *path, gboolean save)
{
    g_return_if_fail(!self->busy);
    FileJob *job = g_new0(FileJob, 1);
    job->path = g_strdup(path);
    ioc_editor_flush(self);
    job->save = save ? ioc_notebook_snapshot(self->book) : NULL;
    job->running = save && running(self);
    self->busy = TRUE;
    ioc_window_update(self);
    g_autoptr(GTask) task = g_task_new(self, NULL, file_finished, NULL);
    g_task_set_task_data(task, job, job_free);
    g_task_run_in_thread(task, file_worker);
}

static void open_file(IocWindow *self, GFile *file)
{
    g_autofree char *path = g_file_get_path(file);
    if (!path) {
        ioc_window_error(self, "Cannot Open Notebook", "Choose a local file.");
        return;
    }
    run_job(self, path, FALSE);
}

void ioc_window_save(IocWindow *self, const char *destination)
{
    if (!self->closing && !self->busy && !self->picker)
        run_job(self, destination, TRUE);
}

static void chosen(IocWindow *self, GFile *file, GError *error, gboolean save)
{
    self->picker = FALSE;
    ioc_window_update(self);
    if (!file) {
        self->close_after_save = FALSE;
        if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
            !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            ioc_window_error(self, "File Selection Failed", error->message);
        return;
    }
    if (save) {
        g_autofree char *path = g_file_get_path(file);
        if (!path) {
            self->close_after_save = FALSE;
            ioc_window_error(self, "Cannot Save Notebook", "Choose a local destination.");
            return;
        }
        ioc_window_save(self, path);
    } else if (self->phase == IOC_OFF && !ioc_notebook_path(self->book) &&
               !ioc_window_needs_save(self) && ioc_recovery_can_reuse(self)) {
        open_file(self, file);
    } else {
        ioc_window_new(gtk_window_get_application(GTK_WINDOW(self)), file);
    }
}

static void open_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(IocWindow) self = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    chosen(self, file, error, FALSE);
}

static void save_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(IocWindow) self = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    chosen(self, file, error, TRUE);
}

static void choose_file(IocWindow *self, gboolean save)
{
    self->picker = TRUE;
    ioc_window_update(self);
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Jupyter notebooks");
    gtk_file_filter_add_suffix(filter, "ipynb");
    g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    const char *path = ioc_notebook_path(self->book);
    g_autofree char *dir = path ? g_path_get_dirname(path) : g_get_current_dir();
    g_autoptr(GFile) folder = g_file_new_for_path(dir);
    gtk_file_dialog_set_initial_folder(dialog, folder);
    if (save) {
        gtk_file_dialog_set_title(dialog, "Save Notebook to a New File");
        g_autofree char *base = path ? g_filename_display_basename(path) : NULL;
        if (base && g_str_has_suffix(base, ".ipynb"))
            base[strlen(base) - strlen(".ipynb")] = '\0';
        g_autofree char *name = base ? g_strconcat(base, " Copy.ipynb", NULL) : g_strdup("Untitled.ipynb");
        gtk_file_dialog_set_initial_name(dialog, name);
        gtk_file_dialog_save(dialog, GTK_WINDOW(self), NULL, save_chosen, g_object_ref(self));
    } else {
        gtk_file_dialog_set_title(dialog, "Open Notebook");
        gtk_file_dialog_open(dialog, GTK_WINDOW(self), NULL, open_chosen, g_object_ref(self));
    }
}

static void save_current(IocWindow *self)
{
    if (ioc_notebook_path(self->book) && !(self->close_after_save && self->backing_conflict))
        ioc_window_save(self, NULL);
    else
        choose_file(self, TRUE);
}

void ioc_window_finish_close(IocWindow *self)
{
    IocClose decision = self->closing;
    ioc_editor_flush(self);
    if (decision == IOC_CLOSE_SAVE) {
        self->closing = IOC_NO_CLOSE;
        self->close_after_save = TRUE;
        save_current(self);
    } else if (ioc_window_needs_save(self) && (decision == IOC_CLOSE_CLEAN ||
               self->close_revision != ioc_notebook_revision(self->book))) {
        self->closing = IOC_NO_CLOSE;
        ioc_window_update(self);
        gtk_window_close(GTK_WINDOW(self));
    } else if (ioc_recovery_drain(self)) {
        gtk_window_destroy(GTK_WINDOW(self));
    } else {
        ioc_window_update(self);
    }
}

static void begin_close(IocWindow *self, IocClose decision)
{
    self->closing = decision;
    self->close_revision = ioc_notebook_revision(self->book);
    if (self->phase == IOC_OFF)
        ioc_window_finish_close(self);
    else
        ioc_execution_stop(self, FALSE);
}

static void close_response(AdwAlertDialog *dialog, const char *response, IocWindow *self)
{
    (void)dialog;
    if (g_str_equal(response, "discard") && self->close_revision != ioc_notebook_revision(self->book)) {
        gtk_window_close(GTK_WINDOW(self));
        return;
    }
    if (g_str_equal(response, "discard"))
        begin_close(self, IOC_CLOSE_DISCARD);
    else if (g_str_equal(response, "save"))
        begin_close(self, IOC_CLOSE_SAVE);
}

static gboolean request_close(GtkWindow *window)
{
    IocWindow *self = IOC_WINDOW(window);
    /* The modal picker owns cancellation. Cancelling from the parent while
     * GTK 4.24 is setting up the portal can race the outstanding DBus reply. */
    if (self->busy || self->closing || self->picker)
        return TRUE;
    AdwDialog *visible = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(self));
    if (visible) {
        adw_dialog_close(visible);
        return TRUE;
    }
    ioc_editor_flush(self);
    gboolean dirty = ioc_window_needs_save(self);
    if (!dirty && !running(self)) {
        begin_close(self, IOC_CLOSE_CLEAN);
        return TRUE;
    }
    self->close_revision = ioc_notebook_revision(self->book);
    const char *body = running(self) ? "Closing stops the kernel. Unfinished results and queued work will be lost." :
                       self->backing_conflict == IOC_BACKING_UNVERIFIED ? "The original could not be verified. Discarding will lose this copy." :
                       self->backing_conflict ? "The original changed or is missing. Discarding will lose this copy." :
                       "Unsaved changes to this notebook will be lost.";
    const char *heading = self->backing_conflict ? "Save a Copy?" : dirty ? "Save Changes?" : "Stop Running Work?";
    AdwDialog *dialog = adw_alert_dialog_new(heading, body);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", "discard", dirty ? "_Discard" : "_Stop and Close", NULL);
    if (dirty)
        adw_alert_dialog_add_response(alert, "save", self->backing_conflict ? "_Save As…" : "_Save");
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, dirty ? "save" : "cancel");
    adw_alert_dialog_set_response_appearance(alert, "discard", ADW_RESPONSE_DESTRUCTIVE);
    if (dirty)
        adw_alert_dialog_set_response_appearance(alert, "save", ADW_RESPONSE_SUGGESTED);
    g_signal_connect_object(dialog, "response", G_CALLBACK(close_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
    return TRUE;
}

static void file_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "new"))
        ioc_window_new(gtk_window_get_application(GTK_WINDOW(self)), NULL);
    else if (g_str_equal(name, "close"))
        gtk_window_close(GTK_WINDOW(self));
    else if (g_str_equal(name, "save"))
        save_current(self);
    else
        choose_file(self, g_str_equal(name, "save-as"));
}

static GtkWidget *button(const char *icon, const char *tip, const char *action)
{
    GtkWidget *widget = gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(widget, tip);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(widget), action);
    return widget;
}

static void status_clicked(GtkGestureClick *gesture, int presses, double x, double y, IocWindow *self)
{
    (void)gesture;
    (void)x;
    (void)y;
    if (presses == 1)
        g_action_group_activate_action(G_ACTION_GROUP(self), "go-running", NULL);
}

static GtkWidget *header_start(IocWindow *self)
{
    GtkBox *row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_box_append(row, button("document-open-symbolic", "Open Notebook (Ctrl+O)", "win.open"));
    gtk_box_append(row, ioc_outline_setup(self));
    GtkWidget *reset = gtk_button_new_with_label("100%");
    self->zoom_reset = GTK_BUTTON(reset);
    gtk_widget_set_tooltip_text(reset, "Reset Zoom (Ctrl+0)");
    gtk_accessible_update_property(GTK_ACCESSIBLE(reset), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "Reset Zoom", -1);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(reset), "win.zoom-reset");
    gtk_widget_add_css_class(reset, "zoom-reset");
    gtk_box_append(row, button("zoom-out-symbolic", "Zoom Out (Ctrl+−)", "win.zoom-out"));
    gtk_box_append(row, reset);
    gtk_box_append(row, button("zoom-in-symbolic", "Zoom In (Ctrl++)", "win.zoom-in"));
    for (GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(row)); child; child = gtk_widget_get_next_sibling(child))
        gtk_widget_add_css_class(child, "flat");
    return GTK_WIDGET(row);
}

static GtkWidget *header(IocWindow *self)
{
    AdwHeaderBar *bar = ADW_HEADER_BAR(adw_header_bar_new());
    self->title = ADW_WINDOW_TITLE(adw_window_title_new("Iocaste", NULL));
    gtk_widget_add_css_class(GTK_WIDGET(self->title), "notebook-title");
    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect_object(click, "released", G_CALLBACK(status_clicked), self, 0);
    gtk_widget_add_controller(GTK_WIDGET(self->title), GTK_EVENT_CONTROLLER(click));
    adw_header_bar_set_title_widget(bar, GTK_WIDGET(self->title));
    adw_header_bar_pack_start(bar, header_start(self));

    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append(menu, "_New Notebook", "win.new");
    g_menu_append(menu, "_Open…", "win.open");
    g_menu_append(menu, "_Save", "win.save");
    g_menu_append(menu, "Save _As…", "win.save-as");
    g_menu_append(menu, "_Export Report…", "win.export-report");
    g_menu_append(menu, "Keep _Recovery Drafts", "win.drafts");
    g_autoptr(GMenu) search = g_menu_new();
    g_menu_append(search, "_Find in Notebook…", "win.find");
    g_menu_append(search, "_Replace…", "win.replace");
    g_menu_append(search, "Notebook _Outline…", "win.outline");
    g_autoptr(GMenu) go = g_menu_new();
    g_menu_append(go, "Go to _Cell…", "win.go-cell");
    g_menu_append(go, "_Back", "win.go-back");
    g_menu_append(go, "Last _Edit", "win.go-edit");
    g_menu_append(go, "_Running or Queued Cell", "win.go-running");
    g_menu_append(go, "Last _Failed Cell", "win.go-failed");
    g_menu_append_submenu(search, "_Navigate", G_MENU_MODEL(go));
    g_menu_append(search, "Show Cell Numbers", "win.cell-numbers");
    g_menu_append(search, "Code _Line Numbers", "win.line-numbers");
    g_menu_append(search, "Reading _Mode", "win.reading");
    g_autoptr(GMenu) slides = g_menu_new();
    g_menu_append(slides, "From _Start", "win.present");
    g_menu_append(slides, "From _Current Cell", "win.present-here");
    g_menu_append(slides, "Present by _Headings", "win.present-headings");
    g_menu_append(slides, "_Export Slides as PDF…", "win.export-slides");
    g_menu_append(slides, "Show Presentation _Markers", "win.slide-markers");
    g_menu_append_submenu(search, "_Presentation", G_MENU_MODEL(slides));

    g_menu_append_section(menu, NULL, G_MENU_MODEL(search));
    ioc_assist_setup(self, menu);

    g_menu_append(menu, "Search Co_mmands…", "win.commands");
    g_menu_append(menu, "_Keyboard Shortcuts", "win.shortcuts");
    g_menu_append(menu, "A_bout Iocaste", "win.about");
    g_menu_append(menu, "_Close Window", "win.close");
    GtkWidget *options = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(options), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(options), G_MENU_MODEL(menu));

    gtk_menu_button_set_primary(GTK_MENU_BUTTON(options), TRUE);
    gtk_widget_set_tooltip_text(options, "Main Menu (F10)");
    GtkBox *end = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    self->spinner = GTK_SPINNER(gtk_spinner_new());
    gtk_box_append(end, GTK_WIDGET(self->spinner));
    gtk_box_append(end, button("document-save-symbolic", "Save Notebook (Ctrl+S)", "win.save"));
    gtk_box_append(end, options);
    adw_header_bar_pack_end(bar, GTK_WIDGET(end));
    return GTK_WIDGET(bar);
}

static GtkWidget *menu_button(const char *name, GMenu *menu)
{
    GtkWidget *widget = gtk_menu_button_new();
    gtk_widget_set_tooltip_text(widget, name);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    if (menu)
        gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(widget), G_MENU_MODEL(menu));
    return widget;
}

/* The menu must remain reachable even when the primary action is disabled. */
static void split(GtkBox *bar, GtkWidget *primary, GtkWidget *menu)
{
    GtkBox *pair = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_widget_add_css_class(GTK_WIDGET(pair), "linked");
    gtk_box_append(pair, primary);
    gtk_box_append(pair, menu);
    gtk_box_append(bar, GTK_WIDGET(pair));
}

static void update_toolbar(IocWindow *self)
{
    GtkWidget *title = GTK_WIDGET(self->title);
    gboolean jump = g_action_group_get_action_enabled(G_ACTION_GROUP(self), "go-running");
    if (jump != gtk_widget_get_has_tooltip(title)) {
        gtk_widget_set_cursor_from_name(title, jump ? "pointer" : NULL);
        gtk_widget_set_tooltip_text(title, jump ? "Go to Running or Queued Cell" : NULL);
    }
    if (!self->busy && self->announced_phase != self->phase) {
        self->announced_phase = self->phase;
        if (self->phase == IOC_IDLE || self->phase == IOC_OFF)
            gtk_accessible_announce(GTK_ACCESSIBLE(self->title), adw_window_title_get_subtitle(self->title),
                                    GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_LOW);
    }
    gtk_widget_set_visible(self->exit_reading, self->reading);
    gtk_widget_set_visible(self->insert_group, !self->reading);
    gtk_widget_set_visible(gtk_widget_get_parent(self->run_button), !self->reading);
    gtk_widget_set_visible(self->interrupt, !self->reading || self->phase != IOC_OFF);
    gtk_widget_set_visible(self->kernel_button, !self->reading || self->phase != IOC_OFF);
    GMenuModel *actions = G_MENU_MODEL(self->reading ? self->read_actions : self->edit_actions);
    if (gtk_menu_button_get_menu_model(self->cell_menu) != actions)
        gtk_menu_button_set_menu_model(self->cell_menu, actions);
    GtkWidget *card = self->selected < self->rows->len ? g_ptr_array_index(self->rows, self->selected) : NULL;
    GtkWidget *toggle = card && !self->reading ? g_object_get_data(G_OBJECT(card), "markdown-toggle") : NULL;
    GtkWidget *slot = GTK_WIDGET(self->markdown_slot);
    GtkWidget *old = gtk_widget_get_first_child(slot);
    if (old != toggle) {
        if (old)
            gtk_box_remove(self->markdown_slot, old);
        if (toggle)
            gtk_box_append(self->markdown_slot, toggle);
    }
    gtk_widget_set_visible(slot, toggle != NULL);
    if (toggle)
        gtk_widget_set_sensitive(toggle, g_action_group_get_action_enabled(G_ACTION_GROUP(self), "run"));
    if (self->reading)
        return;

    gboolean code = card && g_object_get_data(G_OBJECT(card), "prompt") &&
                    GTK_IS_TEXT_VIEW(ioc_editor_input(self, self->selected));
    gboolean many = gtk_bitset_get_size(self->selection) > 1;
    const char *run = many ? "win.run-selected" : "win.run";
    if (g_strcmp0(gtk_actionable_get_action_name(GTK_ACTIONABLE(self->run_button)), run)) {
        gtk_actionable_set_action_name(GTK_ACTIONABLE(self->run_button), run);
        gtk_button_set_label(GTK_BUTTON(self->run_button), many ? "Run Selected" : "Run");
        gtk_widget_set_tooltip_text(self->run_button, many ? "Run Selected Cells (Ctrl+Shift+Enter) · Ctrl+Enter acts on the active cell only" :
                                                           "Run Code (Ctrl+Enter)");
    }
    gtk_widget_set_visible(self->run_button, code || many);
    gtk_widget_set_visible(GTK_WIDGET(self->run_menu), card != NULL);
    const char *label = code ? NULL : toggle ? "Run" : "Actions";
    GtkWidget *child = gtk_menu_button_get_child(self->run_menu);
    if (child)
        gtk_widget_set_visible(child, !many);
    if (!card || (gtk_menu_button_get_menu_model(self->run_menu) &&
                  !g_strcmp0(child ? gtk_label_get_text(GTK_LABEL(child)) : NULL, label)))
        return;
    child = label ? gtk_label_new(label) : NULL;
    if (child)
        gtk_widget_set_visible(child, !many);
    gtk_menu_button_set_child(self->run_menu, child);
    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append(menu, code ? "Run and _Advance" : toggle ? "Preview and _Advance" : "_Advance", "win.run-next");
    g_menu_append(menu, code ? "Run and _Insert Below" : toggle ? "Preview and _Insert Below" : "_Insert Code Cell Below", "win.run-insert");
    g_autoptr(GMenu) ranges = g_menu_new();
    if (code)
        g_menu_append(ranges, "Run _Active Cell", "win.run");
    g_menu_append(ranges, "Run _Selected Cells", "win.run-selected");
    g_menu_append(ranges, "Repeat Last Selection", "win.repeat-selected");
    g_menu_append(ranges, "Run S_ection", "win.run-section");
    g_menu_append(ranges, "Run Cells A_bove", "win.run-above");
    g_menu_append(ranges, "Run from _Here to End", "win.run-below");
    g_menu_append(ranges, "_Run All Code Cells", "win.run-all");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(ranges));
    g_menu_append(menu, "Restart Kernel and Run Through This Cell…", "win.restart-run-through");
    g_menu_append(menu, "Restart Kernel and Run All…", "win.restart-run-all");
    gtk_menu_button_set_menu_model(self->run_menu, G_MENU_MODEL(menu));
}

/* Interrupt disables itself as soon as its action fires. Don't leave
 * keyboard focus on a now-insensitive button. */
static void interrupted(GtkButton *button, IocWindow *self)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if ((!focus || focus == GTK_WIDGET(button)) && self->rows->len && !self->closing && !self->busy)
        ioc_editor_refocus(self);
}

static GtkWidget *cell_toolbar(IocWindow *self)
{
    /* Wrap whole groups at their natural widths, without replacing focused controls. */
    GtkWidget *toolbar = adw_wrap_box_new();
    g_object_set(toolbar, "accessible-role", GTK_ACCESSIBLE_ROLE_TOOLBAR, NULL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(toolbar), GTK_ACCESSIBLE_PROPERTY_LABEL, "Notebook",
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, "F6", -1);
    gtk_widget_add_css_class(toolbar, "cell-toolbar");

    adw_wrap_box_set_child_spacing(ADW_WRAP_BOX(toolbar), 8);
    adw_wrap_box_set_line_spacing(ADW_WRAP_BOX(toolbar), 2);
    GtkBox *bar = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_widget_add_css_class(GTK_WIDGET(bar), "cell-actions");
    adw_wrap_box_append(ADW_WRAP_BOX(toolbar), GTK_WIDGET(bar));
    GtkWidget *selector = self->kernel_button = ioc_execution_setup(self);
    self->exit_reading = gtk_button_new_with_label("Exit Reading Mode");
    gtk_widget_set_tooltip_text(self->exit_reading, "Return to editing (Ctrl+Shift+R)");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(self->exit_reading), "win.reading");
    gtk_box_append(bar, self->exit_reading);
    g_autoptr(GMenu) add = g_menu_new();
    g_menu_append(add, "Insert _Code Cell Below", "win.insert::code");
    g_menu_append(add, "Insert _Markdown Cell Below", "win.insert::markdown");
    g_menu_append(add, "Insert _Raw Cell Below", "win.insert::raw");
    GtkWidget *insert = gtk_button_new();
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_append(GTK_BOX(content), gtk_image_new_from_icon_name("list-add-symbolic"));
    gtk_box_append(GTK_BOX(content), gtk_label_new("Code"));
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_button_set_child(GTK_BUTTON(insert), content);
    gtk_widget_set_tooltip_text(insert, "Insert Code Cell Below (Ctrl+Alt+C)");
    gtk_accessible_update_property(GTK_ACCESSIBLE(insert), GTK_ACCESSIBLE_PROPERTY_LABEL, "Insert Code Cell Below", -1);
    gtk_actionable_set_detailed_action_name(GTK_ACTIONABLE(insert), "win.insert::code");
    split(bar, insert, menu_button("Insert Cell Below", add));
    self->insert_group = gtk_widget_get_parent(insert);

    self->markdown_slot = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_box_append(bar, GTK_WIDGET(self->markdown_slot));
    self->run_button = gtk_button_new();
    gtk_widget_add_css_class(self->run_button, "suggested-action");
    self->run_menu = GTK_MENU_BUTTON(menu_button("Run Options · Run All Code Cells", NULL));
    gtk_menu_button_set_always_show_arrow(self->run_menu, TRUE);
    split(bar, self->run_button, GTK_WIDGET(self->run_menu));
    GtkWidget *interrupt = self->interrupt = button("media-playback-stop-symbolic", "Interrupt Kernel", "win.interrupt");
    gtk_widget_add_css_class(interrupt, "flat");
    g_signal_connect_after(interrupt, "clicked", G_CALLBACK(interrupted), self);
    gtk_box_append(bar, interrupt);

    GMenu *cell = self->edit_actions = g_menu_new();
    g_autoptr(GMenu) nav = g_menu_new();
    g_menu_append(nav, "_Previous Cell", "win.previous");
    g_menu_append(nav, "_Next Cell", "win.next");
    g_menu_append(nav, "Extend Selection _Up", "win.extend-up");
    g_menu_append(nav, "Extend Selection _Down", "win.extend-down");
    g_menu_append(nav, "Select _All Cells", "win.select-cells");
    g_menu_append(nav, "_Fold or Unfold Section", "win.fold-section");
    g_menu_append(nav, "Unfold All Sections", "win.unfold-all");
    self->read_actions = g_menu_new();
    g_menu_append(self->read_actions, "Show or Hide Cell _Source", "win.toggle-source");
    g_menu_append(self->read_actions, "_Copy Cells", "win.copy-cells");
    g_menu_append(self->read_actions, "Show or Hide Outputs", "win.toggle-outputs");
    g_menu_append(self->read_actions, "Output Options…", "win.output-options");
    g_menu_append_section(self->read_actions, NULL, G_MENU_MODEL(nav));
    g_menu_append_submenu(cell, "_Navigate and Select", G_MENU_MODEL(nav));
    g_menu_append(cell, "Move _Up", "win.move-up");
    g_menu_append(cell, "Move _Down", "win.move-down");
    g_autoptr(GMenu) edit = g_menu_new();
    g_menu_append(edit, "Cu_t Cells", "win.cut-cells");
    g_menu_append(edit, "_Copy Cells", "win.copy-cells");
    g_menu_append(edit, "_Paste Cells Below", "win.paste-cells");
    g_menu_append(edit, "Duplicate Cells", "win.duplicate");
    g_menu_append_section(cell, NULL, G_MENU_MODEL(edit));
    g_autoptr(GMenu) types = g_menu_new();
    g_menu_append(types, "_Code", "win.convert::code");
    g_menu_append(types, "_Markdown", "win.convert::markdown");
    g_menu_append(types, "_Raw", "win.convert::raw");
    g_menu_append_submenu(cell, "Convert _To", G_MENU_MODEL(types));
    g_menu_append(cell, "_Split at Cursor", "win.split");
    g_menu_append(cell, "_Merge Selected Cells", "win.merge");
    g_menu_append(cell, "Show or Hide Outputs", "win.toggle-outputs");
    g_menu_append(cell, "Output Options…", "win.output-options");
    g_autoptr(GMenu) clear = g_menu_new();
    g_menu_append(clear, "Current Cell", "win.clear");
    g_menu_append(clear, "Selected Cells", "win.clear-selected");
    g_menu_append(clear, "All Cells…", "win.clear-all");
    g_menu_append_submenu(cell, "Clear _Outputs", G_MENU_MODEL(clear));
    g_menu_append(cell, "D_elete Cells…", "win.delete");
    g_autoptr(GMenu) history = g_menu_new();
    g_menu_append(history, "Undo Cell Operation", "win.undo-cells");
    g_menu_append(history, "Redo Cell Operation", "win.redo-cells");
    g_menu_append_section(cell, NULL, G_MENU_MODEL(history));
    GtkWidget *position = menu_button("Cell Actions", cell);
    self->cell_menu = GTK_MENU_BUTTON(position);
    gtk_widget_set_tooltip_text(position, "Cell Actions, Navigation and Undo · Ctrl+F10 opens the cell context menu");
    self->position = GTK_LABEL(gtk_label_new(NULL));
    gtk_accessible_update_relation(GTK_ACCESSIBLE(position), GTK_ACCESSIBLE_RELATION_DESCRIBED_BY, self->position, NULL, -1);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(position), GTK_WIDGET(self->position));
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(position), TRUE);
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(position), FALSE);
    gtk_widget_set_hexpand(position, TRUE);
    gtk_widget_set_halign(position, GTK_ALIGN_END);
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(selector), FALSE);
    GtkBox *status = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_box_append(status, position);
    gtk_box_append(status, selector);
    adw_wrap_box_append(ADW_WRAP_BOX(toolbar), GTK_WIDGET(status));
    return toolbar;
}

/* Disabled Duplicate and Inspect shortcuts must not fall through to
 * GTK Inspector on desktops where developer shortcuts are enabled. */
static gboolean reading_key(GtkEventControllerKey *key, guint keyval, guint keycode,
                            GdkModifierType state, IocWindow *self)
{
    (void)key;
    (void)keycode;
    keyval = gdk_keyval_to_lower(keyval);
    return self->reading && (keyval == GDK_KEY_d || keyval == GDK_KEY_i) &&
           (state & gtk_accelerator_get_default_mod_mask()) == (GDK_CONTROL_MASK | GDK_SHIFT_MASK);
}

static gboolean toolbar_key(GtkEventControllerKey *key, guint keyval, guint keycode,
                            GdkModifierType state, IocWindow *self)
{
    (void)key;
    (void)keycode;
    if ((state & gtk_accelerator_get_default_mod_mask()) || self->busy || self->closing ||
        (keyval != GDK_KEY_F6 && keyval != GDK_KEY_Escape))
        return FALSE;
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if (!focus || gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER))
        return FALSE;
    if (self->rows->len && (gtk_widget_is_ancestor(focus, self->toolbar) ||
                            gtk_widget_get_ancestor(focus, ADW_TYPE_HEADER_BAR))) {
        ioc_editor_refocus(self);
        return TRUE;
    }
    if (!gtk_widget_is_ancestor(focus, self->scroll))
        return FALSE;
    if (keyval == GDK_KEY_Escape && gtk_bitset_get_size(self->selection) > 1) {
        ioc_editor_focus(self, self->selected);
        return TRUE;
    }
    return keyval == GDK_KEY_F6 && gtk_widget_child_focus(self->toolbar, GTK_DIR_TAB_FORWARD);
}

static GtkWidget *notebook_area(IocWindow *self)
{
    self->column = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    GtkWidget *column = GTK_WIDGET(self->column);
    gtk_widget_set_margin_top(column, 12);
    gtk_widget_set_margin_start(column, 12);
    gtk_widget_set_margin_end(column, 12);
    self->empty = adw_status_page_new();
    adw_status_page_set_title(ADW_STATUS_PAGE(self->empty), "Empty Notebook");
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(self->empty), "document-new-symbolic");
    adw_status_page_set_description(ADW_STATUS_PAGE(self->empty),
        "Use + above to add code, or open its menu to insert Markdown or raw text.");
    gtk_box_append(self->column, self->empty);
    GtkWidget *clamp = adw_clamp_new();
    adw_clamp_set_unit(ADW_CLAMP(clamp), ADW_LENGTH_UNIT_PX);
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 1160);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 1000);
    adw_clamp_set_child(ADW_CLAMP(clamp), column);
    self->page = ioc_page_new(clamp, TRUE);
    GtkWidget *viewport = gtk_viewport_new(NULL, NULL);
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(viewport), GTK_SCROLL_NATURAL);
    gtk_viewport_set_scroll_to_focus(GTK_VIEWPORT(viewport), TRUE);
    gtk_viewport_set_child(GTK_VIEWPORT(viewport), ioc_quick_bar_wrap(self));
    self->scroll = gtk_scrolled_window_new();
    /* A zoomed control can be wider than the window even after text wraps. */
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(self->scroll), viewport);
    self->overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(self->overlay, self->scroll);
    return GTK_WIDGET(self->overlay);
}

static void dialog_changed(IocWindow *self, GParamSpec *property, gpointer data)
{
    (void)property;
    (void)data;
    if (self->rows)
        ioc_window_update(self);
}

static void present(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    ioc_editor_flush(self);
    const char *name = g_action_get_name(G_ACTION(action));
    ioc_slides_present(self, g_str_equal(name, "present-here") ? self->selected : 0,
                       g_str_equal(name, "present-headings"));
}

static void markers_changed(GSimpleAction *action, GVariant *state, gpointer data)
{
    (void)action;
    gboolean show = g_variant_get_boolean(state);
    ioc_slide_settings()->markers = show;
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(data));
    for (GList *l = gtk_application_get_windows(app); l; l = l->next) {
        if (!IOC_IS_WINDOW(l->data))
            continue;
        IocWindow *window = l->data;
        GAction *markers = g_action_map_lookup_action(G_ACTION_MAP(window), "slide-markers");
        g_simple_action_set_state(G_SIMPLE_ACTION(markers), state);
        ioc_editor_slide_markers(window, show);
    }
}

static void reading_changed(GSimpleAction *action, GVariant *state, gpointer data)
{
    IocWindow *self = data;
    gboolean reading = g_variant_get_boolean(state);
    if (!g_action_get_enabled(G_ACTION(action)) || self->reading == reading)
        return;
    g_simple_action_set_state(action, state);
    adw_status_page_set_description(ADW_STATUS_PAGE(self->empty), reading ?
        "Exit Reading Mode to insert cells." : "Use + above to add code, or open its menu to insert Markdown or raw text.");
    ioc_editor_reading(self, reading);
    gtk_accessible_announce(GTK_ACCESSIBLE(self->title), reading ? "Reading mode, read-only" : "Editing mode",
                            GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

static void toggle_source(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    ioc_editor_toggle_source(data);
}

static void toggle_outputs(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    ioc_editor_toggle_outputs(data);
}

static void export_report(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "export-report"))
        ioc_report_dialog(data);
    else if (g_str_equal(name, "export-slides"))
        ioc_slide_pdf_dialog(data);
    else
        ioc_report_export(data, g_str_equal(name, "export-html"));
}

static void numbers(GSimpleAction *action, GVariant *state, gpointer data)
{
    g_simple_action_set_state(action, state);
    if (g_str_equal(g_action_get_name(G_ACTION(action)), "cell-numbers"))
        ioc_editor_cell_numbers(data, g_variant_get_boolean(state));
    else
        ioc_editor_line_numbers(data, g_variant_get_boolean(state));
}

static void go_recent(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    IocWindow *self = data;
    gboolean back = g_str_equal(g_action_get_name(G_ACTION(action)), "go-back");
    GtkWidget *target = back ? g_queue_peek_head(&self->back) : self->last_edit;
    guint index;
    if (target && g_ptr_array_find(self->rows, target, &index)) {
        if (back)
            self->visited = NULL; /* Don't turn Back into a two-cell toggle. */
        ioc_editor_jump(self, index);
    }
}

static void number_changed(GtkEditable *entry, AdwAlertDialog *alert)
{
    guint count = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(alert), "count"));
    guint64 n;
    gboolean valid = g_ascii_string_to_unsigned(gtk_editable_get_text(entry), 10, 1, count, &n, NULL);
    adw_alert_dialog_set_response_enabled(alert, "go", valid);
    GtkBitset *members = g_object_get_data(G_OBJECT(alert), "members");
    gboolean remove = valid && gtk_bitset_contains(members, n - 1);
    adw_alert_dialog_set_response_label(alert, "add", remove ? "_Remove from Selection" : "_Add to Selection");
    adw_alert_dialog_set_response_enabled(alert, "add", valid && (!remove || gtk_bitset_get_size(members) > 1));
    guint anchor = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(alert), "anchor"));
    guint target = valid ? (guint)n - 1 : anchor;
    guint first = MIN(anchor, target), last = MAX(anchor, target);
    g_autofree char *range = valid ? g_strdup_printf("Add Cells %u _to %u", anchor + 1, target + 1) : NULL;
    adw_alert_dialog_set_response_label(alert, "range", range ? range : "Add Range _to Selection");
    adw_alert_dialog_set_response_enabled(alert, "range", valid &&
        gtk_bitset_get_size_in_range(members, first, last) < last - first + 1);
    g_object_set_data(G_OBJECT(alert), "number", GUINT_TO_POINTER(valid ? (guint)n : 0));
}


static void go_response(AdwAlertDialog *alert, const char *response, IocWindow *self)
{
    guint n = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(alert), "number"));
    if (!n || self->book != g_object_get_data(G_OBJECT(alert), "book") || self->busy || self->closing)
        return;
    if (g_str_equal(response, "go"))
        ioc_editor_jump(self, n - 1);
    else if ((g_str_equal(response, "add") || g_str_equal(response, "range")) &&
             adw_alert_dialog_get_response_enabled(alert, response) &&
             self->anchor == GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(alert), "anchor")) &&
             gtk_bitset_equals(self->selection, g_object_get_data(G_OBJECT(alert), "members")) &&
             n <= ioc_notebook_count(self->book)) {
        IocJumpReady select = g_str_equal(response, "range") ? ioc_editor_add_range : ioc_editor_toggle_member;
        if (!ioc_editor_defer_jump(self, n - 1, select))
            select(self, n - 1);
    }
}

static void go_cell(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    IocWindow *self = data;
    ioc_editor_cancel_jump(self);
    guint count = ioc_notebook_count(self->book);
    g_autofree char *hint = g_strdup_printf("Enter a cell number from 1 to %u.", count);
    AdwDialog *dialog = adw_alert_dialog_new("Go to Cell", hint);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
    g_object_set_data(G_OBJECT(alert), "count", GUINT_TO_POINTER(count));
    g_object_set_data_full(G_OBJECT(alert), "members", gtk_bitset_copy(self->selection), (GDestroyNotify)gtk_bitset_unref);
    g_object_set_data(G_OBJECT(alert), "book", self->book);
    g_object_set_data(G_OBJECT(alert), "anchor", GUINT_TO_POINTER(self->anchor));
    adw_alert_dialog_add_responses(alert, "cancel", "_Cancel", "range", "Add Range _to Selection",
                                   "add", "_Add to Selection", "go", "_Go", NULL);
    adw_alert_dialog_set_close_response(alert, "cancel");
    adw_alert_dialog_set_default_response(alert, "go");
    adw_alert_dialog_set_response_appearance(alert, "go", ADW_RESPONSE_SUGGESTED);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_input_purpose(GTK_ENTRY(entry), GTK_INPUT_PURPOSE_DIGITS);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell number", -1);
    adw_alert_dialog_set_extra_child(alert, entry);
    adw_dialog_set_focus(dialog, entry);
    number_changed(GTK_EDITABLE(entry), alert);
    g_signal_connect_object(entry, "changed", G_CALLBACK(number_changed), alert, 0);
    g_signal_connect_object(alert, "response", G_CALLBACK(go_response), self, 0);
    adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void ioc_window_init(IocWindow *self)
{
    const GActionEntry actions[] = {
        { .name = "new", .activate = file_action }, { .name = "open", .activate = file_action },
        { .name = "save", .activate = file_action }, { .name = "save-as", .activate = file_action },
        { .name = "close", .activate = file_action },
        { .name = "shortcuts", .activate = shortcuts },
        { .name = "about", .activate = about },
        { .name = "reading", .state = "false", .change_state = reading_changed },
        { .name = "present", .activate = present }, { .name = "present-here", .activate = present },
        { .name = "present-headings", .activate = present },
        { .name = "slide-markers", .state = "false", .change_state = markers_changed },
        { .name = "toggle-source", .activate = toggle_source },
        { .name = "toggle-outputs", .activate = toggle_outputs },
        { .name = "go-cell", .activate = go_cell },
        { .name = "go-back", .activate = go_recent }, { .name = "go-edit", .activate = go_recent },
        { .name = "line-numbers", .state = "false", .change_state = numbers },
        { .name = "cell-numbers", .state = "false", .change_state = numbers },
        { .name = "zoom-in", .activate = zoom },
        { .name = "zoom-out", .activate = zoom },
        { .name = "zoom-reset", .activate = zoom },
        { .name = "export-report", .activate = export_report },
        { .name = "export-slides", .activate = export_report },
        { .name = "export-html", .activate = export_report },
        { .name = "export-html-no-code", .activate = export_report },
        { .name = "drafts", .state = "false", .change_state = ioc_recovery_toggle },
    };
    self->zoom = 100;
    self->rows = g_ptr_array_new();
    self->selection = gtk_bitset_new_empty();
    g_action_map_add_action_entries(G_ACTION_MAP(self), actions, G_N_ELEMENTS(actions), self);
    self->slide_markers = ioc_slide_settings()->markers;
    if (self->slide_markers) {
        GAction *markers = g_action_map_lookup_action(G_ACTION_MAP(self), "slide-markers");
        g_simple_action_set_state(G_SIMPLE_ACTION(markers), g_variant_new_boolean(TRUE));
    }
    ioc_structure_setup(self);
    ioc_interaction_setup(self);
    ioc_presentation_setup(self);
    gtk_window_set_default_size(GTK_WINDOW(self), 920, 700);
    AdwToolbarView *layout = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(layout, header(self));
    self->toolbar = cell_toolbar(self);
    adw_toolbar_view_add_top_bar(layout, self->toolbar);
    adw_toolbar_view_add_top_bar(layout, ioc_find_setup(self));
    adw_toolbar_view_set_content(layout, notebook_area(self));
    ioc_cell_menu_setup(self);
    ioc_commands_setup(self);
    GtkEventController *key = gtk_event_controller_key_new();
    g_signal_connect(key, "key-pressed", G_CALLBACK(toolbar_key), self);
    gtk_widget_add_controller(GTK_WIDGET(layout), key);
    GtkEventController *guard = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(guard, GTK_PHASE_CAPTURE);
    g_signal_connect(guard, "key-pressed", G_CALLBACK(reading_key), self);
    gtk_widget_add_controller(GTK_WIDGET(self), guard);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(self), GTK_WIDGET(layout));
    g_signal_connect(self, "notify::visible-dialog", G_CALLBACK(dialog_changed), NULL);
}

static void ioc_window_dispose(GObject *object)
{
    IocWindow *self = IOC_WINDOW(object);
    ioc_interaction_close(self);
    ioc_editor_stop(self);
    g_queue_clear(&self->back);
    ioc_find_free(self);
    ioc_outline_free(self);
    ioc_structure_free(self);
    g_clear_object(&self->edit_actions);
    g_clear_object(&self->read_actions);
    g_clear_pointer(&self->recovery, ioc_recovery_free);
    g_clear_pointer(&self->widgets, ioc_widgets_free);
    g_clear_pointer(&self->execution, ioc_execution_free);
    g_clear_pointer(&self->rows, g_ptr_array_unref);
    g_clear_pointer(&self->selection, gtk_bitset_unref);
    g_clear_pointer(&self->book, ioc_notebook_free);
    G_OBJECT_CLASS(ioc_window_parent_class)->dispose(object);
}

static void ioc_window_class_init(IocWindowClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = ioc_window_dispose;
    GTK_WINDOW_CLASS(klass)->close_request = request_close;
}

static IocWindow *create_window(GtkApplication *app, IocNotebook *book, GFile *file)
{
    IocWindow *self = g_object_new(IOC_TYPE_WINDOW, "application", app, NULL);
    ioc_editor_reset(self, book);
    ioc_recovery_attach(self);
    /* Don't focus a throwaway editor while Wayland is still registering
     * its text input context. File completion focuses the actual cell. */
    if (file) {
        gtk_window_set_focus(GTK_WINDOW(self), NULL);
        open_file(self, file);
    }
    gtk_window_present(GTK_WINDOW(self));
    return self;
}

IocWindow *ioc_window_new(GtkApplication *app, GFile *file)
{
    return create_window(app, ioc_notebook_new(), file);
}

IocWindow *ioc_window_new_for_book(GtkApplication *app, IocNotebook *book)
{
    return create_window(app, book, NULL);
}
