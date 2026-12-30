#pragma once

#include "window.h"

/* Pack the returned menu button in the header. Registers win.outline,
 * win.fold-section (active cell) and win.unfold-all on this window. The
 * popover's Fold and Run target its own selection; activation only jumps. */
GtkWidget *ioc_outline_setup(IocWindow *self);
void ioc_outline_update(IocWindow *self, gboolean ready);
void ioc_outline_reset(IocWindow *self);
void ioc_outline_free(IocWindow *self);

/* Smallest section [first, end), including its heading and all nested cells,
 * independent of folding and editor construction. FALSE before the first
 * heading or outside the book. Either output may be NULL.
 *
 * Every Markdown heading appears in the outline and closes earlier headings
 * of equal or deeper level. Cells are indivisible: the LAST heading in a cell
 * owns that card, its fold and its section run. Earlier entries are navigation
 * only. A section ends before the cell containing its closing heading. */
gboolean ioc_outline_section(IocWindow *self, guint index, guint *first, guint *end);
/* Shallowest heading in this cell (1–6), or zero. Requires a valid cell index. */
guint ioc_outline_heading_level(IocWindow *self, guint index);

/* Open only folds hiding index. A folded heading stays folded on navigation
 * to the heading itself. Does not build a row or change the selection. */
void ioc_outline_reveal(IocWindow *self, guint index);
void ioc_outline_failure_changed(IocWindow *self);
/* Return the next visible cell, or G_MAXUINT at either boundary. */
guint ioc_outline_neighbor(IocWindow *self, guint index, gboolean up);
