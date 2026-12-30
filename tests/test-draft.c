#include "draft.h"

#include <fcntl.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static const char json[] = " \n{\"nbformat\":4,\"nbformat_minor\":5,\"cells\":[],"
                           "\"metadata\":{\"opaque\":[1.2300,1e400,\"π\\u0000\"]}}\n";
static const char newer[] = "{\"nbformat\":4,\"nbformat_minor\":5,\"cells\":[],\"metadata\":{}}";

static void remove_tree(gpointer data)
{
    g_autofree char *path = data;
    struct stat st;
    g_assert_cmpint(lstat(path, &st), ==, 0);
    if (!S_ISDIR(st.st_mode)) {
        g_assert_cmpint(unlink(path), ==, 0);
        return;
    }
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    g_assert_nonnull(dir);
    const char *name;
    while ((name = g_dir_read_name(dir)))
        remove_tree(g_build_filename(path, name, NULL));
    g_assert_cmpint(rmdir(path), ==, 0);
}

static const char *test_runtime(void)
{
    char *runtime = g_dir_make_tmp("iocaste-draft-XXXXXX", NULL);
    g_assert_nonnull(runtime);
    g_test_queue_destroy(remove_tree, runtime);
    return runtime;
}

static IocDraftStore *open_store(const char *runtime)
{
    g_autoptr(GError) error = NULL;
    IocDraftStore *store = ioc_draft_store_open_for_test(runtime, &error);
    g_assert_no_error(error);
    g_assert_nonnull(store);
    return store;
}

static IocDraft *create(IocDraftStore *store)
{
    g_autoptr(GError) error = NULL;
    IocDraft *draft = ioc_draft_create(store, &error);
    g_assert_no_error(error);
    g_assert_nonnull(draft);
    g_assert_true(g_uuid_string_is_valid(ioc_draft_id(draft)));
    return draft;
}

static void save(IocDraft *draft, const char *payload, guint64 rev, const char *origin)
{
    g_autoptr(GError) error = NULL;
    gboolean ok = ioc_draft_write(draft, payload, strlen(payload), rev, origin, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(ok);
}

static void check(IocDraft *draft, const char *payload, guint64 rev, const char *origin)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(IocDraftRecord) record = ioc_draft_load(draft, &error);
    g_assert_no_error(error);
    g_assert_nonnull(record);
    g_assert_cmpuint(record->length, ==, strlen(payload));
    g_assert_cmpmem(record->json, record->length + 1, payload, strlen(payload) + 1);
    g_assert_cmpuint(record->revision, ==, rev);
    g_assert_cmpint(record->timestamp_us, >, 0);
    g_assert_cmpstr(record->origin, ==, origin);
    g_assert_null(record->baseline_sha256);
}

static GPtrArray *scan(IocDraftStore *store, guint count, guint skipped)
{
    g_autoptr(GError) error = NULL;
    guint n = G_MAXUINT;
    GPtrArray *found = ioc_draft_scan(store, &n, &error);
    g_assert_no_error(error);
    g_assert_nonnull(found);
    g_assert_cmpuint(found->len, ==, count);
    g_assert_cmpuint(n, ==, skipped);
    return found;
}

static GPtrArray *startup(IocDraftStore *store, guint count, guint skipped, guint reclaimed, guint retained)
{
    g_autoptr(GError) error = NULL;
    IocDraftScan summary;
    GPtrArray *found = ioc_draft_scan_startup(store, &summary, &error);
    g_assert_no_error(error);
    g_assert_nonnull(found);
    g_assert_cmpuint(found->len, ==, count);
    g_assert_cmpuint(summary.skipped, ==, skipped);
    g_assert_cmpuint(summary.reclaimed, ==, reclaimed);
    g_assert_cmpuint(summary.retained, ==, retained);
    return found;
}

static char *directory(const char *runtime, IocDraft *draft)
{
    return g_build_filename(runtime, "iocaste-drafts", ioc_draft_id(draft), NULL);
}

static void assert_mode(const char *path, mode_t expected)
{
    struct stat st;
    g_assert_cmpint(lstat(path, &st), ==, 0);
    g_assert_cmpuint(st.st_uid, ==, getuid());
    g_assert_cmpuint(st.st_mode & 07777, ==, expected);
}

static void runtime_policy(void)
{
    const char *runtime = test_runtime();
    g_autofree char *root = g_build_filename(runtime, "iocaste-drafts", NULL);
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_draft_store_open(&error)); /* Unset in main, never the user's runtime. */
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_setenv("XDG_RUNTIME_DIR", runtime, TRUE);
    g_assert_null(ioc_draft_store_open(NULL));
    g_unsetenv("XDG_RUNTIME_DIR");
    g_assert_false(g_file_test(root, G_FILE_TEST_EXISTS));
    g_assert_null(ioc_draft_store_open_for_test("relative", NULL));
    g_assert_null(ioc_draft_store_open_for_test(root, NULL));
    g_assert_cmpint(chmod(runtime, 0750), ==, 0);
    g_assert_null(ioc_draft_store_open_for_test(runtime, NULL));
    g_assert_cmpint(chmod(runtime, 0700), ==, 0);

    const char *other = test_runtime();
    g_autofree char *child = g_build_filename(other, "child", NULL);
    g_assert_cmpint(mkdir(child, 0700), ==, 0);
    g_assert_cmpint(symlink(other, root), ==, 0);
    g_autofree char *through = g_build_filename(root, "child", NULL);
    g_assert_null(ioc_draft_store_open_for_test(root, NULL));
    g_assert_null(ioc_draft_store_open_for_test(through, NULL));
    g_assert_null(ioc_draft_store_open_for_test(runtime, NULL));
    g_assert_cmpint(unlink(root), ==, 0);
    g_assert_cmpint(mkdir(root, 0700), ==, 0);
    g_assert_cmpint(chmod(root, 0755), ==, 0);
    g_assert_null(ioc_draft_store_open_for_test(runtime, NULL));
    g_assert_cmpint(chmod(root, 0700), ==, 0);
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_assert_cmpint(chmod(runtime, 0711), ==, 0);
    g_assert_null(ioc_draft_create(store, NULL));
    g_assert_cmpint(chmod(runtime, 0700), ==, 0);
    g_autofree char *moved = g_build_filename(runtime, "old", NULL);
    g_assert_cmpint(rename(root, moved), ==, 0);
    g_assert_cmpint(mkdir(root, 0700), ==, 0);
    g_assert_false(ioc_draft_write(draft, json, strlen(json), 1, NULL, NULL, NULL));
    g_assert_null(ioc_draft_scan(store, NULL, NULL));
}

static void lifecycle(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraftStore) other = open_store(runtime);
    g_autoptr(IocDraft) a = create(store);
    g_autoptr(IocDraft) b = create(store);
    g_autoptr(IocDraft) c = create(store);
    g_autoptr(IocDraft) d = create(store);
    g_autofree char *id = g_strdup(ioc_draft_id(a));
    g_autofree char *label = g_build_filename(runtime, "α.ipynb", NULL);
    g_assert_true(g_file_set_contents(label, "original", -1, NULL));
    g_assert_null(ioc_draft_load(a, NULL));
    save(a, json, 0, label);
    save(b, newer, 1, label);
    save(c, json, 2, NULL);
    save(d, newer, 3, NULL);
    g_ptr_array_unref(scan(other, 0, 0));
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_draft_claim(other, "../record", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_null(ioc_draft_claim(other, id, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_clear_pointer(&a, ioc_draft_free);
    g_autoptr(GPtrArray) found = scan(other, 1, 0);
    a = g_ptr_array_steal_index(found, 0);
    g_assert_cmpstr(ioc_draft_id(a), ==, id);
    check(a, json, 0, label);
    check(b, newer, 1, label);
    check(c, json, 2, NULL);
    check(d, newer, 3, NULL);
    g_clear_pointer(&other, ioc_draft_store_free);
    save(a, newer, G_MAXUINT64, NULL);
    g_clear_pointer(&a, ioc_draft_free);
    g_ptr_array_unref(scan(store, 1, 0)); /* Later */
    a = ioc_draft_claim(store, id, NULL);
    g_assert_nonnull(a);
    check(a, newer, G_MAXUINT64, NULL);
    g_assert_true(ioc_draft_discard(a, NULL));
    g_assert_false(ioc_draft_discard(a, NULL));
    g_assert_false(ioc_draft_write(a, json, strlen(json), 1, NULL, NULL, NULL));
    g_assert_null(ioc_draft_claim(store, id, NULL));
    g_ptr_array_unref(scan(store, 0, 0));
    g_autofree char *original = NULL;
    g_assert_true(g_file_get_contents(label, &original, NULL, NULL));
    g_assert_cmpstr(original, ==, "original");
}

static void replacement(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *path = g_build_filename(dir, "record", NULL);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    g_autofree char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, "saved", -1);
    g_assert_true(ioc_draft_write(draft, json, strlen(json), 42, "title", digest, NULL));
    g_autoptr(IocDraftRecord) record = ioc_draft_load(draft, NULL);
    g_assert_nonnull(record);
    g_assert_cmpstr(record->baseline_sha256, ==, digest);
    assert_mode(dir, 0700);
    assert_mode(path, 0600);
    g_autofd int old = open(path, O_RDONLY | O_CLOEXEC);
    g_assert_cmpint(old, >=, 0);
    struct stat before, after;
    g_assert_cmpint(fstat(old, &before), ==, 0);
    save(draft, newer, 43, NULL);
    g_assert_cmpint(lstat(path, &after), ==, 0);
    g_assert_cmpuint(after.st_ino, !=, before.st_ino);
    char previous[sizeof json];
    g_assert_cmpint(pread(old, previous, strlen(json), before.st_size - strlen(json)), ==, strlen(json));
    g_assert_cmpmem(previous, strlen(json), json, strlen(json));
    g_assert_false(g_file_test(stage, G_FILE_TEST_EXISTS));
    check(draft, newer, 43, NULL);
}

static void stale_lease(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *path = g_build_filename(dir, "record", NULL);
    save(draft, json, 1, NULL);
    g_autofree char *bytes = NULL;
    gsize size;
    g_assert_true(g_file_get_contents(path, &bytes, &size, NULL));
    /* A cached (dev, ino) alone can match a newly allocated inode. */
    g_assert_cmpint(unlink(path), ==, 0);
    g_autofd int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, bytes, size), ==, (ssize_t)size);
    g_autoptr(GError) error = NULL;
    g_assert_null(ioc_draft_load(draft, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, NULL));
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_false(ioc_draft_record_pending(draft));
    g_clear_pointer(&draft, ioc_draft_free);
    g_autoptr(GPtrArray) found = scan(store, 1, 0);
    check(g_ptr_array_index(found, 0), json, 1, NULL);
}

static void competing_claims(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    IocDraft *draft = create(store);
    g_autofree char *id = g_strdup(ioc_draft_id(draft));
    save(draft, json, 1, NULL);
    ioc_draft_free(draft);

    /* Both children must report before either releases its lock. The winner
     * exits without cleanup, as would a second crash after recovery. */
    int results[2], barrier[2];
    g_assert_cmpint(pipe(results), ==, 0);
    g_assert_cmpint(pipe(barrier), ==, 0);
    pid_t children[2];
    for (guint i = 0; i < 2; i++) {
        children[i] = fork();
        g_assert_cmpint(children[i], >=, 0);
        if (!children[i]) {
            close(results[0]);
            close(barrier[1]);
            GError *error = NULL;
            IocDraft *lease = ioc_draft_claim(store, id, &error);
            char result = 'E';
            if (lease && ioc_draft_write(lease, newer, strlen(newer), 2, NULL, NULL, NULL))
                result = 'W';
            else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_BUSY))
                result = 'B';
            if (write(results[1], &result, 1) != 1)
                _exit(1);
            close(results[1]);
            _exit(read(barrier[0], &result, 1) == 0 ? 0 : 1);
        }
    }
    close(results[1]);
    close(barrier[0]);
    char first, second;
    g_assert_cmpint(read(results[0], &first, 1), ==, 1);
    g_assert_cmpint(read(results[0], &second, 1), ==, 1);
    g_assert_true((first == 'W' && second == 'B') || (first == 'B' && second == 'W'));
    g_ptr_array_unref(scan(store, 0, 0));
    close(barrier[1]);
    close(results[0]);
    for (guint i = 0; i < 2; i++) {
        int status;
        g_assert_cmpint(waitpid(children[i], &status, 0), ==, children[i]);
        g_assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    g_autoptr(GPtrArray) found = scan(store, 1, 0);
    check(g_ptr_array_index(found, 0), newer, 2, NULL);
}

/* Cut a real checkpoint on either side of rename, only in a forked writer. */
static enum { NORMAL, BEFORE_RENAME, AFTER_RENAME, FAIL_RETIRE_SYNC } cut;

int fsync(int fd)
{
    if (cut != NORMAL) {
        struct stat st;
        g_assert_cmpint(fstat(fd, &st), ==, 0);
        if (cut == FAIL_RETIRE_SYNC && S_ISDIR(st.st_mode)) {
            errno = EIO;
            return -1;
        }
        if (cut == (S_ISDIR(st.st_mode) ? AFTER_RENAME : BEFORE_RENAME))
            raise(SIGKILL);
    }
    return syscall(SYS_fsync, fd);
}

static void discard_failure(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *path = g_build_filename(dir, "record", NULL);
    save(draft, json, 1, NULL);
    g_assert_cmpint(chmod(path, 0400), ==, 0);
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_true(ioc_draft_record_pending(draft));
    g_assert_cmpint(chmod(path, 0600), ==, 0);
    check(draft, json, 1, NULL);
    cut = FAIL_RETIRE_SYNC;
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_discard(draft, &error));
    cut = NORMAL;
    int code = g_io_error_from_errno(EIO);
    g_assert_error(error, G_IO_ERROR, code);
    g_assert_false(ioc_draft_record_pending(draft));
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
    g_ptr_array_unref(startup(store, 0, 0, 0, 0));
}

static void interrupt_write(IocDraftStore *store, const char *id, gboolean published)
{
    pid_t child = fork();
    g_assert_cmpint(child, >=, 0);
    if (!child) {
        alarm(5);
        IocDraft *lease = ioc_draft_claim(store, id, NULL);
        g_assert_nonnull(lease);
        cut = published ? AFTER_RENAME : BEFORE_RENAME;
        save(lease, newer, 2, NULL);
        _exit(1);
    }
    int status;
    g_assert_cmpint(waitpid(child, &status, 0), ==, child);
    g_assert_true(WIFSIGNALED(status));
    g_assert_cmpint(WTERMSIG(status), ==, SIGKILL);
}

static void interrupted_checkpoint(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *id = g_strdup(ioc_draft_id(draft));
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    save(draft, json, 1, NULL);
    g_clear_pointer(&draft, ioc_draft_free);
    for (guint pass = 0; pass < 2; pass++) {
        interrupt_write(store, id, pass);
        g_autoptr(GPtrArray) found = startup(store, 1, 0, 0, !pass);
        IocDraft *recovered = g_ptr_array_index(found, 0);
        g_assert_cmpstr(ioc_draft_id(recovered), ==, id);
        check(recovered, pass ? newer : json, pass ? 2 : 1, NULL);
        g_assert_cmpint(g_file_test(stage, G_FILE_TEST_EXISTS), ==, !pass);
    }
}

static void interrupted_first_writes(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    for (guint i = 0; i < IOC_DRAFT_MAX_RECORDS; i++) {
        g_autoptr(IocDraft) draft = create(store);
        g_autofree char *id = g_strdup(ioc_draft_id(draft));
        g_clear_pointer(&draft, ioc_draft_free);
        interrupt_write(store, id, FALSE);
    }
    g_clear_pointer(&store, ioc_draft_store_free);
    store = open_store(runtime);
    g_autoptr(IocDraft) next = create(store);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(next, json, strlen(json), 3, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_ptr_array_unref(scan(store, 0, IOC_DRAFT_MAX_RECORDS));
    g_ptr_array_unref(startup(store, 0, 0, IOC_DRAFT_MAX_RECORDS, 0));
    save(next, json, 3, NULL);
    check(next, json, 3, NULL);
    g_assert_true(ioc_draft_discard(next, NULL));
    g_autofree char *root = g_build_filename(runtime, "iocaste-drafts", NULL);
    g_assert_cmpint(rmdir(root), ==, 0); /* No abandoned leases consuming the walk limit. */
}

static char *interrupted_directory(IocDraftStore *store, const char *runtime)
{
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *id = g_strdup(ioc_draft_id(draft));
    char *dir = directory(runtime, draft);
    g_clear_pointer(&draft, ioc_draft_free);
    interrupt_write(store, id, FALSE);
    return dir;
}

static void untrusted_stages(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autofree char *dir = interrupted_directory(store, runtime);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    g_autofree char *extra = g_build_filename(dir, "unknown", NULL);
    g_autofree char *outside = g_build_filename(runtime, "other", NULL);
    g_assert_cmpint(close(open(extra, O_WRONLY | O_CREAT | O_EXCL, 0600)), ==, 0);
    g_ptr_array_unref(startup(store, 0, 0, 0, 1));
    assert_mode(extra, 0600);
    g_assert_cmpint(unlink(extra), ==, 0);

    g_assert_cmpint(link(stage, outside), ==, 0);
    g_ptr_array_unref(startup(store, 0, 0, 0, 1));
    g_assert_cmpint(unlink(stage), ==, 0);
    g_assert_cmpint(symlink(outside, stage), ==, 0);
    g_ptr_array_unref(startup(store, 0, 0, 0, 1));
    g_assert_true(g_file_test(stage, G_FILE_TEST_IS_SYMLINK));
    assert_mode(outside, 0600);
    g_assert_cmpint(rename(outside, stage), ==, 0);

    g_autofree char *id = g_uuid_string_random();
    g_autofree char *other = g_build_filename(runtime, "iocaste-drafts", id, NULL);
    g_assert_cmpint(rename(dir, other), ==, 0);
    g_ptr_array_unref(startup(store, 0, 0, 0, 1)); /* Good checksum, wrong lease. */
    g_assert_cmpint(rename(other, dir), ==, 0);
    g_autofd int fd = open(stage, O_WRONLY | O_CLOEXEC);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pwrite(fd, "X", 1, IOC_DRAFT_MAX_RECORD - IOC_DRAFT_MAX_JSON + 2), ==, 1);
    g_ptr_array_unref(startup(store, 0, 0, 0, 1));
    assert_mode(stage, 0600);
}

/* Exchange a verified file or its parent as the last payload read returns.
 * The bytes just read are still valid, but the names no longer match. */
static const char *exchange_from, *exchange_to;

ssize_t pread(int fd, void *buf, size_t size, off_t offset)
{
    ssize_t n = syscall(SYS_pread64, fd, buf, size, offset);
    if (n > 0 && offset && exchange_from) {
        g_assert_cmpint(renameat2(AT_FDCWD, exchange_from, AT_FDCWD, exchange_to, RENAME_EXCHANGE), ==, 0);
        exchange_from = NULL;
    }
    return n;
}

static void stage_identity(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autofree char *dir = interrupted_directory(store, runtime);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    g_autofree char *peer = g_build_filename(runtime, "peer", NULL);
    g_autofree char *other = g_build_filename(peer, ".stage", NULL);
    g_assert_cmpint(mkdir(peer, 0700), ==, 0);
    struct stat before, after;
    g_assert_cmpint(lstat(stage, &before), ==, 0);
    g_autofd int fd = open(other, O_WRONLY | O_CREAT | O_EXCL, 0600);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, before.st_size), ==, 0);
    for (guint i = 0; i < 2; i++) {
        const char *from = i ? dir : stage;
        const char *to = i ? peer : other;
        exchange_from = from;
        exchange_to = to;
        g_ptr_array_unref(startup(store, 0, 0, 0, 1));
        g_assert_null(exchange_from);
        g_assert_cmpint(lstat(other, &after), ==, 0);
        g_assert_cmpuint(after.st_ino, ==, before.st_ino);
        assert_mode(stage, 0600);
        g_assert_cmpint(renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_EXCHANGE), ==, 0);
    }
    g_ptr_array_unref(startup(store, 0, 0, 1, 0));
    assert_mode(other, 0600);
}

static void failed_write(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    save(draft, json, 1, NULL);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(draft, newer, G_MAXSIZE, 2, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE);
    const char *bad[] = { NULL, "", "[]", "not JSON", "{\xff}", "{" };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_clear_error(&error);
        g_assert_false(ioc_draft_write(draft, bad[i], bad[i] ? strlen(bad[i]) : 0, 2, NULL, NULL, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    }
    g_assert_false(ioc_draft_write(draft, "{\0}", 3, 2, NULL, NULL, NULL));
    g_autofree char *label = g_strnfill(IOC_DRAFT_MAX_ORIGIN + 1, 'a');
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, label, NULL, NULL));
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, "\xff", NULL, NULL));
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, "bad", NULL));

    pid_t child = fork();
    g_assert_cmpint(child, >=, 0);
    if (!child) {
        struct rlimit limit = { 64, 64 };
        signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &limit) < 0)
            _exit(1);
        _exit(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, NULL) ? 1 : 0);
    }
    int status;
    g_assert_cmpint(waitpid(child, &status, 0), ==, child);
    g_assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    check(draft, json, 1, NULL);
    save(draft, newer, 2, NULL);
}

static void corruption(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    IocDraft *valid = create(store);
    save(valid, newer, 2, NULL);
    ioc_draft_free(valid);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *path = g_build_filename(dir, "record", NULL);
    save(draft, json, 1, "private");
    g_autofd int fd = open(path, O_RDWR | O_CLOEXEC);
    g_assert_cmpint(fd, >=, 0);
    const off_t offsets[] = { 0, 8, 24, 28, 128, IOC_DRAFT_MAX_RECORD - IOC_DRAFT_MAX_JSON + 10 };
    for (guint i = 0; i < G_N_ELEMENTS(offsets); i++) {
        char byte;
        g_assert_cmpint(pread(fd, &byte, 1, offsets[i]), ==, 1);
        char changed = byte ^ 1;
        g_assert_cmpint(pwrite(fd, &changed, 1, offsets[i]), ==, 1);
        g_autoptr(GError) error = NULL;
        g_assert_null(ioc_draft_load(draft, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
        g_assert_null(strstr(error->message, "private"));
        g_assert_cmpint(pwrite(fd, &byte, 1, offsets[i]), ==, 1);
    }
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_cmpint(ftruncate(fd, IOC_DRAFT_MAX_RECORD + 1), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_clear_pointer(&draft, ioc_draft_free);
    g_autoptr(GPtrArray) found = scan(store, 1, 1);
    check(g_ptr_array_index(found, 0), newer, 2, NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
}

static void untrusted_entries(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *path = g_build_filename(dir, "record", NULL);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    g_autofree char *other = g_build_filename(runtime, "other", NULL);
    save(draft, json, 1, NULL);
    g_assert_cmpint(chmod(dir, 0755), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_cmpint(chmod(dir, 0700), ==, 0);
    g_assert_cmpint(chmod(path, 0644), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_cmpint(chmod(path, 0600), ==, 0);
    g_assert_cmpint(link(path, other), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, NULL));
    g_assert_cmpint(unlink(other), ==, 0);
    g_assert_cmpint(rename(path, other), ==, 0);
    g_assert_cmpint(symlink(other, path), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    g_assert_null(ioc_draft_load(draft, NULL));
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(close(open(path, O_CREAT | O_EXCL | O_WRONLY, 0600)), ==, 0);
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, NULL));
    g_assert_cmpint(rename(other, path), ==, 0);
    g_assert_cmpint(symlink(path, stage), ==, 0);
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, NULL));
    g_assert_cmpint(unlink(stage), ==, 0);
    check(draft, json, 1, NULL);
    g_assert_cmpint(rename(dir, other), ==, 0);
    g_assert_cmpint(symlink(other, dir), ==, 0);
    g_assert_false(ioc_draft_discard(draft, NULL));
    g_assert_false(ioc_draft_record_pending(draft));
    g_ptr_array_unref(scan(store, 0, 1));
    g_assert_cmpint(unlink(dir), ==, 0);
    g_assert_cmpint(rename(other, dir), ==, 0);
    check(draft, json, 1, NULL);
}

static void record_quota(void)
{
    g_autoptr(IocDraftStore) store = open_store(test_runtime());
    g_autoptr(IocDraft) first = create(store);
    save(first, json, 1, NULL);
    for (guint i = 1; i < IOC_DRAFT_MAX_RECORDS; i++) {
        g_autoptr(IocDraft) draft = create(store);
        save(draft, json, 1, NULL);
    }
    g_autoptr(IocDraft) extra = create(store);
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(extra, json, strlen(json), 1, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    save(first, newer, 2, NULL);
    g_assert_true(ioc_draft_discard(first, NULL));
    save(extra, json, 1, NULL);
    g_clear_pointer(&extra, ioc_draft_free);
    g_ptr_array_unref(scan(store, IOC_DRAFT_MAX_RECORDS, 0));
}

static void byte_quota(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    save(draft, json, 1, NULL);
    g_autoptr(IocDraft) active = create(store);
    g_autofree char *id = g_strdup(ioc_draft_id(active));
    g_clear_pointer(&active, ioc_draft_free);
    interrupt_write(store, id, FALSE);
    active = ioc_draft_claim(store, id, NULL);
    g_assert_nonnull(active);
    /* Sparse, unidentifiable reservations plus the live stage leave the
     * replacement one byte short. Only the live stage can ever be verified. */
    const guint sparse = IOC_DRAFT_MAX_TOTAL / IOC_DRAFT_MAX_RECORD;
    for (guint i = 0; i < sparse; i++) {
        g_autoptr(IocDraft) orphan = create(store);
        g_autofree char *dir = directory(runtime, orphan);
        g_autofree char *path = g_build_filename(dir, ".stage", NULL);
        g_autofd int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        g_assert_cmpint(fd, >=, 0);
        gsize reserved = IOC_DRAFT_MAX_RECORD;
        if (i == 0)
            reserved -= 3 * (IOC_DRAFT_MAX_RECORD - IOC_DRAFT_MAX_JSON) + strlen(json) + 2 * strlen(newer) - 1;
        g_assert_cmpint(ftruncate(fd, reserved), ==, 0);
    }
    g_ptr_array_unref(scan(store, 0, sparse));
    g_ptr_array_unref(startup(store, 0, 0, 0, sparse));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    check(draft, json, 1, NULL);
    save(draft, "{}", 2, NULL);
    check(draft, "{}", 2, NULL);
    g_autofree char *larger = g_strnfill(2 * strlen(json), ' ');
    memcpy(larger, json, strlen(json));
    g_clear_error(&error);
    g_assert_false(ioc_draft_write(draft, larger, strlen(larger), 3, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_pointer(&active, ioc_draft_free);
    g_ptr_array_unref(startup(store, 0, 0, 1, sparse));
    save(draft, larger, 3, NULL);
    check(draft, larger, 3, NULL);
}

static void record_boundary(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    g_autofree char *dir = directory(runtime, draft);
    g_autofree char *stage = g_build_filename(dir, ".stage", NULL);
    g_autofree char *label = g_strnfill(IOC_DRAFT_MAX_ORIGIN, 'a');
    g_autofree char *payload = g_strnfill(IOC_DRAFT_MAX_JSON + 1, ' ');
    memcpy(payload, json, strlen(json));
    payload[IOC_DRAFT_MAX_JSON] = 0;
    save(draft, payload, 1, label);
    payload[IOC_DRAFT_MAX_JSON] = ' ';
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(draft, payload, strlen(payload), 2, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE);
    g_clear_pointer(&payload, g_free);
    /* A crash partway through the next write must not hide the last record. */
    g_assert_cmpint(close(open(stage, O_WRONLY | O_CREAT | O_EXCL, 0600)), ==, 0);
    g_clear_pointer(&draft, ioc_draft_free);
    g_autoptr(GPtrArray) found = scan(store, 1, 0);
    draft = g_ptr_array_steal_index(found, 0);
    g_autoptr(IocDraftRecord) record = ioc_draft_load(draft, NULL);
    g_assert_nonnull(record);
    g_assert_cmpuint(record->length, ==, IOC_DRAFT_MAX_JSON);
    g_assert_cmpmem(record->json, strlen(json), json, strlen(json));
    g_assert_cmpstr(record->origin, ==, label);
    g_assert_true(g_file_test(stage, G_FILE_TEST_EXISTS));
    save(draft, newer, 2, NULL);
    check(draft, newer, 2, NULL);
}

static void bounded_scan(void)
{
    const char *runtime = test_runtime();
    g_autoptr(IocDraftStore) store = open_store(runtime);
    g_autoptr(IocDraft) draft = create(store);
    save(draft, json, 1, NULL);
    for (guint i = 0; i < 150; i++) {
        g_autofree char *path = g_strdup_printf("%s/iocaste-drafts/junk-%u", runtime, i);
        g_assert_cmpint(mkdir(path, 0700), ==, 0);
    }
    g_ptr_array_unref(scan(store, 0, 1));
    g_autoptr(GError) error = NULL;
    g_assert_false(ioc_draft_write(draft, newer, strlen(newer), 2, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    check(draft, json, 1, NULL);
}

int main(int argc, char **argv)
{
    g_unsetenv("XDG_RUNTIME_DIR");
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/draft/runtime", runtime_policy);
    g_test_add_func("/draft/lifecycle", lifecycle);
    g_test_add_func("/draft/replacement", replacement);
    g_test_add_func("/draft/stale-lease", stale_lease);
    g_test_add_func("/draft/discard-failure", discard_failure);
    g_test_add_func("/draft/competing-claims", competing_claims);
    g_test_add_func("/draft/interrupted", interrupted_checkpoint);
    g_test_add_func("/draft/interrupted-first-writes", interrupted_first_writes);
    g_test_add_func("/draft/untrusted-stages", untrusted_stages);
    g_test_add_func("/draft/stage-identity", stage_identity);
    g_test_add_func("/draft/failed-write", failed_write);
    g_test_add_func("/draft/corruption", corruption);
    g_test_add_func("/draft/untrusted-entries", untrusted_entries);
    g_test_add_func("/draft/record-quota", record_quota);
    g_test_add_func("/draft/byte-quota", byte_quota);
    g_test_add_func("/draft/record-boundary", record_boundary);
    g_test_add_func("/draft/bounded-scan", bounded_scan);
    return g_test_run();
}
