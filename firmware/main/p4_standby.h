#pragma once

#include <stdbool.h>

/* All but p4_standby_status are for the task of p4_ui_run. */
void p4_standby_prepare_boot(void); /* before the touch panel is used */
void p4_standby_request(void);
/* Sleeps if requested, and returns true after showing Drawing again. Drawing must be closed. */
bool p4_standby_service(void);
const char *p4_standby_status(void); /* how the last standby ended, or NULL */
