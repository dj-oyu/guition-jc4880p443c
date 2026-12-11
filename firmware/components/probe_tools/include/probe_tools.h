#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

enum {
    PROBE_PATH_MAX = 192,
    PROBE_READ_MAX = 8192,
    PROBE_WRITE_MAX = 8192,
    PROBE_LIST_MAX = 64,
};

// Supply a mounted workspace without symbolic links. The optional lock pair
// serializes tool operations and individual SFTP requests on the workspace.
// Without it the caller serializes sessions. FAT replacement uses a backup.
typedef struct {
    const char *root;
    bool writable;
    bool fat_replace;
    void (*lock)(void *context);
    void (*unlock)(void *context);
    void *lock_context;
} probe_workspace_t;

static inline void probe_workspace_enter(const probe_workspace_t *workspace)
{
    if (workspace && workspace->lock && workspace->unlock) workspace->lock(workspace->lock_context);
}

static inline void probe_workspace_leave(const probe_workspace_t *workspace)
{
    if (workspace && workspace->lock && workspace->unlock) workspace->unlock(workspace->lock_context);
}

typedef struct {
    const char *name;
    const char *description;
    const char *input_schema;
} probe_tool_t;

typedef struct probe_directory probe_directory_t;
typedef struct {
    uint64_t size;
    bool directory;
} probe_file_info_t;

const probe_tool_t *probe_tools_catalog(size_t *count);

// Returns an errno value on failure, zero on success. The caller owns *result.
int probe_tools_call(const probe_workspace_t *workspace, const char *name,
                     const cJSON *arguments, cJSON **result);

// External transport adapters dispatch tools/list and tools/call here after
// authentication and return the errno/result in their own envelope.
int probe_tools_request(const probe_workspace_t *workspace, const char *method,
                        const cJSON *params, cJSON **result);

// Binary range read for file-transfer adapters. EOF is success with size zero.
int probe_workspace_read(const probe_workspace_t *workspace, const char *path,
                         uint32_t offset, void *buffer, size_t capacity, size_t *size);
int probe_workspace_stat(const probe_workspace_t *workspace, const char *path,
                         probe_file_info_t *info);

// A directory cursor remains valid until close. At EOF, next succeeds and
// returns a NULL name. Each non-NULL name is valid until the next read or close.
int probe_workspace_dir_open(const probe_workspace_t *workspace, const char *path,
                             probe_directory_t **directory);
int probe_workspace_dir_next(probe_directory_t *directory, const char **name);
void probe_workspace_dir_close(probe_directory_t *directory);
