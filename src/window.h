#pragma once

#include <adwaita.h>
#include <cyllene/cyllene.h>
#include <gtksourceview/gtksource.h>
#include "notebook.h"
#include "output.h"

#define IOC_TYPE_WINDOW (ioc_window_get_type())
G_DECLARE_FINAL_TYPE(IocWindow, ioc_window, IOC, WINDOW, AdwApplicationWindow)

typedef struct IocExecution IocExecution;
typedef struct IocWidgets IocWidgets;
typedef struct IocAssist IocAssist;
typedef struct IocRecovery IocRecovery;
typedef struct IocOutline IocOutline;
typedef struct IocFind IocFind;
typedef struct IocStructure IocStructure;
typedef enum { IOC_OFF, IOC_STARTING, IOC_IDLE, IOC_BUSY, IOC_INTERRUPTING, IOC_STOPPING, IOC_SYNC } IocPhase;
typedef enum { IOC_NO_CLOSE, IOC_CLOSE_CLEAN, IOC_CLOSE_DISCARD, IOC_CLOSE_SAVE } IocClose;
typedef enum { IOC_BACKING_OK, IOC_BACKING_CHANGED, IOC_BACKING_UNVERIFIED } IocBacking;

/* The column owns one horizontal box per row: optional number, then card.
 * rows indexes the cards in the constructed prefix, including during load. */
struct _IocWindow {
    AdwApplicationWindow parent_instance;
    IocNotebook *book;
    GtkSourceLanguage *code_syntax;  /* Borrowed from the default language manager. */
    AdwWindowTitle *title;
    AdwToastOverlay *overlay;
    GtkSpinner *spinner;
    GtkLabel *position;
    GtkWidget *toolbar;
    GtkWidget *insert_group, *exit_reading, *interrupt, *kernel_button;
    GtkMenuButton *cell_menu;
    GMenu *edit_actions, *read_actions;
    gboolean reading, cell_numbers, slide_markers;
    guint zoom;
    GtkWidget *page;
    GtkButton *zoom_reset;
    guint scroll_tick;
    struct IocScroll *scroll_target;
    GtkBox *markdown_slot;
    GtkWidget *run_button;
    GtkMenuButton *run_menu;
    IocPhase announced_phase;
    GtkWidget *scroll;
    GtkBox *column;
    GtkWidget *empty;
    GPtrArray *rows;
    GtkBitset *selection;  /* Exact members; the active cell and anchor may be interior. */
    guint selected, anchor;
    guint64 structure_epoch;  /* Invalidates pending cell scopes without rejecting source or output edits. */
    GtkWidget *quick_bar, *hover_card;  /* Borrowed; clear hover before removing a card. */
    /* Borrowed cards, invalidated before removal from rows. */
    GtkWidget *visited, *last_edit, *find_origin;
    GQueue back;
    double visit_offset, visit_value;  /* Displayed and requested scroll at the last visit. */
    IocOutline *outline;
    IocFind *find;
    IocStructure *structure;
    guint build_source;
    gboolean busy;
    gboolean picker;
    gboolean close_after_save;
    IocClose closing;
    guint64 close_revision;
    gboolean recovered;
    IocBacking backing_conflict; /* Survives Undo until a successful verification or save. */
    IocRecovery *recovery;
    IocExecution *execution;
    IocWidgets *widgets;
    IocPhase phase;
    IocAssist *assist;
    guint64 assist_token;
};

void ioc_window_setup(GtkApplication *app);
IocWindow *ioc_window_new(GtkApplication *app, GFile *file);
/* Takes ownership of the already loaded notebook. */
IocWindow *ioc_window_new_for_book(GtkApplication *app, IocNotebook *book);
void ioc_window_save(IocWindow *self, const char *destination);
void ioc_window_update(IocWindow *self);
void ioc_window_enable(IocWindow *self, const char *name, gboolean enabled);
gboolean ioc_window_needs_save(IocWindow *self);
void ioc_window_finish_close(IocWindow *self);
void ioc_window_error(IocWindow *self, const char *heading, const char *body);

void ioc_editor_reset(IocWindow *self, IocNotebook *book);
void ioc_editor_stop(IocWindow *self);
void ioc_editor_flush(IocWindow *self);
void ioc_structure_setup(IocWindow *self);
void ioc_structure_update(IocWindow *self, gboolean ready);
void ioc_structure_reset(IocWindow *self);
void ioc_structure_free(IocWindow *self);
/* Bounding span [first, end), not membership. Iterate selection for exact targets. */
void ioc_editor_selection(IocWindow *self, guint *first, guint *end);
void ioc_editor_select_range(IocWindow *self, guint anchor, guint last);
void ioc_editor_select_set(IocWindow *self, const GtkBitset *set, guint anchor, guint last);
void ioc_editor_refocus(IocWindow *self);
void ioc_editor_context(IocWindow *self, guint index);
void ioc_editor_ensure(IocWindow *self, guint index);
void ioc_editor_show_source(IocWindow *self, guint index);
void ioc_editor_show_outputs(IocWindow *self, guint index);
/* Mirror each changed run, then renumber once if the total changed. */
void ioc_editor_splice(IocWindow *self, guint first, guint remove, guint insert, gboolean edit);
void ioc_editor_renumber(IocWindow *self);
void ioc_editor_reorder(IocWindow *self, guint from, guint to);
void ioc_editor_update_prompt(GtkWidget *card, IocCell *cell);
void ioc_editor_focus(IocWindow *self, guint index);
GtkWidget *ioc_editor_input(IocWindow *self, guint index);
void ioc_editor_advance(IocWindow *self);
void ioc_editor_preview(IocWindow *self);
void ioc_editor_reading(IocWindow *self, gboolean reading);
void ioc_editor_cell_numbers(IocWindow *self, gboolean enabled);
void ioc_editor_slide_markers(IocWindow *self, gboolean enabled);
void ioc_editor_update_marker(IocWindow *self, guint index);
void ioc_editor_anchor_page(IocWindow *self);
GtkWidget *ioc_page_new(GtkWidget *clamp, gboolean margin_zoom);
void ioc_page_set_zoom(GtkWidget *page, guint percent);
/* Physical pixels per 100 logical units. Watch from map until unmap. */
guint ioc_page_density(GtkWidget *widget);
void ioc_page_stage(GtkWidget *page, GtkWidget *column);
void ioc_page_watch(GtkWidget *child, GCallback changed);
void ioc_slides_present(IocWindow *self, guint start, gboolean headings);
AdwShortcutsSection *ioc_slides_shortcuts(void);
void ioc_editor_toggle_source(IocWindow *self);
void ioc_editor_highlight(IocWindow *self, const CylleneKernelInfo *info);
void ioc_editor_status(GtkWidget *card, const char *status);
void ioc_editor_result_source(GtkWidget *card, IocCell *cell, const char *source);
/* Pass cell for committed results, live for a running or just completed request. */
void ioc_results_show(GtkWidget *card, IocCell *cell, IocOutput *live);

AdwShortcutsSection *ioc_assist_shortcuts(void);
void ioc_assist_setup(IocWindow *self, GMenu *menu);
void ioc_assist_update(IocWindow *self, gboolean enabled);
void ioc_assist_dismiss(IocWindow *self);
gboolean ioc_assist_key(GtkWidget *input, guint keyval, GdkModifierType state);

GtkWidget *ioc_execution_setup(IocWindow *self);
void ioc_execution_add_indicator(GtkWidget *card, GtkWidget *row);
void ioc_execution_indicator_reading(GtkWidget *card, gboolean reading);
CylleneSession *ioc_execution_idle_session(IocWindow *self);
void ioc_execution_free(IocExecution *exec);
void ioc_execution_update(IocWindow *self, gboolean ready);
/* Half-open range of notebook cells, independent of the active selection. */
guint ioc_execution_runnable_count(IocWindow *self, guint first, guint end);
void ioc_execution_run_range(IocWindow *self, guint first, guint end);
gboolean ioc_execution_pending(IocWindow *self, GtkWidget *card);
gboolean ioc_execution_failed(GtkWidget *card);
void ioc_execution_forget(IocWindow *self, GtkWidget *card);
void ioc_execution_stop(IocWindow *self, gboolean restart);
void ioc_execution_resume(IocWindow *self);
