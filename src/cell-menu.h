#pragma once

#include "window.h"

void ioc_cell_menu_setup(IocWindow *self);

/* The anchor is in relative_to's coordinates; only the card owns the popup. */
void ioc_cell_menu_popup(IocWindow *self, GtkWidget *card, GtkWidget *relative_to, double x, double y);
