#pragma once

#include <pango/pango.h>

static inline void ioc_add_attr(PangoAttrList *attrs, guint start, guint end, PangoAttribute *attr)
{
    attr->start_index = start;
    attr->end_index = end;
    pango_attr_list_insert(attrs, attr);
}
