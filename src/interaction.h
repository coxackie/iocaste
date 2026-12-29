#pragma once

#include "window.h"

void ioc_interaction_setup(IocWindow *self);
void ioc_interaction_update(IocWindow *self, gboolean ready);
void ioc_interaction_close(IocWindow *self);

/* Call at dispatch, with the Run's own user_data and recoverable interrupt.
 * Sets timeout_ms: 0 without a responder, 300000 with one (120000 per prompt).
 * Gate OPEN on the active Run and session, not focus; cancel stale OPENs. */
CylleneRunPolicy ioc_interaction_policy(IocWindow *self, CylleneExecution *options,
                                        CylleneInputFunc responder);
void ioc_interaction_input(IocWindow *self, GtkWidget *card, CylleneSession *session,
                           CylleneInput *input, CylleneInputEvent event);

/* Stop unsent work for the explicitly dismissed prompt, or NULL for the
 * toolbar. Only the latter needs to request an interrupt via the Run token. */
void ioc_execution_interrupt(IocWindow *self, CylleneInput *prompt);

/* A transient, single-line editor. NULL if masking cannot be guaranteed. */
GtkWidget *ioc_interaction_entry_new(gboolean password);
