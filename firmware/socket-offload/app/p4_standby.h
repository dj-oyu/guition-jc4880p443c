#pragma once

#include <stdbool.h>

void p4_standby_request(void);
void p4_standby_note_activity(void);
void p4_standby_prepare_boot(void);
void p4_standby_service(void);
bool p4_standby_busy(void);
const char *p4_standby_status(void);

#ifdef GUITION_STANDBY_BENCH
void p4_standby_bench_gpio(void);
void p4_standby_bench_display(void);
#endif
