#pragma once

#include <gio/gio.h>

#define IOC_DRAFT_MAX_RECORD (32u * 1024 * 1024)
#define IOC_DRAFT_MAX_JSON (IOC_DRAFT_MAX_RECORD - 1184u)
#define IOC_DRAFT_MAX_ORIGIN 1023u
#define IOC_DRAFT_MAX_TOTAL (128u * 1024 * 1024)
#define IOC_DRAFT_MAX_RECORDS 32u

typedef struct IocDraftStore IocDraftStore;
typedef struct IocDraft IocDraft;

typedef struct {
    char *json; /* NUL-terminated; length excludes the terminator. */
    gsize length;
    guint64 revision;
    gint64 timestamp_us; /* Unix time */
    char *origin; /* Optional, untrusted display text; never a destination. */
    char *baseline_sha256; /* Optional hex digest of the original saved bytes. */
} IocDraftRecord;

/* Synchronous worker API. XDG_RUNTIME_DIR must be exactly /run/user/<uid>.
 * The test constructor substitutes an existing absolute private directory. */
IocDraftStore *ioc_draft_store_open(GError **error);
IocDraftStore *ioc_draft_store_open_for_test(const char *runtime, GError **error);
IocDraftStore *ioc_draft_store_ref(IocDraftStore *store);
void ioc_draft_store_free(IocDraftStore *store);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocDraftStore, ioc_draft_store_free)

/* Leases retain the store. Serialize all operations on each lease, including
 * disposal. Claim takes a UUID, not a path; an active lease gives G_IO_ERROR_BUSY.
 * Free only releases the lock. Explicit discard retires the lease; still free it. */
IocDraft *ioc_draft_create(IocDraftStore *store, GError **error);
IocDraft *ioc_draft_claim(IocDraftStore *store, const char *id, GError **error);
const char *ioc_draft_id(const IocDraft *draft);
gboolean ioc_draft_discard(IocDraft *draft, GError **error);
/* Worker only, after a failed discard. Keep the lease unless its publication
 * is known to be gone or displaced. A retry must still revalidate the lease. */
gboolean ioc_draft_record_pending(const IocDraft *draft);
void ioc_draft_free(IocDraft *draft);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocDraft, ioc_draft_free)

/* Pass already serialized notebook JSON and optional UTF-8 origin and/or
 * 64-digit hex baseline digest. Checks object framing and UTF-8, not syntax.
 * Oversize: G_IO_ERROR_MESSAGE_TOO_LARGE; quota including stages: NO_SPACE.
 * A directory sync failure can leave the complete new record visible. */
gboolean ioc_draft_write(IocDraft *draft, const char *json, gsize length, guint64 revision,
                         const char *origin, const char *baseline_sha256, GError **error);
IocDraftRecord *ioc_draft_load(IocDraft *draft, GError **error);
void ioc_draft_record_free(IocDraftRecord *record);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocDraftRecord, ioc_draft_record_free)

/* Owned array of owned, locked IocDraft pointers. Steal an element to keep its
 * lease. Empty and active entries are ignored; optional skipped counts unsafe,
 * corrupt, stage-only or over-budget entries, plus one if the 128-entry walk
 * was cut short.
 * Load and parse as a notebook before offering recovery. This inspection and
 * releasing the array are non-destructive. */
GPtrArray *ioc_draft_scan(IocDraftStore *store, guint *skipped, GError **error);

typedef struct {
    guint skipped; /* Other scan or cleanup problems, excluding retained stages. */
    guint reclaimed, retained;
} IocDraftScan;

/* Same ownership as inspection; summary is required. Only startup may reclaim
 * a verified, unpublished stage in an otherwise empty, exclusively claimed
 * lease. Never promote it. */
GPtrArray *ioc_draft_scan_startup(IocDraftStore *store, IocDraftScan *summary, GError **error);
