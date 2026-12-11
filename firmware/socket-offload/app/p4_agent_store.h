#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "probe_lua.h"
#include "zclaw_agent.h"

enum { P4_AGENT_SESSIONS = 8, P4_AGENT_TURNS = 8, P4_AGENT_FILES = 8, P4_AGENT_RUNS = 4 };
typedef enum { TURN_PENDING, TURN_REPLY, TURN_STATUS } p4_agent_turn_kind_t;
typedef enum { FILE_WRITING, FILE_CREATED, FILE_UPDATED, FILE_SAVED, FILE_FAILED } p4_agent_file_kind_t;
typedef enum { LUA_RUNNING, LUA_OK, LUA_FAILED } p4_agent_run_kind_t;

typedef struct {
    char path[PROBE_PATH_MAX + 1];
    uint8_t kind;
    uint32_t bytes;
} p4_agent_file_t;

typedef struct {
    char prompt[ZCLAW_PROMPT_BYTES];
    char reply[ZCLAW_REPLY_BYTES];
    uint8_t kind, files;
    p4_agent_file_t file[P4_AGENT_FILES];
} p4_agent_turn_t;

typedef struct {
    char path[PROBE_PATH_MAX + 1];
    char output[PROBE_LUA_OUTPUT_LIMIT + 1];
    char error[512];
    uint8_t kind, truncated;
} p4_agent_run_t;

typedef struct {
    uint32_t activity, omitted_runs;
    int32_t scroll, terminal_x, terminal_y;
    uint8_t turns, runs, run, split;
    char draft[ZCLAW_PROMPT_BYTES];
    p4_agent_turn_t turn[P4_AGENT_TURNS];
    p4_agent_run_t terminal[P4_AGENT_RUNS];
} p4_agent_session_t;

// The caller serializes access and supplies scratch storage of one session.
bool p4_agent_store_init(void);
int p4_agent_store_load(unsigned slot, p4_agent_session_t *session, p4_agent_session_t *scratch);
int p4_agent_store_write(unsigned slot, const p4_agent_session_t *session);
