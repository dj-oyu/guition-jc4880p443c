#pragma once

#include "probe_tools.h"

enum { PROBE_LUA_OUTPUT_LIMIT = 4096 };
typedef int (*probe_lua_pin_read_fn)(const char *name, int *level);

typedef struct {
    const char *name, *path, *role, *signal, *function, *value_path, *probe;
    int pin, gpio, millivolts; // Pin 0 and negative electrical values mean unspecified.
} probe_device_t;

typedef const probe_device_t *(*probe_device_list_fn)(const char *path, size_t *count);
typedef struct {
    probe_lua_pin_read_fn read_pin;
    probe_lua_pin_read_fn read_value;
    probe_device_list_fn list_devices;
    int (*read_gpio)(int gpio, int *level);
} probe_lua_io_t;

int probe_lua_run(const probe_workspace_t *workspace, const char *path, cJSON **result);
int probe_lua_run_with_pin_reader(const probe_workspace_t *workspace, const char *path,
                                  probe_lua_pin_read_fn read_pin, cJSON **result);
int probe_lua_run_with_io(const probe_workspace_t *workspace, const char *path,
                          const probe_lua_io_t *io, cJSON **result);
