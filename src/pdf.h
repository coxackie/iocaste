#pragma once

#include "report.h"
#include "report-media.h"
#include "table.h"
#include <pango/pangocairo.h>

#define IOC_PDF_MAX_PAGES 2000u

/* Private to a single export worker. Page coordinates and sizes are points.
 * The first failure stops layout; finish transfers the error, not a partial file. */
typedef struct {
    cairo_surface_t *surface;
    cairo_t *cr;
    PangoContext *context;
    GByteArray *bytes;
    IocReportMedia *media;
    const char *title;
    double left, top, width, bottom, y;
    guint page;
    guint slide, cell;  /* One-based for slide diagnostics; zero in ordinary reports. */
    GPtrArray *steps;
    int outlines[6];
    char *heading;
    PangoAttrList *heading_attrs;
    guint heading_level;
    double heading_indent;
    GError *error;
} IocPdf;

typedef enum {
    IOC_PDF_BODY, IOC_PDF_CODE, IOC_PDF_OUTPUT, IOC_PDF_HEADING, IOC_PDF_LABEL,
    IOC_PDF_NOTE, IOC_PDF_QUOTE
} IocPdfStyle;

IocPdf *ioc_pdf_new(const IocReportOptions *options, const char *title, IocReportMedia *media);
void ioc_pdf_free(IocPdf *pdf);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocPdf, ioc_pdf_free)
GBytes *ioc_pdf_finish(IocPdf *pdf, GError **error);
gboolean ioc_pdf_ok(IocPdf *pdf);
/* Record only newly visible material. The last step emits the complete slide sequence. */
void ioc_pdf_begin_step(IocPdf *pdf);
void ioc_pdf_end_step(IocPdf *pdf, gboolean last);
/* Reserve space at the current position (or advance a page); does not advance y. */
gboolean ioc_pdf_fit(IocPdf *pdf, double height);

void ioc_pdf_text(IocPdf *pdf, const char *text, IocPdfStyle style, guint level,
                  double indent, PangoAttrList *attrs);
void ioc_pdf_figure(IocPdf *pdf, const IocFigure *figure, const char *label, const char *note);
/* The attribute retains the texture. The caller assigns byte offsets. */
PangoAttribute *ioc_pdf_inline(const IocFigure *figure);
void ioc_pdf_source(IocPdf *pdf, const GString *source);
void ioc_pdf_markdown(IocPdf *pdf, const GString *source, yyjson_val *attachments);
void ioc_pdf_table(IocPdf *pdf, const IocTable *table);
/* Borrowed Markdown attributes in row-major order (header first), and per-column alignment. */
G_GNUC_INTERNAL void ioc_pdf_styled_table(IocPdf *pdf, const IocTable *table, const GPtrArray *attrs,
                                          const PangoAlignment *align);
