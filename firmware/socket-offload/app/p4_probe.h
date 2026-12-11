#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    P4_PROBE_OFF, P4_PROBE_UNCONFIGURED, P4_PROBE_CONNECTING, P4_PROBE_WAITING,
    P4_PROBE_SFTP, P4_PROBE_TOOLS, P4_PROBE_STOPPING, P4_PROBE_START_FAILED,
    P4_PROBE_LINK_UNAVAILABLE
} p4_probe_state_t;

bool p4_probe_prepare(void);
esp_err_t p4_probe_save_relay(const char *host, unsigned port, const char *token, bool tools);
bool p4_probe_start(void);
void p4_probe_stop(void);
bool p4_probe_running(void);
p4_probe_state_t p4_probe_state(void);
