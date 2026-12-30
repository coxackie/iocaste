#include "draft.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAGIC "IOCDRFT1"
#define ROOT "iocaste-drafts"
#define RECORD "record"
#define STAGE ".stage"
#define DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define MAX_ENTRIES 128u

struct IocDraftStore {
    int runtime;
    int root;
};

struct IocDraft {
    IocDraftStore *store;
    char *id;
    int fd;
    int record; /* Pin the published inode against reuse; -1 before the first write. */
};

/* Fixed-width v1 header, integers big-endian. SHA-256 covers all preceding
 * fields and the exact JSON bytes. Detects corruption, not a hostile same UID. */
typedef struct {
    char magic[8];
    guint64 revision;
    guint64 timestamp_us;
    guint32 length;
    char id[36];
    char baseline[64];
    char origin[IOC_DRAFT_MAX_ORIGIN + 1];
    guint8 checksum[32];
} Header;

G_STATIC_ASSERT(sizeof(Header) == IOC_DRAFT_MAX_RECORD - IOC_DRAFT_MAX_JSON);

static gboolean fail(GError **error, GIOErrorEnum code, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, code, message);
    return FALSE;
}

static gboolean io_error(GError **error, const char *operation)
{
    int code = errno;
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code), "%s: %s", operation, g_strerror(code));
    return FALSE;
}

static gboolean unsafe(GError **error)
{
    return fail(error, G_IO_ERROR_PERMISSION_DENIED, "Unsafe draft storage or permissions");
}

static gboolean invalid(GError **error)
{
    return fail(error, G_IO_ERROR_INVALID_DATA, "Invalid draft record");
}

static gboolean full(GError **error)
{
    return fail(error, G_IO_ERROR_NO_SPACE, "Draft storage limit reached");
}

static gboolean private_dir(const struct stat *st)
{
    return S_ISDIR(st->st_mode) && st->st_uid == getuid() && (st->st_mode & 07777) == 0700;
}

static gboolean private_file(const struct stat *st)
{
    return S_ISREG(st->st_mode) && st->st_uid == getuid() && (st->st_mode & 07777) == 0600 &&
           st->st_nlink == 1;
}

static gboolean same(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static gboolean check_dir(int fd, GError **error)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return io_error(error, "Checking draft directory");
    return private_dir(&st) || unsafe(error);
}

static gboolean check_binding(int parent, const char *name, int fd, GError **error)
{
    struct stat named, opened;
    if (fstatat(parent, name, &named, AT_SYMLINK_NOFOLLOW) < 0 || fstat(fd, &opened) < 0)
        return io_error(error, "Checking draft directory identity");
    return (private_dir(&named) && same(&named, &opened)) || unsafe(error);
}

static IocDraftStore *open_store(const char *path, gboolean test, GError **error)
{
    if (!path || path[0] != '/' || getuid() != geteuid() || getgid() != getegid()) {
        unsafe(error);
        return NULL;
    }
    g_autofd int runtime = open("/", DIR_FLAGS);
    g_auto(GStrv) parts = g_strsplit(path + 1, "/", -1);
    for (guint i = 0; parts[i]; i++) {
        if (!*parts[i] || g_str_equal(parts[i], ".") || g_str_equal(parts[i], "..")) {
            unsafe(error);
            return NULL;
        }
        if (runtime < 0)
            break;
        int next = openat(runtime, parts[i], DIR_FLAGS);
        close(runtime);
        runtime = next;
        if (!test && runtime >= 0 && parts[i + 1]) {
            struct stat st;
            if (fstat(runtime, &st) < 0 || st.st_uid != 0 || (st.st_mode & 0022)) {
                unsafe(error);
                return NULL;
            }
        }
    }
    if (runtime < 0) {
        io_error(error, "Opening runtime directory");
        return NULL;
    }
    if (!check_dir(runtime, error))
        return NULL;
    if (mkdirat(runtime, ROOT, 0700) < 0 && errno != EEXIST) {
        io_error(error, "Creating draft storage");
        return NULL;
    }
    g_autofd int root = openat(runtime, ROOT, DIR_FLAGS);
    if (root < 0) {
        io_error(error, "Opening draft storage");
        return NULL;
    }
    if (!check_dir(root, error))
        return NULL;
    IocDraftStore *store = g_atomic_rc_box_new(IocDraftStore);
    store->runtime = g_steal_fd(&runtime);
    store->root = g_steal_fd(&root);
    return store;
}

IocDraftStore *ioc_draft_store_open(GError **error)
{
    g_autofree char *expected = g_strdup_printf("/run/user/%u", (unsigned)getuid());
    if (g_strcmp0(g_getenv("XDG_RUNTIME_DIR"), expected)) {
        unsafe(error);
        return NULL;
    }
    return open_store(expected, FALSE, error);
}

IocDraftStore *ioc_draft_store_open_for_test(const char *runtime, GError **error)
{
    return open_store(runtime, TRUE, error);
}

static void close_store(gpointer data)
{
    IocDraftStore *store = data;
    close(store->root);
    close(store->runtime);
}

IocDraftStore *ioc_draft_store_ref(IocDraftStore *store)
{
    return g_atomic_rc_box_acquire(store);
}

void ioc_draft_store_free(IocDraftStore *store)
{
    if (store)
        g_atomic_rc_box_release_full(store, close_store);
}

/* A fresh open file description per operation: dup() would share flock and
 * directory offsets across workers. Never wait for a lease under this lock. */
static int lock_root(IocDraftStore *store, GError **error)
{
    g_autofd int fd = openat(store->root, ".", DIR_FLAGS);
    if (fd < 0 || flock(fd, LOCK_EX) < 0) {
        io_error(error, "Locking draft storage");
        return -1;
    }
    if (!check_dir(store->runtime, error) || !check_binding(store->runtime, ROOT, fd, error))
        return -1;
    return g_steal_fd(&fd);
}

/* Only these two fixed names participate in a lease. Never follow links or
 * open an unverified device/FIFO. Missing is distinct from a failed stat. */
static gboolean lookup(int fd, const char *name, struct stat *st, GError **error)
{
    if (fstatat(fd, name, st, AT_SYMLINK_NOFOLLOW) == 0)
        return TRUE;
    if (errno != ENOENT)
        return io_error(error, "Checking draft entry");
    *st = (struct stat){0};
    return TRUE;
}

static int open_record(int dir, const char *name, const struct stat *expected, GError **error)
{
    if (!private_file(expected)) {
        unsafe(error);
        return -1;
    }
    g_autofd int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) {
        io_error(error, "Opening draft record");
        return -1;
    }
    if (!private_file(&st) || !same(&st, expected) || st.st_size != expected->st_size) {
        unsafe(error);
        return -1;
    }
    return g_steal_fd(&fd);
}

static int lock_lease(IocDraft *draft, GError **error)
{
    if (draft->fd < 0) {
        fail(error, G_IO_ERROR_CLOSED, "Draft was discarded");
        return -1;
    }
    g_autofd int root = lock_root(draft->store, error);
    struct stat st;
    if (root < 0 || !check_binding(root, draft->id, draft->fd, error) ||
        !lookup(draft->fd, RECORD, &st, error))
        return -1;
    if (st.st_nlink && !private_file(&st)) {
        unsafe(error);
        return -1;
    }
    struct stat pinned = {0};
    if (draft->record >= 0 && fstat(draft->record, &pinned) < 0) {
        io_error(error, "Checking draft record");
        return -1;
    }
    if (!same(&pinned, &st)) {
        fail(error, G_IO_ERROR_WRONG_ETAG, "Draft record was replaced");
        return -1;
    }
    return g_steal_fd(&root);
}

static IocDraft *claim(IocDraftStore *store, int root, const char *id, GError **error)
{
    g_autofd int fd = openat(root, id, DIR_FLAGS);
    if (fd < 0) {
        io_error(error, "Opening draft directory");
        return NULL;
    }
    if (!check_dir(fd, error))
        return NULL;
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno == EWOULDBLOCK)
            fail(error, G_IO_ERROR_BUSY, "Draft already in use");
        else
            io_error(error, "Locking draft");
        return NULL;
    }
    struct stat st;
    if (!check_binding(root, id, fd, error) || !lookup(fd, RECORD, &st, error))
        return NULL;
    int record = st.st_nlink ? open_record(fd, RECORD, &st, error) : -1;
    if (st.st_nlink && record < 0)
        return NULL;
    IocDraft *draft = g_new0(IocDraft, 1);
    draft->store = g_atomic_rc_box_acquire(store);
    draft->fd = g_steal_fd(&fd);
    draft->id = g_strdup(id);
    draft->record = record;
    return draft;
}

IocDraft *ioc_draft_claim(IocDraftStore *store, const char *id, GError **error)
{
    if (!id || !g_uuid_string_is_valid(id)) {
        fail(error, G_IO_ERROR_INVALID_ARGUMENT, "Invalid draft ID");
        return NULL;
    }
    g_autofd int root = lock_root(store, error);
    return root < 0 ? NULL : claim(store, root, id, error);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(DIR, closedir)

static DIR *open_dir(int root, GError **error)
{
    g_autofd int fd = openat(root, ".", DIR_FLAGS);
    DIR *dir = fd < 0 ? NULL : fdopendir(fd);
    if (!dir) {
        io_error(error, "Listing draft storage");
        return NULL;
    }
    g_steal_fd(&fd);
    return dir;
}

/* Bound work even for a damaged store with many empty or foreign entries.
 * Quota checks fail closed; recovery can still offer a partial result. */
static GPtrArray *list_ids(int root, guint limit, guint *skipped, GError **error)
{
    g_autoptr(DIR) dir = open_dir(root, error);
    if (!dir)
        return NULL;
    g_autoptr(GPtrArray) ids = g_ptr_array_new_with_free_func(g_free);
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(dir);
        if (!item) {
            if (errno) {
                io_error(error, "Reading draft directory");
                return NULL;
            }
            break;
        }
        const char *id = item->d_name;
        if (g_str_equal(id, ".") || g_str_equal(id, ".."))
            continue;
        if (!limit) {
            if (!skipped) {
                full(error);
                return NULL;
            }
            (*skipped)++;
            break;
        }
        limit--;
        if (g_uuid_string_is_valid(id))
            g_ptr_array_add(ids, g_strdup(id));
    }
    return g_steal_pointer(&ids);
}

IocDraft *ioc_draft_create(IocDraftStore *store, GError **error)
{
    g_autofd int root = lock_root(store, error);
    if (root < 0)
        return NULL;
    g_autoptr(GPtrArray) ids = list_ids(root, MAX_ENTRIES - 1, NULL, error);
    if (!ids)
        return NULL;
    g_autofree char *id = g_uuid_string_random();
    if (mkdirat(root, id, 0700) < 0) {
        io_error(error, "Creating draft directory");
        return NULL;
    }
    IocDraft *draft = claim(store, root, id, error);
    if (!draft)
        unlinkat(root, id, AT_REMOVEDIR);
    return draft;
}

const char *ioc_draft_id(const IocDraft *draft)
{
    return draft->id;
}

void ioc_draft_free(IocDraft *draft)
{
    if (!draft)
        return;
    if (draft->record >= 0)
        close(draft->record);
    if (draft->fd >= 0)
        close(draft->fd);
    ioc_draft_store_free(draft->store);
    g_free(draft->id);
    g_free(draft);
}

static gboolean remove_orphan(IocDraft *draft, GError **error)
{
    struct stat st;
    if (!lookup(draft->fd, STAGE, &st, error))
        return FALSE;
    if (!st.st_nlink)
        return TRUE;
    if (!private_file(&st))
        return unsafe(error);
    return unlinkat(draft->fd, STAGE, 0) == 0 || io_error(error, "Removing unfinished draft");
}

gboolean ioc_draft_discard(IocDraft *draft, GError **error)
{
    g_autofd int root = lock_lease(draft, error);
    if (root < 0 || !remove_orphan(draft, error))
        return FALSE;
    if (draft->record >= 0) {
        if (unlinkat(draft->fd, RECORD, 0) < 0)
            return io_error(error, "Removing draft");
        close(g_steal_fd(&draft->record));
    }
    if (unlinkat(root, draft->id, AT_REMOVEDIR) < 0)
        return io_error(error, "Removing draft directory");
    close(g_steal_fd(&draft->fd));
    close(g_steal_fd(&root));
    return fsync(draft->store->root) == 0 || io_error(error, "Syncing draft storage");
}

/* An inconclusive check keeps the pin, never authorizes a deletion. */
static gboolean still_named(int dir, const char *name, int fd)
{
    struct stat pinned, named;
    return fstat(fd, &pinned) < 0 || !lookup(dir, name, &named, NULL) || same(&pinned, &named);
}

gboolean ioc_draft_record_pending(const IocDraft *draft)
{
    /* Unlink closes the pin before directory removal and sync. A failure in
     * either of those later steps must not resurrect a retired publication. */
    return draft->record >= 0 && still_named(draft->store->runtime, ROOT, draft->store->root) &&
           still_named(draft->store->root, draft->id, draft->fd) && still_named(draft->fd, RECORD, draft->record);
}

/* A replacement occupies one slot but both files count against the byte cap.
 * Invalid regular records and orphan stages still cost space. */
static gboolean fits(int root, const char *id, gsize size, GError **error)
{
    g_autoptr(GPtrArray) ids = list_ids(root, MAX_ENTRIES, NULL, error);
    if (!ids)
        return FALSE;
    guint records = 0;
    gsize remaining = IOC_DRAFT_MAX_TOTAL - size;
    for (guint i = 0; i < ids->len; i++) {
        const char *name = g_ptr_array_index(ids, i);
        struct stat st;
        if (!lookup(root, name, &st, error))
            return FALSE;
        if (!private_dir(&st))
            continue;
        g_autofd int dir = openat(root, name, DIR_FLAGS);
        if (dir < 0)
            return io_error(error, "Checking draft quota");
        if (!check_binding(root, name, dir, error))
            return FALSE;
        gboolean occupied = g_str_equal(id, name);
        const char *files[] = { RECORD, STAGE };
        for (guint j = 0; j < G_N_ELEMENTS(files); j++) {
            if (!lookup(dir, files[j], &st, error))
                return FALSE;
            if (S_ISREG(st.st_mode)) {
                if (st.st_size < 0 || (guint64)st.st_size > remaining)
                    return full(error);
                remaining -= st.st_size;
                occupied = TRUE;
            }
        }
        if (occupied && ++records > IOC_DRAFT_MAX_RECORDS)
            return full(error);
    }
    return TRUE;
}

/* Reserve the entire logical size under the short root lock. Data transfer,
 * checksumming and syncing run with only the per-document lease held. */
static int reserve(IocDraft *draft, gsize size, struct stat *staged, GError **error)
{
    g_autofd int root = lock_lease(draft, error);
    if (root < 0 || !remove_orphan(draft, error) || !fits(root, draft->id, size, error))
        return -1;
    g_autofd int fd = openat(draft->fd, STAGE, O_WRONLY | O_NOFOLLOW | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        io_error(error, "Creating draft stage");
        return -1;
    }
    if (ftruncate(fd, size) < 0 || fstat(fd, staged) < 0)
        io_error(error, "Reserving draft space");
    else if (!private_file(staged))
        unsafe(error);
    else
        return g_steal_fd(&fd);
    unlinkat(draft->fd, STAGE, 0);
    return -1;
}

static gboolean publish(IocDraft *draft, int writer, const struct stat *staged, GError **error)
{
    /* Pin the inode across close and rename, but check the writer's close
     * result before making anything visible. */
    g_autofd int record = open_record(draft->fd, STAGE, staged, error);
    if (close(writer) < 0 && record >= 0)
        return io_error(error, "Closing draft");
    if (record < 0)
        return FALSE;
    g_autofd int root = lock_lease(draft, error);
    struct stat st;
    if (root < 0 || !lookup(draft->fd, STAGE, &st, error))
        return FALSE;
    if (!private_file(&st) || !same(staged, &st) || st.st_size != staged->st_size)
        return unsafe(error);
    unsigned flags = draft->record >= 0 ? 0 : RENAME_NOREPLACE;
    if (renameat2(draft->fd, STAGE, draft->fd, RECORD, flags) < 0)
        return io_error(error, "Publishing draft");
    if (draft->record >= 0)
        close(draft->record);
    draft->record = g_steal_fd(&record);
    return TRUE;
}

static void checksum(const Header *header, const char *json, gsize length, guint8 digest[32])
{
    g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(sum, (const guint8 *)header, G_STRUCT_OFFSET(Header, checksum));
    g_checksum_update(sum, (const guint8 *)json, length);
    gsize n = 32;
    g_checksum_get_digest(sum, digest, &n);
}

static gboolean hex_digest(const char *text)
{
    for (guint i = 0; i < 64; i++)
        if (!g_ascii_isxdigit(text[i]))
            return FALSE;
    return TRUE;
}

/* Cheap framing check only. The notebook parser owns JSON syntax and schema. */
static gboolean framed(const char *json, gsize length)
{
    if (!json || !g_utf8_validate(json, length, NULL))
        return FALSE;
    while (length && g_ascii_isspace(*json)) {
        json++;
        length--;
    }
    while (length && g_ascii_isspace(json[length - 1]))
        length--;
    return length >= 2 && *json == '{' && json[length - 1] == '}';
}

static gboolean write_all(int fd, const void *data, gsize size, GError **error)
{
    const char *p = data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return io_error(error, "Writing draft");
        p += n;
        size -= n;
    }
    return TRUE;
}

gboolean ioc_draft_write(IocDraft *draft, const char *json, gsize length, guint64 revision,
                         const char *origin, const char *baseline_sha256, GError **error)
{
    if (length > IOC_DRAFT_MAX_JSON)
        return fail(error, G_IO_ERROR_MESSAGE_TOO_LARGE, "Draft exceeds record limit");
    if (!framed(json, length))
        return invalid(error);
    Header header = { .revision = GUINT64_TO_BE(revision),
                      .timestamp_us = GUINT64_TO_BE(g_get_real_time()), .length = GUINT32_TO_BE(length) };
    memcpy(header.magic, MAGIC, sizeof header.magic);
    memcpy(header.id, draft->id, sizeof header.id);
    if (origin) {
        gsize n = strnlen(origin, sizeof header.origin);
        if (n == sizeof header.origin || !g_utf8_validate(origin, n, NULL))
            return fail(error, G_IO_ERROR_INVALID_ARGUMENT, "Invalid draft origin label");
        memcpy(header.origin, origin, n);
    }
    if (baseline_sha256) {
        if (strnlen(baseline_sha256, 65) != 64 || !hex_digest(baseline_sha256))
            return fail(error, G_IO_ERROR_INVALID_ARGUMENT, "Invalid draft baseline digest");
        memcpy(header.baseline, baseline_sha256, sizeof header.baseline);
    }
    checksum(&header, json, length, header.checksum);
    struct stat staged;
    g_autofd int fd = reserve(draft, sizeof header + length, &staged, error);
    if (fd < 0)
        return FALSE;
    gboolean ok = write_all(fd, &header, sizeof header, error) && write_all(fd, json, length, error);
    if (ok && fsync(fd) < 0)
        ok = io_error(error, "Syncing draft");
    if (!ok || !publish(draft, g_steal_fd(&fd), &staged, error)) {
        struct stat st;
        if (lookup(draft->fd, STAGE, &st, NULL) && same(&st, &staged))
            unlinkat(draft->fd, STAGE, 0);
        return FALSE;
    }
    return fsync(draft->fd) == 0 || io_error(error, "Syncing published draft directory");
}

static gboolean read_all(int fd, off_t offset, void *data, gsize size, GError **error)
{
    char *p = data;
    while (size) {
        ssize_t n = pread(fd, p, size, offset);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return io_error(error, "Reading draft");
        if (!n)
            return invalid(error);
        offset += n;
        p += n;
        size -= n;
    }
    return TRUE;
}

static IocDraftRecord *read_record(int fd, const char *id, gsize *budget, GError **error)
{
    struct stat st;
    if (fstat(fd, &st) < 0) {
        io_error(error, "Checking draft size");
        return NULL;
    }
    Header header;
    if (st.st_size < (off_t)sizeof header || st.st_size > IOC_DRAFT_MAX_RECORD ||
        (guint64)st.st_size > *budget) {
        invalid(error);
        return NULL;
    }
    *budget -= st.st_size;
    if (!read_all(fd, 0, &header, sizeof header, error))
        return NULL;
    gsize length = GUINT32_FROM_BE(header.length);
    guint64 timestamp = GUINT64_FROM_BE(header.timestamp_us);
    if (memcmp(header.magic, MAGIC, sizeof header.magic) || memcmp(header.id, id, sizeof header.id) ||
        !timestamp || timestamp > G_MAXINT64 || length != (gsize)st.st_size - sizeof header ||
        !memchr(header.origin, 0, sizeof header.origin) || !g_utf8_validate(header.origin, -1, NULL) ||
        (header.baseline[0] && !hex_digest(header.baseline))) {
        invalid(error);
        return NULL;
    }
    g_autofree char *json = g_try_malloc(length + 1);
    if (!json) {
        fail(error, G_IO_ERROR_NO_SPACE, "Insufficient memory to read draft");
        return NULL;
    }
    if (!read_all(fd, sizeof header, json, length, error))
        return NULL;
    json[length] = 0;
    guint8 digest[32];
    checksum(&header, json, length, digest);
    if (memcmp(header.checksum, digest, sizeof digest) || !framed(json, length)) {
        invalid(error);
        return NULL;
    }
    IocDraftRecord *record = g_new0(IocDraftRecord, 1);
    record->revision = GUINT64_FROM_BE(header.revision);
    record->timestamp_us = timestamp;
    record->length = length;
    record->json = g_steal_pointer(&json);
    if (header.origin[0])
        record->origin = g_strdup(header.origin);
    if (header.baseline[0])
        record->baseline_sha256 = g_strndup(header.baseline, sizeof header.baseline);
    return record;
}

static IocDraftRecord *load(IocDraft *draft, gsize *budget, GError **error)
{
    g_autofd int root = lock_lease(draft, error);
    if (root < 0)
        return NULL;
    close(g_steal_fd(&root));
    if (draft->record < 0) {
        fail(error, G_IO_ERROR_NOT_FOUND, "No published draft");
        return NULL;
    }
    return read_record(draft->record, draft->id, budget, error);
}

IocDraftRecord *ioc_draft_load(IocDraft *draft, GError **error)
{
    gsize budget = IOC_DRAFT_MAX_RECORD;
    return load(draft, &budget, error);
}

void ioc_draft_record_free(IocDraftRecord *record)
{
    if (!record)
        return;
    g_free(record->baseline_sha256);
    g_free(record->origin);
    g_free(record->json);
    g_free(record);
}

static gboolean only_stage(int fd)
{
    g_autoptr(DIR) dir = open_dir(fd, NULL);
    if (!dir)
        return FALSE;
    gboolean found = FALSE;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry)
            return !errno && found;
        const char *name = entry->d_name;
        if (g_str_equal(name, ".") || g_str_equal(name, ".."))
            continue;
        if (found || !g_str_equal(name, STAGE))
            return FALSE;
        found = TRUE;
    }
}

/* A private filename alone isn't proof of an interrupted first checkpoint.
 * Pin and verify the complete v1 record without holding the root lock, then
 * recheck the directory bindings, absence of a publication and stage identity
 * under both locks. Never use discard here: it can remove a publication. */
static gboolean reclaim_stage(IocDraft *draft, const struct stat *expected, gsize *budget, guint *skipped)
{
    g_autofd int fd = open_record(draft->fd, STAGE, expected, NULL);
    if (fd < 0)
        return FALSE;
    g_autoptr(IocDraftRecord) record = read_record(fd, draft->id, budget, NULL);
    if (!record)
        return FALSE;
    g_autofd int root = lock_lease(draft, NULL);
    struct stat st;
    if (root < 0 || !only_stage(draft->fd) || !lookup(draft->fd, STAGE, &st, NULL) ||
        !private_file(&st) || !same(expected, &st) || expected->st_size != st.st_size ||
        expected->st_ctim.tv_sec != st.st_ctim.tv_sec || expected->st_ctim.tv_nsec != st.st_ctim.tv_nsec ||
        unlinkat(draft->fd, STAGE, 0) < 0)
        return FALSE;
    if (!check_binding(root, draft->id, draft->fd, NULL) || unlinkat(root, draft->id, AT_REMOVEDIR) < 0)
        (*skipped)++;
    return TRUE;
}

static GPtrArray *scan(IocDraftStore *store, gboolean reclaim, IocDraftScan *summary, GError **error)
{
    *summary = (IocDraftScan){0};
    g_autofd int root = lock_root(store, error);
    if (root < 0)
        return NULL;
    g_autoptr(GPtrArray) ids = list_ids(root, MAX_ENTRIES, &summary->skipped, error);
    if (!ids)
        return NULL;
    close(g_steal_fd(&root));
    GPtrArray *found = g_ptr_array_new_with_free_func((GDestroyNotify)ioc_draft_free);
    /* Damaged stages must not consume the read budget for published drafts. */
    gsize budget = IOC_DRAFT_MAX_TOTAL, stage_budget = IOC_DRAFT_MAX_TOTAL;
    for (guint i = 0; i < ids->len; i++) {
        g_autoptr(GError) local = NULL;
        g_autoptr(IocDraft) draft = ioc_draft_claim(store, g_ptr_array_index(ids, i), &local);
        if (!draft) {
            if (!g_error_matches(local, G_IO_ERROR, G_IO_ERROR_BUSY) &&
                !g_error_matches(local, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
                summary->skipped++;
            continue;
        }
        if (reclaim || draft->record < 0) {
            struct stat st;
            if (!lookup(draft->fd, STAGE, &st, NULL))
                summary->skipped++;
            else if (st.st_nlink) {
                if (reclaim && draft->record < 0 && reclaim_stage(draft, &st, &stage_budget, &summary->skipped))
                    summary->reclaimed++;
                else
                    summary->retained++;
            }
        }
        if (draft->record < 0)
            continue;
        g_autoptr(IocDraftRecord) record = found->len < IOC_DRAFT_MAX_RECORDS ? load(draft, &budget, NULL) : NULL;
        if (record)
            g_ptr_array_add(found, g_steal_pointer(&draft));
        else
            summary->skipped++;
    }
    if (summary->reclaimed && fsync(store->root) < 0)
        summary->skipped++;
    return found;
}

GPtrArray *ioc_draft_scan(IocDraftStore *store, guint *skipped, GError **error)
{
    IocDraftScan summary;
    GPtrArray *found = scan(store, FALSE, &summary, error);
    if (skipped)
        *skipped = summary.skipped + summary.retained;
    return found;
}

GPtrArray *ioc_draft_scan_startup(IocDraftStore *store, IocDraftScan *summary, GError **error)
{
    return scan(store, TRUE, summary, error);
}
