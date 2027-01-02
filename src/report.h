#pragma once

#include "deck.h"
#include "storage.h"

typedef enum { IOC_REPORT_PDF, IOC_REPORT_HTML } IocReportFormat;
typedef enum { IOC_REPORT_ALL, IOC_REPORT_NO_CODE, IOC_REPORT_RESULTS } IocReportContent;
typedef enum { IOC_PAPER_A4, IOC_PAPER_LETTER } IocPaper;

typedef struct {
    const guint *levels; /* One heading level per cell of the same snapshot. */
    guint count, depth;
    gboolean headings, handout;
    IocDeckCode code;
} IocSlidePdf;

/* Worker inputs borrowed for the duration of the call, independent of GTK.
 * NULL indices and zero count select the entire snapshot. Otherwise supply
 * strictly increasing zero-based indices in that snapshot, never a live range. */
typedef struct {
    IocReportFormat format;
    IocReportContent content;
    const guint *indices;
    guint count;
    const char *title, *author;  /* Optional UTF-8; absent title uses the basename. */
    IocPaper paper;
    gboolean landscape;
    guint margin_mm;  /* 10–35, or zero for the default (20). */
    const struct stat *confirmed_pdf;  /* Borrowed, explicitly approved identity; NULL creates only. */
    const IocSlidePdf *slides;  /* Whole-deck PDF instead of a continuous report. */
} IocReportOptions;

/* Synchronous and offline. Returned document bytes belong to the caller.
 * Cancellation stops generation, not a publication already in progress. */
GBytes *ioc_report_render(const IocNotebook *snapshot, const IocReportOptions *options,
                          GCancellable *cancel, GError **error);
/* TRUE needs confirmation. FALSE without an error means create-only. */
gboolean ioc_report_pdf_candidate(const IocNotebook *snapshot, GFile *destination,
                                  struct stat *candidate, GError **error);
IocWriteResult ioc_report_publish(const IocNotebook *snapshot, GFile *destination,
                                  const IocReportOptions *options, GCancellable *cancel, GError **error);

/* Whole-notebook HTML shortcuts. FALSE omits code inputs, not their outputs. */
char *ioc_report_html(const IocNotebook *snapshot, gboolean include_code, GError **error);
IocWriteResult ioc_report_write(const IocNotebook *snapshot, GFile *destination,
                                gboolean include_code, GError **error);
