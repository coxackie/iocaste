#pragma once

#include <gio/gio.h>
#include <sys/stat.h>

typedef enum {
    IOC_WRITE_FAILED,
    IOC_WRITE_PUBLISHED,
    IOC_WRITE_UNCERTAIN, /* Renamed, but directory sync or final identity check failed. */
} IocWriteResult;

/* Verify a clean save against cooperating replacements without rewriting it. */
gboolean ioc_verify_original(const char *path, const char *expected, GError **error);
/* A NULL expected snapshot means create-only, never unconditional overwrite. */
IocWriteResult ioc_write_atomic(const char *path, const char *json, const char *expected,
                                GError **error);
/* NULL creates only. Otherwise the entry must still match the pre-render lstat. */
IocWriteResult ioc_write_bytes(const char *path, GBytes *bytes, const struct stat *selected, GError **error);
