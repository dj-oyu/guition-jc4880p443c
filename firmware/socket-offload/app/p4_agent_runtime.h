#pragma once

#include "esp_err.h"
#include "zclaw_agent.h"

esp_err_t p4_agent_save_model(const char *provider, const char *model, const char *key,
                             const char *endpoint);
const char *p4_agent_runtime_init(void);
int p4_agent_check_model(void);
const zclaw_registry_t *p4_agent_tools(void);
int p4_agent_runtime_turn(zclaw_session_t *conversation, const char *prompt, char *response, size_t capacity,
                          zclaw_continue_fn should_continue, zclaw_tool_event_fn tool_event, void *context);
