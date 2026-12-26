#pragma once

#include "window.h"

GtkWidget *ioc_quick_bar_wrap(IocWindow *self);
void ioc_quick_bar_layout(IocWindow *self);
void ioc_quick_bar_clear(IocWindow *self);
void ioc_quick_bar_update(IocWindow *self, gboolean ready);
