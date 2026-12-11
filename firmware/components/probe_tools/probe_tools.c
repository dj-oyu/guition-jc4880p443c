#include "probe_tools.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define PATH_SCHEMA "\"path\":{\"type\":\"string\",\"maxLength\":192}"
#define OBJECT_SCHEMA "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
#define LINE_SCHEMA ",\"start_line\":{\"type\":\"integer\",\"minimum\":1}," \
                    "\"end_line\":{\"type\":\"integer\",\"minimum\":1}"

static const char staging_name[] = "PROBE.TMP";
static const char backup_suffix[] = ".probe-bak";
enum { FULL_PATH_SIZE = PROBE_PATH_MAX * 2 + 2 };
struct probe_directory {
    DIR *handle;
    char path[FULL_PATH_SIZE];
    char restored_name[PROBE_PATH_MAX + 1];
};
static const probe_tool_t catalog[] = {
    {"list_files", "List up to 64 entries in a workspace directory. Use an empty path for the root.",
     OBJECT_SCHEMA PATH_SCHEMA "},\"required\":[\"path\"]}"},
    {"stat_file", "Get file type and byte size for a workspace path.",
     OBJECT_SCHEMA PATH_SCHEMA "},\"required\":[\"path\"]}"},
    {"read_file", "Read UTF-8 source by inclusive line range. Lines start at 1. Output is limited to 8192 bytes.",
     OBJECT_SCHEMA PATH_SCHEMA LINE_SCHEMA "},\"required\":[\"path\"]}"},
    {"write_file", "Create or replace a UTF-8 text file. Parent directories must exist.",
     OBJECT_SCHEMA PATH_SCHEMA ",\"text\":{\"type\":\"string\",\"maxLength\":8192}},"
     "\"required\":[\"path\",\"text\"]}"},
    {"edit_file", "Replace an existing inclusive line range. Use read_file first, and supply its exact text "
     "as expected, including line endings. Replacement text is written verbatim. Empty text deletes the range.",
     OBJECT_SCHEMA PATH_SCHEMA LINE_SCHEMA ",\"expected\":{\"type\":\"string\",\"maxLength\":8192},"
     "\"text\":{\"type\":\"string\",\"maxLength\":8192}},"
     "\"required\":[\"path\",\"start_line\",\"end_line\",\"expected\",\"text\"]}"},
};

const probe_tool_t *probe_tools_catalog(size_t *count)
{
    *count = sizeof(catalog) / sizeof(catalog[0]);
    return catalog;
}

static bool reserved_name(const char *name, size_t length)
{
    const size_t suffix = sizeof(backup_suffix) - 1;
    return (length == sizeof(staging_name) - 1 && !strncasecmp(name, staging_name, length)) ||
           (length > suffix && !strncasecmp(name + length - suffix, backup_suffix, suffix));
}

static bool valid_utf8(const unsigned char *text)
{
    while (*text) {
        const unsigned char lead = *text++;
        if (lead < 0x80) {
            continue;
        }
        const int count = lead <= 0xdf ? 1 : lead <= 0xef ? 2 : 3;
        if (lead < 0xc2 || lead > 0xf4 || (lead == 0xe0 && *text < 0xa0) ||
            (lead == 0xed && *text > 0x9f) || (lead == 0xf0 && *text < 0x90) ||
            (lead == 0xf4 && *text > 0x8f)) {
            return false;
        }
        for (int i = 0; i < count; ++i) {
            if ((*text++ & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

static int make_path(const probe_workspace_t *workspace, const char *relative, bool allow_root,
                     char full[FULL_PATH_SIZE])
{
    if (!workspace || !workspace->root || !*workspace->root || !relative ||
        strlen(workspace->root) > PROBE_PATH_MAX || strlen(relative) > PROBE_PATH_MAX ||
        (!*relative && !allow_root)) {
        return EINVAL;
    }
    for (const char *start = relative, *p = relative; *start; ++p) {
        const unsigned char ch = *p;
        if (ch == '/' || ch == 0) {
            if (p == start || p[-1] == '.' || p[-1] == ' ' || *start == ' ' ||
                reserved_name(start, p - start) || (ch && !p[1])) {
                return EINVAL;
            }
            if (!ch) {
                break;
            }
            start = p + 1;
        } else if (ch < 0x20 || strchr("\\:\"<>|?*", ch)) {
            return EINVAL;
        }
    }
    snprintf(full, FULL_PATH_SIZE, "%s%s%s", workspace->root, *relative ? "/" : "", relative);
    return 0;
}

static int readable_path(const probe_workspace_t *workspace, const char *relative, bool allow_root,
                         char path[FULL_PATH_SIZE + sizeof(backup_suffix)], struct stat *info)
{
    const int error = make_path(workspace, relative, allow_root, path);
    if (error) {
        return error;
    }
    if (stat(path, info) == 0) {
        return 0;
    }
    if (errno != ENOENT || !*relative || !workspace->fat_replace) {
        return errno;
    }
    strcat(path, backup_suffix);
    return stat(path, info) == 0 ? 0 : errno;
}

static int open_file(const probe_workspace_t *workspace, const char *relative, FILE **file)
{
    char path[FULL_PATH_SIZE + sizeof(backup_suffix)];
    struct stat info;
    const int error = readable_path(workspace, relative, false, path, &info);
    if (error) {
        return error;
    }
    if (!S_ISREG(info.st_mode)) {
        return EISDIR;
    }
    *file = fopen(path, "rb");
    return *file ? 0 : errno;
}

int probe_workspace_read(const probe_workspace_t *workspace, const char *path,
                         uint32_t offset, void *buffer, size_t capacity, size_t *size)
{
    if (!buffer || !size || capacity > PROBE_READ_MAX || offset > INT32_MAX) {
        return EINVAL;
    }
    *size = 0;
    FILE *file;
    int error = open_file(workspace, path, &file);
    if (error) {
        return error;
    }
    if (fseek(file, (long)offset, SEEK_SET) != 0) {
        error = errno;
    } else {
        *size = fread(buffer, 1, capacity, file);
        error = ferror(file) ? EIO : 0;
    }
    fclose(file);
    return error;
}

int probe_workspace_dir_open(const probe_workspace_t *workspace, const char *relative,
                             probe_directory_t **directory)
{
    if (!directory) {
        return EINVAL;
    }
    *directory = NULL;
    char path[FULL_PATH_SIZE];
    const int error = make_path(workspace, relative, true, path);
    if (error) {
        return error;
    }
    DIR *handle = opendir(path);
    if (!handle) {
        return errno;
    }
    probe_directory_t *opened = malloc(sizeof(*opened));
    if (!opened) {
        closedir(handle);
        return ENOMEM;
    }
    opened->handle = handle;
    strcpy(opened->path, path);
    if (!workspace->fat_replace) {
        opened->path[0] = 0;
    }
    *directory = opened;
    return 0;
}

int probe_workspace_dir_next(probe_directory_t *directory, const char **name)
{
    if (!directory || !name) {
        return EINVAL;
    }
    *name = NULL;
    for (;;) {
        errno = 0;
        const struct dirent *entry = readdir(directory->handle);
        if (!entry) {
            return errno;
        }
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
            !reserved_name(entry->d_name, strlen(entry->d_name))) {
            *name = entry->d_name;
            return 0;
        }
        const size_t length = strlen(entry->d_name);
        const size_t suffix = sizeof(backup_suffix) - 1;
        if (*directory->path && length > suffix && length - suffix <= PROBE_PATH_MAX &&
            !strcasecmp(entry->d_name + length - suffix, backup_suffix)) {
            const size_t prefix = length - suffix;
            memcpy(directory->restored_name, entry->d_name, prefix);
            directory->restored_name[prefix] = 0;
            char original[FULL_PATH_SIZE];
            const int n = snprintf(original, sizeof(original), "%s/%s",
                                   directory->path, directory->restored_name);
            struct stat info;
            if (n > 0 && (size_t)n < sizeof(original) && stat(original, &info) != 0 && errno == ENOENT) {
                *name = directory->restored_name;
                return 0;
            }
        }
    }
}

void probe_workspace_dir_close(probe_directory_t *directory)
{
    if (directory) {
        closedir(directory->handle);
        free(directory);
    }
}

static int list_files(const probe_workspace_t *workspace, const char *path, cJSON *result)
{
    probe_directory_t *directory;
    int error = probe_workspace_dir_open(workspace, path, &directory);
    if (error) {
        return error;
    }
    cJSON *entries = cJSON_AddArrayToObject(result, "entries");
    int count = 0;
    error = entries ? 0 : ENOMEM;
    bool truncated = false;
    while (!error) {
        const char *entry;
        error = probe_workspace_dir_next(directory, &entry);
        if (error || !entry) {
            break;
        }
        if (count == PROBE_LIST_MAX) {
            truncated = true;
            break;
        }
        cJSON *name = cJSON_CreateString(entry);
        if (!name || !cJSON_AddItemToArray(entries, name)) {
            cJSON_Delete(name);
            error = ENOMEM;
        }
        ++count;
    }
    probe_workspace_dir_close(directory);
    return error ? error : cJSON_AddBoolToObject(result, "truncated", truncated) ? 0 : ENOMEM;
}

int probe_workspace_stat(const probe_workspace_t *workspace, const char *relative,
                         probe_file_info_t *info)
{
    char path[FULL_PATH_SIZE + sizeof(backup_suffix)];
    struct stat status;
    const int error = info ? readable_path(workspace, relative, true, path, &status) : EINVAL;
    if (error) {
        return error;
    }
    info->directory = S_ISDIR(status.st_mode);
    info->size = info->directory ? 0 : status.st_size;
    return 0;
}

static int stat_file(const probe_workspace_t *workspace, const char *path, cJSON *result)
{
    probe_file_info_t info;
    const int error = probe_workspace_stat(workspace, path, &info);
    if (error) {
        return error;
    }
    return cJSON_AddStringToObject(result, "type", info.directory ? "directory" : "file") &&
           cJSON_AddNumberToObject(result, "size", (double)info.size) ? 0 : ENOMEM;
}

static bool line_number(const cJSON *args, const char *key, int fallback, int *out)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(args, key);
    if (!value) {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsNumber(value) || value->valueint < 1 || value->valuedouble != value->valueint) {
        return false;
    }
    *out = value->valueint;
    return true;
}

static int read_file(const probe_workspace_t *workspace, const char *path, const cJSON *args, cJSON *result)
{
    int first, last;
    if (!line_number(args, "start_line", 1, &first) || !line_number(args, "end_line", INT_MAX, &last) ||
        last < first) {
        return EINVAL;
    }
    FILE *file;
    int error = open_file(workspace, path, &file);
    if (error) {
        return error;
    }
    char *text = malloc(PROBE_READ_MAX + 1);
    if (!text) {
        fclose(file);
        return ENOMEM;
    }
    int line = 1;
    size_t used = 0;
    for (int ch; (ch = fgetc(file)) != EOF;) {
        if (line >= first) {
            if (!ch || used == PROBE_READ_MAX) {
                error = ch ? EFBIG : EINVAL;
                break;
            }
            text[used++] = (char)ch;
        }
        if (ch == '\n') {
            if (line == last) {
                break;
            }
            ++line;
        }
    }
    if (!error && ferror(file)) {
        error = EIO;
    }
    fclose(file);
    text[used] = 0;
    if (!error && !valid_utf8((const unsigned char *)text)) {
        error = EINVAL;
    }
    if (!error && (!cJSON_AddStringToObject(result, "text", text) ||
                   !cJSON_AddNumberToObject(result, "start_line", first))) {
        error = ENOMEM;
    }
    free(text);
    return error;
}

static int replace_fat(const char *staging, const char *path)
{
    char backup[FULL_PATH_SIZE + sizeof(backup_suffix)];
    snprintf(backup, sizeof(backup), "%s%s", path, backup_suffix);
    struct stat info;
    if (stat(backup, &info) == 0) {
        if (stat(path, &info) == 0) {
            if (unlink(backup) != 0) {
                return errno;
            }
        } else if (errno != ENOENT || rename(backup, path) != 0) {
            return errno;
        }
    } else if (errno != ENOENT) {
        return errno;
    }
    if (stat(path, &info) != 0) {
        return errno == ENOENT && rename(staging, path) == 0 ? 0 : errno;
    }
    if (!S_ISREG(info.st_mode)) {
        return EISDIR;
    }
    if (rename(path, backup) != 0) {
        return errno;
    }
    if (rename(staging, path) != 0) {
        const int error = errno;
        rename(backup, path);
        return error;
    }
    // The new version is already visible. A leftover backup is recoverable.
    unlink(backup);
    return 0;
}

static int transfer_lines(FILE *source, FILE *staging, int count, const char **expected, uint64_t *bytes)
{
    bool content = false;
    while (count) {
        const int ch = fgetc(source);
        if (ch == EOF) {
            if (ferror(source)) return EIO;
            return count == 1 && content ? 0 : ERANGE;
        }
        if (expected) {
            if (!**expected || ch != (unsigned char)**expected) return EAGAIN;
            ++*expected;
        } else {
            if (fputc(ch, staging) == EOF) return EIO;
            ++*bytes;
        }
        content = ch != '\n';
        if (!content) --count;
    }
    return 0;
}

static int write_content(FILE *staging, FILE *source, int first, int last, const char *expected,
                         const char *text, size_t length, uint64_t *bytes)
{
    if (source) {
        int error = transfer_lines(source, staging, first - 1, NULL, bytes);
        if (!error) error = transfer_lines(source, NULL, last - first + 1, &expected, bytes);
        if (error) return error;
        if (*expected) return EAGAIN;
    }
    if (fwrite(text, 1, length, staging) != length) return EIO;
    *bytes += length;
    if (source) {
        char buffer[1024];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), source))) {
            if (fwrite(buffer, 1, count, staging) != count) return EIO;
            *bytes += count;
        }
        if (ferror(source)) return EIO;
    }
    return fflush(staging) == 0 ? 0 : EIO;
}

static int write_file(const probe_workspace_t *workspace, const char *path, const char *relative,
                      const cJSON *args, cJSON *result, bool edit)
{
    if (!workspace->writable) {
        return EACCES;
    }
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "text"));
    if (!text || !valid_utf8((const unsigned char *)text)) {
        return EINVAL;
    }
    const size_t length = strlen(text);
    if (length > PROBE_WRITE_MAX) {
        return EFBIG;
    }
    int first = 0, last = 0;
    const char *expected = NULL;
    if (edit) {
        expected = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "expected"));
        if (!expected || !*expected || !valid_utf8((const unsigned char *)expected) ||
            !line_number(args, "start_line", 0, &first) || !line_number(args, "end_line", 0, &last) ||
            !first || last < first) return EINVAL;
        if (strlen(expected) > PROBE_READ_MAX) return EFBIG;
    }
    probe_file_info_t info;
    const int old_status = probe_workspace_stat(workspace, relative, &info);
    if ((old_status == 0 || old_status == ENOENT) &&
        !cJSON_AddBoolToObject(result, "created", old_status == ENOENT)) {
        return ENOMEM;
    }
    char staging[FULL_PATH_SIZE];
    const size_t prefix = strrchr(path, '/') - path + 1;
    if (prefix + sizeof(staging_name) > sizeof(staging)) {
        return EINVAL;
    }
    memcpy(staging, path, prefix);
    memcpy(staging + prefix, staging_name, sizeof(staging_name));
    if (unlink(staging) != 0 && errno != ENOENT) {
        return errno;
    }
    FILE *source = NULL;
    if (edit) {
        const int error = open_file(workspace, relative, &source);
        if (error) return error;
    }
    const int fd = open(staging, O_CREAT | O_EXCL | O_WRONLY | O_BINARY, 0600);
    if (fd < 0) {
        const int error = errno;
        if (source) fclose(source);
        return error;
    }
    FILE *file = fdopen(fd, "wb");
    int error = file ? 0 : errno;
    uint64_t bytes = 0;
    if (file) {
        error = write_content(file, source, first, last, expected, text, length, &bytes);
        if (fclose(file) != 0 && !error) error = EIO;
    } else {
        close(fd);
    }
    if (source) fclose(source);
    if (!error && !cJSON_AddNumberToObject(result, "bytes_written", (double)bytes)) error = ENOMEM;
    if (!error) {
        error = workspace->fat_replace ? replace_fat(staging, path) :
                rename(staging, path) == 0 ? 0 : errno;
    }
    if (error) {
        unlink(staging);
    }
    return error;
}

static int call_tool(const probe_workspace_t *workspace, const char *name,
                     const cJSON *arguments, cJSON **result)
{
    if (!result) {
        return EINVAL;
    }
    *result = NULL;
    if (!name || !cJSON_IsObject(arguments)) {
        return EINVAL;
    }
    const bool list = strcmp(name, "list_files") == 0;
    const bool stat = strcmp(name, "stat_file") == 0;
    const bool read = strcmp(name, "read_file") == 0;
    const bool write = strcmp(name, "write_file") == 0;
    const bool edit = strcmp(name, "edit_file") == 0;
    if (!(list || stat || read || write || edit)) {
        return ENOSYS;
    }
    const char *relative = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(arguments, "path"));
    char path[FULL_PATH_SIZE];
    int error = make_path(workspace, relative, list || stat, path);
    if (error) {
        return error;
    }
    cJSON *value = cJSON_CreateObject();
    if (!value) {
        return ENOMEM;
    }
    error = list ? list_files(workspace, relative, value) : stat ? stat_file(workspace, relative, value) :
            read ? read_file(workspace, relative, arguments, value) :
                   write_file(workspace, path, relative, arguments, value, edit);
    if (error) {
        cJSON_Delete(value);
    } else {
        *result = value;
    }
    return error;
}

int probe_tools_call(const probe_workspace_t *workspace, const char *name,
                     const cJSON *arguments, cJSON **result)
{
    probe_workspace_enter(workspace);
    const int error = call_tool(workspace, name, arguments, result);
    probe_workspace_leave(workspace);
    return error;
}

int probe_tools_request(const probe_workspace_t *workspace, const char *method,
                        const cJSON *params, cJSON **result)
{
    if (!result) {
        return EINVAL;
    }
    *result = NULL;
    if (!method) {
        return EINVAL;
    }
    if (strcmp(method, "tools/call") == 0) {
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "name"));
        return probe_tools_call(workspace, name,
                                cJSON_GetObjectItemCaseSensitive(params, "arguments"), result);
    }
    if (strcmp(method, "tools/list") != 0) {
        return ENOSYS;
    }
    cJSON *value = cJSON_CreateObject();
    cJSON *tools = value ? cJSON_AddArrayToObject(value, "tools") : NULL;
    if (!tools) {
        cJSON_Delete(value);
        return ENOMEM;
    }
    size_t count;
    const probe_tool_t *definitions = probe_tools_catalog(&count);
    for (size_t i = 0; i < count; ++i) {
        cJSON *tool = cJSON_CreateObject();
        if (!tool || !cJSON_AddItemToArray(tools, tool)) {
            cJSON_Delete(tool);
            cJSON_Delete(value);
            return ENOMEM;
        }
        cJSON *schema = cJSON_Parse(definitions[i].input_schema);
        if (!schema || !cJSON_AddItemToObject(tool, "inputSchema", schema)) {
            cJSON_Delete(schema);
            cJSON_Delete(value);
            return ENOMEM;
        }
        if (!cJSON_AddStringToObject(tool, "name", definitions[i].name) ||
            !cJSON_AddStringToObject(tool, "description", definitions[i].description)) {
            cJSON_Delete(value);
            return ENOMEM;
        }
    }
    *result = value;
    return 0;
}
