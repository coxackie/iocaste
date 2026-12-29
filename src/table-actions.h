#pragma once

#include "table.h"

/* Only homogeneous, non-HTML columns with a well-defined local order. */
gboolean ioc_table_sortable(const IocTable *table, guint column);
int ioc_table_compare(const IocTableCell *a, const IocTableCell *b);

/* Source row ordinals in visible selection order, inclusive column range.
 * Caller owns returned text. No header row is added. */
char *ioc_table_delimited(const IocTable *table, const guint *rows, guint count,
                          guint first, guint last, char delimiter);
