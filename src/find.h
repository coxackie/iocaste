#pragma once

#include "window.h"

GtkWidget *ioc_find_setup(IocWindow *self);
void ioc_find_update(IocWindow *self, gboolean ready);
void ioc_find_interrupt_navigation(IocWindow *self);
void ioc_find_reset(IocWindow *self);
void ioc_find_free(IocWindow *self);
