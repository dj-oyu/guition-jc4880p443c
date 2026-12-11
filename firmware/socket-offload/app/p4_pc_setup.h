#pragma once

#include <stdbool.h>

bool p4_pc_setup_busy(void);
const char *p4_pc_setup_status(void);
void p4_pc_setup_start(void);
