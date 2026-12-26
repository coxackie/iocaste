#pragma once

#include <glib.h>

#define IOC_TEX_LIMIT 4096
#define IOC_TEX_SCALE 2

/* Local pipe protocol: logical pixels, then a 2x Cairo ARGB32 image. */
typedef struct {
    guint width, height, baseline;
} IocTexSize;

static inline gboolean ioc_tex_size_valid(IocTexSize size)
{
    return size.width && size.width <= 4096 && size.height && size.height <= 1024 &&
           size.baseline <= size.height && size.width * size.height <= 1024 * 1024;
}
