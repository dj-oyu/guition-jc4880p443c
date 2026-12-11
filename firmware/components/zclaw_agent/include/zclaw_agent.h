#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

enum {
    ZCLAW_MAX_TOOLS = 16, ZCLAW_PROMPT_BYTES = 512, ZCLAW_REPLY_BYTES = 4096,
    ZCLAW_KEY_BYTES = 512, ZCLAW_BEARER_BYTES = 519
};

typedef enum { ZCLAW_OPENAI, ZCLAW_ANTHROPIC, ZCLAW_OPENAI_COMPATIBLE } zclaw_provider_t;

typedef struct {
    zclaw_provider_t provider;
    const char *name;
} zclaw_model_t;

// Successful handlers return an owned cJSON result. Errors use errno values.
typedef int (*zclaw_tool_fn)(void *context, const char *name, const cJSON *args, cJSON **result);
typedef struct {
    const char *name;
    const char *description;
    const char *input_schema_json;
} zclaw_tool_spec_t;
typedef struct {
    zclaw_tool_spec_t spec;
    zclaw_tool_fn call;
    void *context;
} zclaw_tool_t;
typedef struct {
    zclaw_tool_t tools[ZCLAW_MAX_TOOLS];
    size_t count;
} zclaw_registry_t;

int zclaw_register_tool(zclaw_registry_t *registry, const zclaw_tool_t *tool);
int zclaw_tool_call(const zclaw_registry_t *registry, const char *name, const cJSON *args, cJSON **result);

// Transport entry point. The caller enforces authentication before dispatch.
int zclaw_tool_request(const zclaw_registry_t *registry, const char *method,
                       const cJSON *params, cJSON **result);
typedef int (*zclaw_stream_io_fn)(void *context, void *buffer, size_t size);
int zclaw_tool_stream(const zclaw_registry_t *registry, zclaw_stream_io_fn read,
                      zclaw_stream_io_fn write, void *context);

typedef int (*zclaw_exchange_fn)(void *context, const char *request, size_t length, char **response);
typedef bool (*zclaw_continue_fn)(void *context);
// The arguments and result are borrowed for the duration of the callback.
typedef void (*zclaw_tool_event_fn)(void *context, const char *name, const cJSON *arguments,
                                  bool finished, int error, const cJSON *result);
typedef struct {
    const zclaw_model_t *model;
    const zclaw_registry_t *registry;
    zclaw_exchange_fn exchange;
    zclaw_continue_fn should_continue;
    void *context;
    zclaw_tool_event_fn tool_event;
} zclaw_agent_t;

enum { ZCLAW_HISTORY_TURNS = 4 };
typedef struct {
    struct {
        char *user;
        char *assistant;
    } turns[ZCLAW_HISTORY_TURNS];
    size_t count;
} zclaw_session_t;

void zclaw_session_reset(zclaw_session_t *session);
int zclaw_agent_turn(const zclaw_agent_t *agent, zclaw_session_t *session,
                     const char *prompt, char *reply, size_t capacity);
bool zclaw_bearer_auth(const char *key, char *header, size_t capacity);
