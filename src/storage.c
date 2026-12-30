#include "storage.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

G_DEFINE_QUARK(ioc-storage-error, ioc_storage_error)

static gboolean io_error(GError **error, const char *operation, const char *path)
{
    int code = errno;
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code), "%s %s: %s",
                operation, path, g_strerror(code));
    return FALSE;
}

/* The file named by path can change before the first export. Take the
 * identity from the same descriptor that supplies the notebook bytes. */
char *ioc_read_notebook(const char *path, gsize *length, struct stat *source, GError **error)
{
    g_autofd int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, source) < 0) {
        io_error(error, "Opening", path);
        return NULL;
    }
    /* Read regular files directly into their final buffer. Only streams and
     * virtual files with no reported size need a growable buffer. */
    gboolean sized = S_ISREG(source->st_mode) && source->st_size > 0;
    gsize used = 0, capacity = 0;
    g_autofree char *data = NULL;
    for (;;) {
        if (used == capacity) {
            guint64 wanted = sized ? (guint64)source->st_size : MAX(32768, 2 * (guint64)capacity);
            char *next = wanted <= G_MAXSSIZE ? g_try_realloc(data, wanted + 1) : NULL;
            if (!next) {
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Not enough memory to open %s", path);
                return NULL;
            }
            data = next;
            capacity = wanted;
        }
        ssize_t n = read(fd, data + used, capacity - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            io_error(error, "Reading", path);
            return NULL;
        }
        if (!n)
            break;
        used += n;
        if (sized && used == capacity)
            break;
    }
    *length = used;
    data[used] = '\0';
    return g_steal_pointer(&data);
}

static gboolean changed(const char *path, GError **error)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                "%s changed on disk or is missing. Use Save As to keep your copy.", path);
    return FALSE;
}

static gboolean lock_directory(int dir, int mode, const char *parent, GError **error)
{
    /* Let brief cooperating saves finish, but never leave a file job waiting
     * indefinitely with the window's recovery checkpoints suspended. */
    gint64 deadline = g_get_monotonic_time() + 500 * G_TIME_SPAN_MILLISECOND;
    do {
        if (flock(dir, mode | LOCK_NB) == 0)
            return TRUE;
        if (errno != EWOULDBLOCK && errno != EINTR)
            return io_error(error, "Locking", parent);
        g_usleep(10 * G_TIME_SPAN_MILLISECOND);
    } while (g_get_monotonic_time() < deadline);
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY,
                "The folder %s is busy. Try saving again or use Save As.", parent);
    return FALSE;
}

static gboolean same_access(const struct stat *a, const struct stat *b)
{
    return a->st_uid == b->st_uid && a->st_gid == b->st_gid && a->st_mode == b->st_mode;
}

static gboolean same_entry(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
           same_access(a, b) && a->st_nlink == b->st_nlink &&
           a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
           a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

static gboolean same_file(const struct stat *a, const struct stat *b)
{
    return same_entry(a, b) && a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
           a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static gboolean replaceable(const struct stat *info, const char *path, GError **error)
{
    if (S_ISREG(info->st_mode) && info->st_nlink == 1 && (info->st_mode & 0222))
        return TRUE;
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                "Refusing to replace a link, non-regular or read-only file: %s", path);
    return FALSE;
}

static gboolean open_original(int dir, const char *name, const char *path, int access,
                              int *fd, struct stat *original, GError **error)
{
    struct stat info;
    if (fstatat(dir, name, &info, AT_SYMLINK_NOFOLLOW) < 0)
        return errno == ENOENT ? changed(path, error) : io_error(error, "Checking", path);
    /* Read-only verification can compare regular files even when replacement
     * is forbidden. Never open a symlink, FIFO or device to do so. */
    if ((access != O_RDONLY || !S_ISREG(info.st_mode)) && !replaceable(&info, path, error))
        return FALSE;
    *fd = openat(dir, name, access | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (*fd < 0)
        return errno == ENOENT ? changed(path, error) : io_error(error, "Opening", path);
    if (fstat(*fd, original) < 0)
        return io_error(error, "Checking", path);
    return same_file(&info, original) || changed(path, error);
}

static gboolean check_original(int fd, const char *path, const char *expected, GError **error)
{
    gsize remaining = strlen(expected);
    char buffer[16384];
    for (;;) {
        ssize_t n = read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return io_error(error, "Reading", path);
        if (!n)
            break;
        if ((gsize)n > remaining || memcmp(buffer, expected, n))
            return changed(path, error);
        remaining -= n;
        expected += n;
    }
    return !remaining || changed(path, error);
}

static gboolean unsafe_access(const char *path, GError **error)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                "Cannot safely preserve ownership or permissions on %s. Use Save As.", path);
    return FALSE;
}

static gboolean plain_mode(int fd, const char *path, GError **error)
{
    /* With an extended POSIX ACL the group bits are a mask. Even a 0600
     * temporary file can inherit named entries that chmod would enable. */
    if (fgetxattr(fd, "system.posix_acl_access", NULL, 0) >= 0)
        return unsafe_access(path, error);
    return errno == ENODATA || io_error(error, "Checking permissions on", path);
}

static gboolean prepare_access(int fd, int original, const struct stat *before,
                               const char *path, GError **error)
{
    struct stat tmp;
    if (fstat(fd, &tmp) < 0)
        return io_error(error, "Checking temporary file for", path);
    if (tmp.st_uid != before->st_uid || (tmp.st_mode & 0077) || (before->st_mode & 07000))
        return unsafe_access(path, error);
    if (!plain_mode(original, path, error) || !plain_mode(fd, path, error))
        return FALSE;
    if (tmp.st_gid != before->st_gid) {
        if (fchown(fd, -1, before->st_gid) < 0 || fstat(fd, &tmp) < 0)
            return io_error(error, "Preserving group on", path);
        if (tmp.st_gid != before->st_gid)
            return unsafe_access(path, error);
    }
    return TRUE;
}

static gboolean stage(int fd, const char *path, const char *data, gsize remaining, GError **error)
{
    while (remaining) {
        ssize_t n = write(fd, data, remaining);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return io_error(error, "Writing", path);
        remaining -= n;
        data += n;
    }
    if (fsync(fd) < 0)
        return io_error(error, "Syncing", path);
    return TRUE;
}

static gboolean finish_stage(int fd, gboolean named, const struct stat *before,
                             const char *path, GError **error)
{
    /* A named file would be visible even if the mode sync or verification
     * failed. Only an anonymous inode may gain group or other access. */
    struct stat tmp;
    if (fstat(fd, &tmp) < 0)
        return io_error(error, "Checking temporary file for", path);
    if (tmp.st_mode & 0077)
        return unsafe_access(path, error);
    if (!before)
        return TRUE;
    if ((named && (before->st_mode & 0077)) || tmp.st_uid != before->st_uid || tmp.st_gid != before->st_gid)
        return unsafe_access(path, error);
    if (!plain_mode(fd, path, error))
        return FALSE;
    if (tmp.st_mode == before->st_mode)
        return TRUE;
    if (fchmod(fd, before->st_mode & 0777) < 0)
        return io_error(error, "Preserving permissions on", path);
    if (fsync(fd) < 0)
        return io_error(error, "Syncing permissions on", path);
    if (fstat(fd, &tmp) < 0)
        return io_error(error, "Checking temporary file for", path);
    return same_access(before, &tmp) ? plain_mode(fd, path, error) : unsafe_access(path, error);
}

static gboolean link_stage(int fd, int dir, const char *tmp)
{
    if (linkat(fd, "", dir, tmp, AT_EMPTY_PATH) == 0)
        return TRUE;
    /* Older kernels require a capability for AT_EMPTY_PATH. */
    if (errno != ENOENT && errno != EPERM)
        return FALSE;
    g_autofree char *proc = g_strdup_printf("/proc/self/fd/%d", fd);
    return linkat(AT_FDCWD, proc, dir, tmp, AT_SYMLINK_FOLLOW) == 0;
}

static gboolean check_destination(int dir, const char *parent, const char *name, const char *path,
                                  const struct stat *before, GError **error)
{
    /* A pinned directory can outlive its name. Do not report a successful
     * save into a directory that moved while we staged the file. */
    struct stat pinned, current;
    if (fstat(dir, &pinned) < 0)
        return io_error(error, "Checking", parent);
    if (stat(parent, &current) < 0 || current.st_dev != pinned.st_dev || current.st_ino != pinned.st_ino)
        return changed(path, error);
    if (before && (fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) < 0 ||
                   !same_file(before, &current)))
        return changed(path, error);
    return TRUE;
}

static gboolean verify_backing(const char *path, const char *expected, struct stat *before, GError **error)
{
    g_autofree char *parent = g_path_get_dirname(path);
    g_autofree char *name = g_path_get_basename(path);
    g_autofd int dir = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return errno == ENOENT || errno == ENOTDIR ? changed(path, error) : io_error(error, "Opening", parent);
    if (!lock_directory(dir, LOCK_SH, parent, error))
        return FALSE;
    g_autofd int fd = -1;
    return open_original(dir, name, path, O_RDONLY, &fd, before, error) &&
           check_original(fd, path, expected, error) &&
           check_destination(dir, parent, name, path, before, error);
}

gboolean ioc_verify_original(const char *path, const char *expected, GError **error)
{
    struct stat before;
    g_autoptr(GError) cause = NULL;
    if (verify_backing(path, expected, &before, &cause))
        return replaceable(&before, path, error);
    if (g_error_matches(cause, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) ||
        g_error_matches(cause, G_IO_ERROR, G_IO_ERROR_BUSY))
        g_propagate_error(error, g_steal_pointer(&cause));
    else
        g_set_error(error, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED,
                    "Could not verify the original. %s. Use Save As to keep your copy.", cause->message);
    return FALSE;
}

static gboolean publish(int dir, const char *parent, const char *tmp, const struct stat *staged,
                        const char *name, const char *path, const struct stat *before,
                        GError **error)
{
    struct stat current;
    if (fstatat(dir, tmp, &current, AT_SYMLINK_NOFOLLOW) < 0 ||
        current.st_nlink != 1 || !same_file(staged, &current))
        return changed(path, error);
    if (!check_destination(dir, parent, name, path, before, error))
        return FALSE;
    if (renameat2(dir, tmp, dir, name, before ? 0 : RENAME_NOREPLACE) < 0)
        return io_error(error, "Saving", path);
    return TRUE;
}

static IocWriteResult write_atomic(const char *path, const char *data, gsize length,
                                   const char *baseline, gboolean *verified, const struct stat *selected,
                                   struct stat *published, GError **error)
{
    gboolean replace = baseline || selected;
    g_autofree char *parent = g_path_get_dirname(path);
    g_autofree char *name = g_path_get_basename(path);
    if (g_str_has_suffix(path, "/")) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Expected a filename: %s", path);
        return IOC_WRITE_FAILED;
    }
    g_autofd int dir = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) {
        if (replace && (errno == ENOENT || errno == ENOTDIR))
            changed(path, error);
        else
            io_error(error, "Opening", parent);
        return IOC_WRITE_FAILED;
    }
    struct stat before;
    g_autofd int original = -1;
    if (replace && !open_original(dir, name, path, O_RDWR, &original, &before, error))
        return IOC_WRITE_FAILED;
    if (selected && !same_file(selected, &before)) {
        changed(path, error);
        return IOC_WRITE_FAILED;
    }

    g_autofree char *id = g_uuid_string_random();
    g_autofree char *tmp = g_strconcat(".iocaste-", id, NULL);
    int fd = openat(dir, ".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600);
    gboolean named = fd < 0;
    if (named)
        fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        io_error(error, "Creating temporary file in", parent);
        return IOC_WRITE_FAILED;
    }
    gboolean ok = !replace || prepare_access(fd, original, &before, path, error);
    if (ok)
        ok = stage(fd, path, data, length, error);
    /* Recheck identities under lock up to rename. Notebook saves also
     * compare the original bytes; binary exports have no text baseline. */
    if (ok && replace)
        ok = lock_directory(dir, LOCK_EX, parent, error) &&
             (!baseline || check_original(original, path, baseline, error)) &&
             check_destination(dir, parent, name, path, &before, error);
    if (ok && baseline)
        *verified = TRUE;
    if (ok)
        ok = finish_stage(fd, named, replace ? &before : NULL, path, error);
    /* The destination could have moved during the mode sync. Check again
     * before making a shared inode visible, not just before rename. */
    if (ok && replace && (before.st_mode & 0077))
        ok = check_destination(dir, parent, name, path, &before, error);
    if (ok && !named) {
        named = link_stage(fd, dir, tmp);
        if (!named)
            ok = io_error(error, "Linking temporary file in", parent);
    }
    struct stat staged;
    gboolean identified = fstat(fd, &staged) == 0;
    if (ok && !identified)
        ok = io_error(error, "Checking temporary file for", path);
    if (ok && replace)
        ok = same_access(&before, &staged) ? plain_mode(fd, path, error) : unsafe_access(path, error);
    if (close(fd) < 0 && ok)
        ok = io_error(error, "Closing temporary file for", path);
    if (!ok || !publish(dir, parent, tmp, &staged, name, path, replace ? &before : NULL, error)) {
        struct stat current;
        if (named && identified && fstatat(dir, tmp, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
            current.st_dev == staged.st_dev && current.st_ino == staged.st_ino)
            unlinkat(dir, tmp, 0);
        return IOC_WRITE_FAILED;
    }
    if (published)
        *published = staged;
    if (replace)
        flock(dir, LOCK_UN);
    if (fsync(dir) < 0) {
        io_error(error, "Saved, but could not sync directory", parent);
        return IOC_WRITE_UNCERTAIN;
    }
    /* Rename can change ctime. Check the requested path after sync, not just
     * the pinned directory. This detects displacement, not a compare-and-swap. */
    if (!check_destination(dir, parent, name, path, NULL, error))
        return IOC_WRITE_UNCERTAIN;
    struct stat current;
    if (lstat(path, &current) < 0 || !same_entry(&staged, &current)) {
        changed(path, error);
        return IOC_WRITE_UNCERTAIN;
    }
    return IOC_WRITE_PUBLISHED;
}

IocWriteResult ioc_write_atomic(const char *path, const char *json, const char *expected,
                                struct stat *published, GError **error)
{
    gboolean verified = FALSE;
    IocWriteResult result = write_atomic(path, json, strlen(json), expected, &verified, NULL, published, error);
    /* A refused write can fail before the baseline comparison. Check the
     * original independently, never retry publication or a busy lock. */
    if (result == IOC_WRITE_FAILED && expected && !verified && error &&
        !g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) &&
        !g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_BUSY)) {
        g_autoptr(GError) check = NULL;
        ioc_verify_original(path, expected, &check);
        if (g_error_matches(check, G_IO_ERROR, G_IO_ERROR_BUSY)) {
            /* Unlike a busy Save, the refusal already prevented comparison. */
            g_clear_error(error);
            g_set_error(error, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED,
                        "Could not verify the original. %s", check->message);
        } else if (g_error_matches(check, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) ||
                   g_error_matches(check, IOC_STORAGE_ERROR, IOC_STORAGE_UNVERIFIED)) {
            g_clear_error(error);
            g_propagate_error(error, g_steal_pointer(&check));
        }
    }
    return result;
}

IocWriteResult ioc_write_bytes(const char *path, GBytes *bytes, const struct stat *selected, GError **error)
{
    return write_atomic(path, g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes),
                        NULL, NULL, selected, NULL, error);
}
