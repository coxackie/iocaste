#pragma once

#include <gtk/gtk.h>
#include "output.h"
#include "notebook.h"

/* In-session replacements, with sorted nbformat output ordinals. */
void ioc_results_patch(GObject *card, IocCell *cell, const GArray *ordinals);

/* Only ordinary committed bundle slots can be switched. A NULL MIME means
 * automatic. Text is the reader's filtered representation, NULL for images. */
gboolean ioc_results_choice(GtkWidget *card, guint ordinal, const char **mime);
gboolean ioc_results_present(GtkWidget *card, IocCell *cell, guint ordinal, const char *mime, const char *text);

/* Compare live revisions only within the same request or Output model. */
gboolean ioc_result_matches(GtkWidget *slot, const IocBlock *block);
/* Pass old only for a replacement in the same result slot. It remains
 * interactive through decoding; a live 3D swap inherits its view at ready. */
GtkWidget *ioc_result_render(const IocBlock *block, GtkWidget *old);
/* Shared literal view, including delayed image/math fallback. Inputs borrowed. */
GtkWidget *ioc_result_text(const char *text, GArray *spans, const char *plain, GtkWidget *old);
gboolean ioc_result_is_text(GtkWidget *child);
void ioc_result_loading(GtkWidget *slot);
void ioc_result_ready(GtkWidget *slot);
gboolean ioc_result_pending(GtkWidget *slot);

/* A complete direct widget replacement. Each view lends a ref-counted array
 * of ready or loading slots. Freeing the group cancels uncommitted views. */
typedef struct IocResultGroup IocResultGroup;
IocResultGroup *ioc_result_group_new(void);
/* Hold from the first coalesced patch through the refresh of all views. */
void ioc_result_group_hold(IocResultGroup *group);
void ioc_result_group_render(IocResultGroup *group, GtkWidget *box, GPtrArray *blocks);
void ioc_result_group_commit(IocResultGroup *group);
void ioc_result_group_stage(IocResultGroup *group, GtkWidget *box, GPtrArray *slots);
gboolean ioc_result_group_pending(const IocResultGroup *group);
void ioc_result_group_free(IocResultGroup *group);
