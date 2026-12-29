#pragma once

#include "draft.h"
#include "window.h"

/* Desktop startup only. Scans for offers and reclaims verified abandoned
 * first writes. NULL opens the runtime store; tests may pass a private store
 * (borrowed). */
void ioc_recovery_start(GtkApplication *app, IocDraftStore *store);
void ioc_recovery_attach(IocWindow *self);
gboolean ioc_recovery_can_reuse(IocWindow *self);
void ioc_recovery_update(IocWindow *self, gboolean dirty);
void ioc_recovery_toggle(GSimpleAction *action, GVariant *state, gpointer data);
/* FALSE defers final close until the current write and cleanup have drained. */
gboolean ioc_recovery_drain(IocWindow *self);
void ioc_recovery_free(IocRecovery *recovery);
