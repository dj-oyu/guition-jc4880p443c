#pragma once

/* One log line: how much internal RAM and PSRAM is free. */
void p4_report_memory(const char *when);

/* tools/idf.ps1 -SignageBench: every ten seconds the memory, and what each task took of its stack and of a core. */
void p4_report_start(void);
