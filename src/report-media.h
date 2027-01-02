#pragma once

#include "notebook.h"
#include <gdk/gdk.h>

/* Per-export counters. Zero-initialize, then call ioc_report_media_init(). */
typedef struct {
    GCancellable *cancel;
    guint images, formulas;
    gsize pixels_left;
    gint64 deadline;
    gboolean slides;
} IocReportMedia;

/* Owned texture; logical size and baseline in PDF points, or CSS px for HTML. */
typedef struct {
    GdkTexture *texture;
    double width, height, baseline;
    gboolean animation, formula;
} IocFigure;

void ioc_report_media_init(IocReportMedia *media, GCancellable *cancel);
/* A positive width requests print media. Zero selects normal HTML dimensions. */
gboolean ioc_report_image(IocReportMedia *media, yyjson_val *data, double width, IocFigure *figure);
gboolean ioc_report_plot(IocReportMedia *media, yyjson_val *data, double width, IocFigure *figure);
gboolean ioc_report_math(IocReportMedia *media, const GString *tex, gboolean display,
                         double width, IocFigure *figure);
GString *ioc_report_payload(yyjson_val *value, gsize limit);
/* Borrowed Markdown attachment. Never open linked destinations. */
yyjson_val *ioc_report_attachment(yyjson_val *attachments, const char *src, gsize len);
