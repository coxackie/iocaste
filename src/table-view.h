#pragma once

#include <gtk/gtk.h>
#include "table.h"

/* Takes ownership of the snapshot. Mount only on explicit user request. */
GtkWidget *ioc_table_view_new(IocTable *table);
