#pragma once

#include <glib.h>

#define IOC_TEX_LIMIT 4096
#define IOC_TEX_SCALE 2
#define IOC_TEX_PRINT_EM 25

/* Local pipe protocol: logical pixels, then a scaled Cairo ARGB32 image. */
typedef struct {
    guint width, height, baseline;
} IocTexSize;

static inline gboolean ioc_tex_size_valid(IocTexSize size)
{
    return size.width && size.width <= 4096 && size.height && size.height <= 1024 &&
           size.baseline <= size.height && size.width * size.height <= 1024 * 1024;
}

/* Both pipe ends derive the same raster size from the measured box. Print
 * keeps the em-25 rounding, padding and baseline even at effective em 50.
 * A zero print budget denotes the ordinary, fixed-resolution preview. */
static inline guint ioc_tex_scale(IocTexSize size, gsize print_pixels)
{
    if (!ioc_tex_size_valid(size))
        return 0;
    if (!print_pixels)
        return IOC_TEX_SCALE;
    guint pixels = size.width * size.height * IOC_TEX_SCALE * IOC_TEX_SCALE;
    if (pixels > print_pixels)
        return 0;
    IocTexSize doubled = { size.width * 2, size.height * 2, size.baseline * 2 };
    return ioc_tex_size_valid(doubled) && pixels * 4 <= print_pixels ? 2 * IOC_TEX_SCALE : IOC_TEX_SCALE;
}
