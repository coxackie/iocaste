#pragma once

#include "notebook.h"
#include "storage.h"

/* Synchronous, offline worker API. Borrow an independent notebook snapshot;
 * neither call saves or rebases it. FALSE omits code inputs, not their outputs.
 * The returned UTF-8 HTML is owned by the caller. */
char *ioc_report_html(const IocNotebook *snapshot, gboolean include_code, GError **error);

/* Only creates a new local .html file. IOC_WRITE_UNCERTAIN means the report
 * was published but the directory sync failed. */
IocWriteResult ioc_report_write(const IocNotebook *snapshot, GFile *destination,
                                gboolean include_code, GError **error);
