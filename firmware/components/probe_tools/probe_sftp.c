#include "probe_sftp.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    INIT = 1, VERSION, OPEN, CLOSE, READ, WRITE, LSTAT, FSTAT, SETSTAT, FSETSTAT,
    OPENDIR, READDIR, REMOVE, MKDIR, RMDIR, REALPATH, STAT, RENAME, READLINK, SYMLINK,
    STATUS = 101, HANDLE, DATA, NAME, ATTRS,
    SFTP_OK = 0, SFTP_EOF, SFTP_NO_FILE, SFTP_DENIED, SFTP_FAILURE, SFTP_BAD_MESSAGE,
    SFTP_UNSUPPORTED,
    REQUEST_MAX = 1024, HANDLE_COUNT = 12, OUT_MAX = PROBE_READ_MAX + 16,
};

typedef struct {
    const uint8_t *data;
    size_t left;
} reader_t;

typedef struct {
    uint8_t *data;
    size_t used;
} writer_t;

typedef struct {
    uint32_t id;
    char path[PROBE_PATH_MAX + 1];
    probe_directory_t *directory;
} handle_t;

typedef struct {
    uint8_t input[REQUEST_MAX];
    uint8_t output[OUT_MAX];
    uint32_t next_handle;
    handle_t handles[HANDLE_COUNT];
} session_t;

static uint32_t decode_u32(const uint8_t *v)
{
    return (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3];
}

static void encode_u32(uint8_t *v, uint32_t n)
{
    v[0] = n >> 24;
    v[1] = n >> 16;
    v[2] = n >> 8;
    v[3] = n;
}

static bool get_u32(reader_t *in, uint32_t *n)
{
    if (in->left < 4) {
        return false;
    }
    *n = decode_u32(in->data);
    in->data += 4;
    in->left -= 4;
    return true;
}

static void put_u32(writer_t *out, uint32_t n)
{
    encode_u32(out->data + out->used, n);
    out->used += 4;
}

static void put_string(writer_t *out, const char *s)
{
    size_t length = strlen(s);
    put_u32(out, length);
    memcpy(out->data + out->used, s, length);
    out->used += length;
}

static bool get_path(reader_t *in, char path[PROBE_PATH_MAX + 1])
{
    uint32_t size;
    if (!get_u32(in, &size) || size > in->left || size > PROBE_PATH_MAX ||
        memchr(in->data, 0, size)) {
        return false;
    }
    // Resolve SFTP paths inside the virtual root before calling workspace APIs.
    size_t used = 0;
    for (size_t i = 0; i < size;) {
        size_t start = i;
        while (i < size && in->data[i] != '/') {
            ++i;
        }
        const size_t length = i - start;
        ++i;
        if (!length || (length == 1 && in->data[start] == '.')) {
            continue;
        }
        if (length == 2 && !memcmp(in->data + start, "..", 2)) {
            while (used && path[--used] != '/') {
            }
            continue;
        }
        if (used) {
            path[used++] = '/';
        }
        memcpy(path + used, in->data + start, length);
        used += length;
    }
    path[used] = '\0';
    in->data += size;
    in->left -= size;
    return true;
}

static void put_attrs(writer_t *out, const probe_file_info_t *info)
{
    put_u32(out, 5); // size and POSIX permissions
    put_u32(out, info->size >> 32);
    put_u32(out, info->size);
    put_u32(out, info->directory ? 0040555 : 0100444);
}

static void put_name(writer_t *out, const char *name, const probe_file_info_t *info)
{
    char listing[PROBE_PATH_MAX + 65];
    snprintf(listing, sizeof(listing), "%s    1 probe    probe    %10llu %s",
             info->directory ? "dr-xr-xr-x" : "-r--r--r--",
             (unsigned long long)info->size, name);
    out->data[4] = NAME;
    put_u32(out, 1);
    put_string(out, name);
    put_string(out, listing);
    put_attrs(out, info);
}

static void put_status(writer_t *out, uint32_t status)
{
    static const char *const messages[] = {
        "", "End of file", "Path not found", "Read-only workspace", "Operation failed",
        "Invalid request", "Unsupported request"
    };
    out->data[4] = STATUS;
    out->used = 9;
    put_u32(out, status);
    put_string(out, messages[status]);
    put_string(out, "");
}

static int to_status(int error)
{
    switch (error) {
    case 0: return SFTP_OK;
    case ENOENT: case ENOTDIR: return SFTP_NO_FILE;
    case EACCES: case EPERM: case EROFS: return SFTP_DENIED;
    default: return SFTP_FAILURE;
    }
}

static handle_t *new_handle(session_t *session)
{
    for (size_t i = 0; i < HANDLE_COUNT; ++i) {
        if (!session->handles[i].id) {
            return &session->handles[i];
        }
    }
    return NULL;
}

static handle_t *get_handle(session_t *session, reader_t *in)
{
    uint32_t length, id;
    if (!get_u32(in, &length) || length != 4 || !get_u32(in, &id) || !id) {
        return NULL;
    }
    for (size_t i = 0; i < HANDLE_COUNT; ++i) {
        if (session->handles[i].id == id) {
            return &session->handles[i];
        }
    }
    return NULL;
}

static void close_handle(handle_t *handle)
{
    probe_workspace_dir_close(handle->directory);
    *handle = (handle_t){0};
}

static void open_path(session_t *s, const probe_workspace_t *workspace, reader_t *in,
                      writer_t *out, const char *path, bool directory)
{
    uint32_t flags;
    if (!directory && !get_u32(in, &flags)) {
        put_status(out, SFTP_BAD_MESSAGE);
        return;
    }
    if (!directory && flags != 1) {
        put_status(out, SFTP_DENIED);
        return;
    }
    handle_t *handle = new_handle(s);
    if (!handle) {
        put_status(out, SFTP_FAILURE);
        return;
    }
    probe_file_info_t info;
    int error = probe_workspace_stat(workspace, path, &info);
    if (!error && info.directory != directory) {
        error = directory ? ENOTDIR : EISDIR;
    }
    if (!error && directory) {
        error = probe_workspace_dir_open(workspace, path, &handle->directory);
    }
    if (error) {
        put_status(out, to_status(error));
        return;
    }
    strcpy(handle->path, path);
    handle->id = ++s->next_handle;
    out->data[4] = HANDLE;
    put_u32(out, 4);
    put_u32(out, handle->id);
}

static void read_file(const probe_workspace_t *workspace, reader_t *in, writer_t *out,
                      const handle_t *handle)
{
    uint32_t high, offset, limit;
    if (handle->directory || !get_u32(in, &high) || !get_u32(in, &offset) ||
        !get_u32(in, &limit) || !limit || in->left) {
        put_status(out, SFTP_BAD_MESSAGE);
        return;
    }
    if (high || offset > INT32_MAX) {
        put_status(out, SFTP_FAILURE);
        return;
    }
    size_t length;
    if (limit > PROBE_READ_MAX) {
        limit = PROBE_READ_MAX;
    }
    const int error = probe_workspace_read(workspace, handle->path, offset,
                                           out->data + out->used + 4, limit, &length);
    if (error || !length) {
        put_status(out, error ? to_status(error) : SFTP_EOF);
        return;
    }
    out->data[4] = DATA;
    put_u32(out, length);
    out->used += length;
}

static void read_directory(const probe_workspace_t *workspace, writer_t *out, const handle_t *handle)
{
    if (!handle->directory) {
        put_status(out, SFTP_BAD_MESSAGE);
        return;
    }
    for (;;) {
        const char *name;
        const int error = probe_workspace_dir_next(handle->directory, &name);
        if (error || !name) {
            put_status(out, error ? to_status(error) : SFTP_EOF);
            return;
        }
        char path[PROBE_PATH_MAX + 1];
        int count = snprintf(path, sizeof(path), "%s%s%s", handle->path,
                             *handle->path ? "/" : "", name);
        probe_file_info_t info;
        if (count > 0 && (size_t)count < sizeof(path) && !probe_workspace_stat(workspace, path, &info)) {
            put_name(out, name, &info);
            return;
        }
    }
}

static void stat_path(const probe_workspace_t *workspace, writer_t *out, const char *path, bool realpath)
{
    probe_file_info_t info;
    const int error = probe_workspace_stat(workspace, path, &info);
    if (error) {
        put_status(out, to_status(error));
    } else if (realpath) {
        char absolute[PROBE_PATH_MAX + 2];
        snprintf(absolute, sizeof(absolute), "/%s", path);
        put_name(out, absolute, &info);
    } else {
        out->data[4] = ATTRS;
        put_attrs(out, &info);
    }
}

static void dispatch(session_t *session, const probe_workspace_t *workspace, uint8_t type,
                     reader_t *in, writer_t *out)
{
    char path[PROBE_PATH_MAX + 1];
    switch (type) {
    case OPEN: case OPENDIR: case LSTAT: case STAT: case REALPATH:
        if (!get_path(in, path)) {
            put_status(out, SFTP_BAD_MESSAGE);
        } else if (type == OPEN || type == OPENDIR) {
            open_path(session, workspace, in, out, path, type == OPENDIR);
        } else {
            stat_path(workspace, out, path, type == REALPATH);
        }
        break;
    case CLOSE: case READ: case READDIR: case FSTAT: {
        handle_t *handle = get_handle(session, in);
        if (!handle) {
            put_status(out, SFTP_FAILURE);
        } else if (type == CLOSE) {
            close_handle(handle);
            put_status(out, SFTP_OK);
        } else if (type == READ) {
            read_file(workspace, in, out, handle);
        } else if (type == READDIR) {
            read_directory(workspace, out, handle);
        } else {
            stat_path(workspace, out, handle->path, false);
        }
        break;
    }
    case WRITE: case SETSTAT: case FSETSTAT: case REMOVE: case MKDIR: case RMDIR: case RENAME: case SYMLINK:
        put_status(out, SFTP_DENIED);
        break;
    default:
        put_status(out, SFTP_UNSUPPORTED);
        break;
    }
}

static int transfer(probe_sftp_io_fn io, void *ctx, uint8_t *bytes, size_t size)
{
    for (size_t done = 0; done < size;) {
        int count = io(ctx, bytes + done, size - done);
        if (count <= 0) {
            return count == 0 && done != 0 ? -EIO : count;
        }
        if ((size_t)count > size - done) {
            return -EIO;
        }
        done += count;
    }
    return 1;
}

int probe_sftp_serve(const probe_workspace_t *workspace, probe_sftp_io_fn read,
                    probe_sftp_io_fn write, void *context)
{
    if (!workspace || !read || !write) {
        return EINVAL;
    }
    session_t *session = calloc(1, sizeof(*session));
    if (!session) {
        return ENOMEM;
    }
    bool started = false;
    int error = 0;
    for (;;) {
        int outcome = transfer(read, context, session->input, 4);
        if (outcome <= 0) {
            error = outcome < 0 ? EIO : 0;
            break;
        }
        uint32_t length = decode_u32(session->input);
        if (length < 5 || length > sizeof(session->input) ||
            transfer(read, context, session->input, length) <= 0) {
            error = EPROTO;
            break;
        }
        const uint8_t type = session->input[0];
        const uint32_t id = decode_u32(session->input + 1);
        writer_t out = { .data = session->output, .used = 5 };
        if (!started) {
            if (type != INIT || id < 3) {
                error = EPROTO;
                break;
            }
            out.data[4] = VERSION;
            put_u32(&out, 3);
            started = true;
        } else {
            put_u32(&out, id);
            reader_t in = {session->input + 5, length - 5};
            probe_workspace_enter(workspace);
            dispatch(session, workspace, type, &in, &out);
            probe_workspace_leave(workspace);
        }
        encode_u32(out.data, out.used - 4);
        if (transfer(write, context, out.data, out.used) <= 0) {
            error = EIO;
            break;
        }
    }
    probe_workspace_enter(workspace);
    for (size_t i = 0; i < HANDLE_COUNT; ++i) {
        close_handle(&session->handles[i]);
    }
    probe_workspace_leave(workspace);
    free(session);
    return error;
}
