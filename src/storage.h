#pragma once

#include <gio/gio.h>
#include <sys/stat.h>

typedef enum {
    IOC_WRITE_FAILED,
    IOC_WRITE_PUBLISHED,
    IOC_WRITE_UNCERTAIN, /* Renamed, but directory sync or final identity check failed. */
} IocWriteResult;

/* Notebook saves distinguish a failed comparison from a verified match that
 * cannot be replaced. A known mismatch still uses G_IO_ERROR_WRONG_ETAG. */
#define IOC_STORAGE_ERROR (ioc_storage_error_quark())
GQuark ioc_storage_error_quark(void);
typedef enum { IOC_STORAGE_UNVERIFIED } IocStorageError;

char *ioc_read_notebook(const char *path, gsize *length, struct stat *source, GError **error);
/* Verify a clean save against cooperating replacements without rewriting it. */
gboolean ioc_verify_original(const char *path, const char *expected, GError **error);
/* A NULL expected snapshot means create-only. Record the published inode
 * after rename, even if directory sync subsequently fails. */
IocWriteResult ioc_write_atomic(const char *path, const char *json, const char *expected,
                                struct stat *published, GError **error);
/* NULL creates only. Otherwise the entry must still match the pre-render lstat. */
IocWriteResult ioc_write_bytes(const char *path, GBytes *bytes, const struct stat *selected, GError **error);
