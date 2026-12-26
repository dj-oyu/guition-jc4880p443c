#pragma once

/* tools/idf.ps1 -SignageBench only: where the two cores spend their time. */
#ifdef GUITION_SIGNAGE_BENCH
void p4_profile_start(void);
/* Prints what was counted since the last report as "PROF <name> <number> ...", for tools/profile.py, and starts again. */
void p4_profile_report(const char *name, unsigned number);
#else
static inline void p4_profile_start(void) {}
static inline void p4_profile_report(const char *name, unsigned number) { (void)name, (void)number; }
#endif
