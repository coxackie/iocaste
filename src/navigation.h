#pragma once

#include "window.h"

/* User navigation, unlike structural selection, may finish in a later batch. */
void ioc_editor_jump(IocWindow *self, guint index);
/* Return keyboard focus without changing the selection or viewport. */
void ioc_editor_refocus_in_place(IocWindow *self);
void ioc_editor_toggle_member(IocWindow *self, guint index);
void ioc_editor_add_range(IocWindow *self, guint index);
void ioc_editor_line_numbers(IocWindow *self, gboolean enabled);
void ioc_editor_toggle_outputs(IocWindow *self);

/* For destinations with their own reveal/focus behavior. On FALSE the caller
 * can proceed synchronously. Otherwise ready runs once, unless superseded. */
typedef void (*IocJumpReady)(IocWindow *self, guint index);
gboolean ioc_editor_defer_jump(IocWindow *self, guint index, IocJumpReady ready);
/* Supersede any navigation, including deferred match scrolling. */
void ioc_editor_cancel_jump(IocWindow *self);
/* Find scrolls to the actual match and may keep keyboard focus in its bar. */
void ioc_editor_reveal_match(IocWindow *self, guint index, gboolean outputs, gboolean focus);
