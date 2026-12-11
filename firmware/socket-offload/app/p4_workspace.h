#pragma once

#include <stdio.h>

#include "probe_tools.h"

#define P4_SD_ROOT "/sdcard"

void p4_workspace_mount(void);
const probe_workspace_t *p4_workspace(void);
bool p4_workspace_config_line(FILE *file, char *text, size_t capacity);
