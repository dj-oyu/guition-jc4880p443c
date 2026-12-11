#pragma once

#include "probe_lua.h"

#define P4_DEVICE_ROOT "/dev/guition"
#define P4_JP1_PATH P4_DEVICE_ROOT "/jp1"

const probe_device_t *p4_device_list(const char *path, size_t *count);
