#include "zclaw_wire.h"
#include "cJSON.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG = "json";

// Keep parsed response tree alive for tool_input access


static bool add_token_limit_field(cJSON *root, zclaw_provider_t provider)
{
    const char *field = "max_tokens";
    if (provider == ZCLAW_OPENAI) {
        // GPT-5 chat-completions models reject max_tokens and require max_completion_tokens.
        field = "max_completion_tokens";
    }
    return cJSON_AddNumberToObject(root, field, LLM_MAX_TOKENS) != NULL;
}

static bool history_has_prior_tool_use(
    const zclaw_message_t *history,
    int index,
    const char *tool_id)
{
    if (!tool_id || tool_id[0] == '\0') {
        return false;
    }
    for (int i = 0; i < index; i++) {
        if (history[i].is_tool_use && strcmp(history[i].tool_id, tool_id) == 0) {
            return true;
        }
    }
    return false;
}

// -----------------------------------------------------------------------------
// Anthropic Format (Claude API)
// -----------------------------------------------------------------------------

static char *build_anthropic_request(
    const zclaw_model_t *model,
    const char *system_prompt,
    const zclaw_message_t *history,
    int history_len,
    const char *user_message,
    const zclaw_tool_spec_t *tools,
    int tool_count)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (!cJSON_AddStringToObject(root, "model", model->name) ||
        !cJSON_AddNumberToObject(root, "max_tokens", LLM_MAX_TOKENS) ||
        !cJSON_AddStringToObject(root, "system", system_prompt)) {
        goto fail;
    }

    cJSON *messages = cJSON_AddArrayToObject(root, "messages");
    if (!messages) {
        goto fail;
    }

    // Add history
    cJSON *tool_content = NULL;
    for (int i = 0; i < history_len; i++) {
        const zclaw_message_t *entry = &history[i];
        const bool use = entry->is_tool_use, result = entry->is_tool_result;
        if (result && !history_has_prior_tool_use(history, i, entry->tool_id)) {
            ESP_LOGW(TAG, "Skipping orphan tool_result in history[%d] (id=%s)", i, entry->tool_id);
            tool_content = NULL;
            continue;
        }
        const bool grouped = tool_content && i > 0 &&
            ((use && history[i - 1].is_tool_use) || (result && history[i - 1].is_tool_result));
        if (!grouped) {
            cJSON *msg = cJSON_CreateObject();
            if (!cJSON_AddItemToArray(messages, msg)) {
                cJSON_Delete(msg);
                goto fail;
            }
            if (!cJSON_AddStringToObject(msg, "role", entry->role)) goto fail;
            if (!use && !result) {
                tool_content = NULL;
                if (!cJSON_AddStringToObject(msg, "content", entry->content)) goto fail;
                continue;
            }
            tool_content = cJSON_AddArrayToObject(msg, "content");
            if (!tool_content) goto fail;
        }
        cJSON *block = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(tool_content, block)) {
            cJSON_Delete(block);
            goto fail;
        }
        if (use) {
            if (!cJSON_AddStringToObject(block, "type", "tool_use") ||
                !cJSON_AddStringToObject(block, "id", entry->tool_id) ||
                !cJSON_AddStringToObject(block, "name", entry->tool_name)) goto fail;
            cJSON *input = cJSON_Parse(entry->content);
            if (!cJSON_AddItemToObject(block, "input", input)) {
                cJSON_Delete(input);
                goto fail;
            }
        } else if (!cJSON_AddStringToObject(block, "type", "tool_result") ||
                   !cJSON_AddStringToObject(block, "tool_use_id", entry->tool_id) ||
                   !cJSON_AddStringToObject(block, "content", entry->content)) {
            goto fail;
        }
    }

    // Add new user message
    if (user_message && user_message[0] != '\0') {
        cJSON *user_msg = cJSON_CreateObject();
        if (!user_msg ||
            !cJSON_AddStringToObject(user_msg, "role", "user") ||
            !cJSON_AddStringToObject(user_msg, "content", user_message)) {
            cJSON_Delete(user_msg);
            goto fail;
        }

        cJSON_AddItemToArray(messages, user_msg);
    }

    // Tools array (built-in + user-defined)
    if (tool_count > 0) {
        cJSON *tools_arr = cJSON_AddArrayToObject(root, "tools");
        if (!tools_arr) {
            goto fail;
        }


        cJSON *choice = cJSON_AddObjectToObject(root, "tool_choice");
        if (!choice || !cJSON_AddStringToObject(choice, "type", "auto") ||
            !cJSON_AddBoolToObject(choice, "disable_parallel_tool_use", true)) {
            goto fail;
        }
        // Built-in tools
        for (int i = 0; i < tool_count; i++) {
            cJSON *tool = cJSON_CreateObject();
            if (!tool ||
                !cJSON_AddStringToObject(tool, "name", tools[i].name) ||
                !cJSON_AddStringToObject(tool, "description", tools[i].description)) {
                cJSON_Delete(tool);
                goto fail;
            }

            cJSON *schema = cJSON_Parse(tools[i].input_schema_json);
            if (!schema) {
                schema = cJSON_CreateObject();
            }
            if (!schema) {
                cJSON_Delete(tool);
                goto fail;
            }
            cJSON_AddItemToObject(tool, "input_schema", schema);

            cJSON_AddItemToArray(tools_arr, tool);
        }


    }

    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        goto fail;
    }

    cJSON_Delete(root);
    return json_str;

fail:
    cJSON_Delete(root);
    return NULL;
}

static char *build_openai_request(
    const zclaw_model_t *model,
    const char *system_prompt,
    const zclaw_message_t *history,
    int history_len,
    const char *user_message,
    const zclaw_tool_spec_t *tools,
    int tool_count)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (!cJSON_AddStringToObject(root, "model", model->name) ||
        !add_token_limit_field(root, model->provider)) {
        goto fail;
    }

    cJSON *messages = cJSON_AddArrayToObject(root, "messages");
    if (!messages) {
        goto fail;
    }

    // System message first
    cJSON *sys_msg = cJSON_CreateObject();
    if (!sys_msg ||
        !cJSON_AddStringToObject(sys_msg, "role", "system") ||
        !cJSON_AddStringToObject(sys_msg, "content", system_prompt)) {
        cJSON_Delete(sys_msg);
        goto fail;
    }
    cJSON_AddItemToArray(messages, sys_msg);

    // Add history
    for (int i = 0; i < history_len; i++) {
        cJSON *msg = cJSON_CreateObject();
        if (!msg) {
            goto fail;
        }

        if (history[i].is_tool_use) {
            // Assistant message with tool_calls
            if (!cJSON_AddStringToObject(msg, "role", "assistant") ||
                !cJSON_AddNullToObject(msg, "content")) {
                cJSON_Delete(msg);
                goto fail;
            }

            cJSON *tool_calls = cJSON_AddArrayToObject(msg, "tool_calls");
            if (!tool_calls) {
                cJSON_Delete(msg);
                goto fail;
            }
            do {
                cJSON *tc = cJSON_CreateObject();
                if (!cJSON_AddItemToArray(tool_calls, tc)) {
                    cJSON_Delete(tc);
                    cJSON_Delete(msg);
                    goto fail;
                }
                cJSON *func = cJSON_AddObjectToObject(tc, "function");
                if (!func ||
                    !cJSON_AddStringToObject(tc, "id", history[i].tool_id) ||
                    !cJSON_AddStringToObject(tc, "type", "function") ||
                    !cJSON_AddStringToObject(func, "name", history[i].tool_name) ||
                    !cJSON_AddStringToObject(func, "arguments", history[i].content)) {
                    cJSON_Delete(msg);
                    goto fail;
                }
                ++i;
            } while (i < history_len && history[i].is_tool_use);
            --i;
        } else if (history[i].is_tool_result) {
            if (!history_has_prior_tool_use(history, i, history[i].tool_id)) {
                ESP_LOGW(TAG, "Skipping orphan tool_result in history[%d] (id=%s)",
                         i, history[i].tool_id);
                cJSON_Delete(msg);
                continue;
            }
            // Tool response message
            if (!cJSON_AddStringToObject(msg, "role", "tool") ||
                !cJSON_AddStringToObject(msg, "tool_call_id", history[i].tool_id) ||
                !cJSON_AddStringToObject(msg, "content", history[i].content)) {
                cJSON_Delete(msg);
                goto fail;
            }
        } else {
            // Regular message
            if (!cJSON_AddStringToObject(msg, "role", history[i].role) ||
                !cJSON_AddStringToObject(msg, "content", history[i].content)) {
                cJSON_Delete(msg);
                goto fail;
            }
        }

        cJSON_AddItemToArray(messages, msg);
    }

    // Add new user message
    if (user_message && user_message[0] != '\0') {
        cJSON *user_msg = cJSON_CreateObject();
        if (!user_msg ||
            !cJSON_AddStringToObject(user_msg, "role", "user") ||
            !cJSON_AddStringToObject(user_msg, "content", user_message)) {
            cJSON_Delete(user_msg);
            goto fail;
        }
        cJSON_AddItemToArray(messages, user_msg);
    }

    // Tools array (OpenAI format: built-in + user-defined)
    if (tool_count > 0) {
        cJSON *tools_arr = cJSON_AddArrayToObject(root, "tools");
        if (!tools_arr) {
            goto fail;
        }


        if (model->provider == ZCLAW_OPENAI &&
            !cJSON_AddBoolToObject(root, "parallel_tool_calls", false)) {
            goto fail;
        }
        // Built-in tools
        for (int i = 0; i < tool_count; i++) {
            cJSON *tool = cJSON_CreateObject();
            cJSON *func = cJSON_CreateObject();
            cJSON *params = cJSON_Parse(tools[i].input_schema_json);
            if (!params) {
                params = cJSON_CreateObject();
            }

            if (!tool || !func || !params ||
                !cJSON_AddStringToObject(tool, "type", "function") ||
                !cJSON_AddStringToObject(func, "name", tools[i].name) ||
                !cJSON_AddStringToObject(func, "description", tools[i].description)) {
                cJSON_Delete(params);
                cJSON_Delete(func);
                cJSON_Delete(tool);
                goto fail;
            }

            cJSON_AddItemToObject(func, "parameters", params);
            cJSON_AddItemToObject(tool, "function", func);
            cJSON_AddItemToArray(tools_arr, tool);
        }


    }

    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        goto fail;
    }

    cJSON_Delete(root);
    return json_str;

fail:
    cJSON_Delete(root);
    return NULL;
}

char *zclaw_wire_request(
    const zclaw_model_t *model,
    const char *system_prompt,
    const zclaw_message_t *history,
    int history_len,
    const char *user_message,
    const zclaw_tool_spec_t *tools,
    int tool_count)
{
    char *json_str;

    if (model->provider != ZCLAW_ANTHROPIC) {
        json_str = build_openai_request(model, system_prompt, history, history_len,
                                         user_message, tools, tool_count);
    } else {
        json_str = build_anthropic_request(model, system_prompt, history, history_len,
                                            user_message, tools, tool_count);
    }

    if (json_str) {
        ESP_LOGD(TAG, "Built request: %d bytes", (int)strlen(json_str));
    }

    return json_str;
}
