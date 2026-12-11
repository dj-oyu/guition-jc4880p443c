#pragma once

#include "config.h"
#include "zclaw_agent.h"

typedef struct {
    const char *role, *content, *tool_id, *tool_name;
    bool is_tool_use, is_tool_result;
} zclaw_message_t;

char *zclaw_wire_request(const zclaw_model_t *model, const char *system_prompt,
                         const zclaw_message_t *history, int history_len, const char *user_message,
                         const zclaw_tool_spec_t *tools, int tool_count);
