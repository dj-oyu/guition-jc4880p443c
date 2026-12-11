#include "probe_lua.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "lualib.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

enum {
    MEMORY_LIMIT = 256 * 1024, SOURCE_LIMIT = 64 * 1024, OUTPUT_LIMIT = PROBE_LUA_OUTPUT_LIMIT,
    HOOK_INTERVAL = 1000, INSTRUCTION_LIMIT = 500000
};

typedef struct {
    const probe_workspace_t *workspace;
    const char *path, *code;
    const probe_lua_io_t *io;
    size_t code_length, memory, used;
    unsigned instructions;
    bool truncated;
    char output[OUTPUT_LIMIT + 1];
} runner_t;

static runner_t *runner(lua_State *lua)
{
    return *(runner_t **)lua_getextraspace(lua);
}

static void *allocate(void *context, void *pointer, size_t old, size_t size)
{
    runner_t *state = context;
    if (!pointer) {
        old = 0;
    }
    if (!size) {
        free(pointer);
        state->memory -= old;
        return NULL;
    }
    if (size > MEMORY_LIMIT - (state->memory - old)) {
        return NULL;
    }
#ifdef ESP_PLATFORM
    void *next = heap_caps_realloc(pointer, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!next) {
        next = realloc(pointer, size);
    }
#else
    void *next = realloc(pointer, size);
#endif
    if (next) {
        state->memory = state->memory - old + size;
    }
    return next;
}

static void budget_hook(lua_State *lua, lua_Debug *debug)
{
    (void)debug;
    runner_t *state = runner(lua);
    state->instructions += HOOK_INTERVAL;
    if (state->instructions >= INSTRUCTION_LIMIT) {
        luaL_error(lua, "Lua instruction limit reached");
    }
}

static size_t utf8_width(const unsigned char *text, size_t available)
{
    const unsigned char lead = text[0];
    if (lead < 0x80) {
        return 1;
    }
    const size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (lead < 0xc2 || lead > 0xf4 || width > available ||
        (lead == 0xe0 && text[1] < 0xa0) || (lead == 0xed && text[1] > 0x9f) ||
        (lead == 0xf0 && text[1] < 0x90) || (lead == 0xf4 && text[1] > 0x8f)) {
        return 0;
    }
    for (size_t i = 1; i < width; ++i) {
        if ((text[i] & 0xc0) != 0x80) {
            return 0;
        }
    }
    return width;
}

static size_t copy_text(char *out, size_t limit, const char *text, size_t length, bool *truncated)
{
    size_t used = 0;
    for (size_t i = 0; i < length;) {
        const size_t width = utf8_width((const unsigned char *)text + i, length - i);
        if ((width ? width : 1) > limit - used) {
            *truncated = true;
            break;
        }
        const unsigned char ch = text[i];
        if (!width || (ch < 0x20 && ch != '\n' && ch != '\t')) {
            out[used++] = '?';
            ++i;
        } else {
            memcpy(out + used, text + i, width);
            used += width;
            i += width;
        }
    }
    out[used] = 0;
    return used;
}

static void append(runner_t *state, const char *text, size_t length)
{
    state->used += copy_text(state->output + state->used, OUTPUT_LIMIT - state->used,
                            text, length, &state->truncated);
}

static int capture_print(lua_State *lua)
{
    const int count = lua_gettop(lua);
    runner_t *state = runner(lua);
    for (int i = 1; i <= count && !state->truncated; ++i) {
        if (i != 1) {
            append(state, "\t", 1);
        }
        size_t length;
        const char *text = luaL_tolstring(lua, i, &length);
        append(state, text, length);
        lua_pop(lua, 1);
    }
    if (!state->truncated) {
        append(state, "\n", 1);
    }
    return 0;
}

static int read_file(lua_State *lua)
{
    size_t length;
    const char *path = luaL_checklstring(lua, 1, &length);
    if (strlen(path) != length) {
        return luaL_argerror(lua, 1, "embedded NUL in path");
    }
    runner_t *state = runner(lua);
    probe_file_info_t info;
    int error = probe_workspace_stat(state->workspace, path, &info);
    if (error || info.directory || info.size > PROBE_READ_MAX) {
        return luaL_error(lua, "cannot read workspace file (%d)", error ? error : EFBIG);
    }
    luaL_Buffer buffer;
    char *data = luaL_buffinitsize(lua, &buffer, (size_t)info.size);
    size_t used;
    error = probe_workspace_read(state->workspace, path, 0, data, (size_t)info.size, &used);
    if (error) {
        return luaL_error(lua, "cannot read workspace file (%d)", error);
    }
    luaL_pushresultsize(&buffer, used);
    return 1;
}

static int read_pin(lua_State *lua)
{
    size_t length;
    const char *name = luaL_checklstring(lua, 1, &length);
    if (strlen(name) != length) return luaL_argerror(lua, 1, "embedded NUL in probe name");
    int level;
    const int error = runner(lua)->io->read_pin(name, &level);
    if (error) return luaL_error(lua, "cannot read probe input (%d)", error);
    lua_pushinteger(lua, level);
    return 1;
}

static int list_devices(lua_State *lua)
{
    size_t length;
    const char *path = luaL_optlstring(lua, 1, "/dev/guition", &length);
    if (strlen(path) != length) return luaL_argerror(lua, 1, "embedded NUL in path");
    size_t count;
    const probe_device_t *devices = runner(lua)->io->list_devices(path, &count);
    if (!devices) return luaL_error(lua, "unknown device directory: %s", path);
    lua_createtable(lua, (int)count, 0);
    for (size_t i = 0; i < count; ++i) {
        const probe_device_t *device = &devices[i];
        lua_createtable(lua, 0, 11);
        const struct { const char *key, *value; } fields[] = {
            {"name", device->name}, {"path", device->path}, {"role", device->role}, {"signal", device->signal},
            {"function", device->function}, {"value_path", device->value_path}, {"probe", device->probe},
            {"access", device->value_path ? "read" : "metadata"}
        };
        for (size_t j = 0; j < sizeof(fields) / sizeof(fields[0]); ++j) {
            if (fields[j].value) {
                lua_pushstring(lua, fields[j].value);
                lua_setfield(lua, -2, fields[j].key);
            }
        }
        const struct { const char *key; int value; } numbers[] = {
            {"pin", device->pin ? device->pin : -1},
            {"gpio", device->gpio}, {"millivolts", device->millivolts}
        };
        for (size_t j = 0; j < sizeof(numbers) / sizeof(numbers[0]); ++j) {
            if (numbers[j].value >= 0) {
                lua_pushinteger(lua, numbers[j].value);
                lua_setfield(lua, -2, numbers[j].key);
            }
        }
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static int gpio_get_level(lua_State *lua)
{
    const lua_Integer gpio = luaL_checkinteger(lua, 1);
    int level;
    if (gpio < 0 || gpio > INT_MAX) {
        return luaL_argerror(lua, 1, "expected a P4 GPIO number");
    }
    const int error = runner(lua)->io->read_gpio((int)gpio, &level);
    if (error == ENOENT) {
        return luaL_error(lua, "P4 GPIO %d is unavailable for input; see probe.devices('/dev/guition/jp1')",
                          (int)gpio);
    }
    if (error) return luaL_error(lua, "cannot read P4 GPIO %d (%d)", (int)gpio, error);
    lua_pushinteger(lua, level);
    return 1;
}

static const char read_handle[] = "probe.read_handle";
typedef struct {
    size_t size, position;
    bool closed;
    char data[];
} read_handle_t;

static int open_error(lua_State *lua, const char *message, int error)
{
    lua_pushnil(lua);
    lua_pushstring(lua, message);
    lua_pushinteger(lua, error);
    return 3;
}

static int io_open(lua_State *lua)
{
    size_t length, mode_length;
    const char *path = luaL_checklstring(lua, 1, &length);
    const char *mode = luaL_optlstring(lua, 2, "r", &mode_length);
    if (strlen(path) != length) return luaL_argerror(lua, 1, "embedded NUL in path");
    if (mode[0] != 'r' || (mode_length != 1 && (mode_length != 2 || mode[1] != 'b'))) {
        return open_error(lua, "io.open supports read-only modes r and rb", EACCES);
    }
    const runner_t *state = runner(lua);
    read_handle_t *file;
    if (path[0] == '/') {
        int level;
        const int error = state->io && state->io->read_value ? state->io->read_value(path, &level) : ENOENT;
        if (error) return open_error(lua, "cannot read device path; see list_devices", error);
        file = lua_newuserdatauv(lua, sizeof(*file) + 2, 0);
        *file = (read_handle_t){.size = 2};
        file->data[0] = level ? '1' : '0';
        file->data[1] = '\n';
    } else {
        probe_file_info_t info;
        int error = probe_workspace_stat(state->workspace, path, &info);
        if (error) return open_error(lua, "cannot open workspace file", error);
        if (info.directory) return open_error(lua, "workspace path is a directory", EISDIR);
        if (info.size > PROBE_READ_MAX) return open_error(lua, "workspace file exceeds 8192 bytes", EFBIG);
        file = lua_newuserdatauv(lua, sizeof(*file) + (size_t)info.size, 0);
        *file = (read_handle_t){0};
        error = probe_workspace_read(state->workspace, path, 0, file->data, (size_t)info.size, &file->size);
        if (error) return open_error(lua, "cannot read workspace file", error);
    }
    luaL_setmetatable(lua, read_handle);
    return 1;
}

static int io_read(lua_State *lua)
{
    read_handle_t *file = luaL_checkudata(lua, 1, read_handle);
    if (file->closed) return luaL_error(lua, "attempt to use a closed file");
    const char *start = file->data + file->position;
    const size_t remaining = file->size - file->position;
    size_t size, advance;
    if (lua_type(lua, 2) == LUA_TNUMBER) {
        const lua_Integer count = luaL_checkinteger(lua, 2);
        if (count < 0) return luaL_argerror(lua, 2, "negative byte count");
        if (!remaining) return 0;
        size = advance = (lua_Unsigned)count < remaining ? (size_t)count : remaining;
    } else {
        const char *format = luaL_optstring(lua, 2, "l");
        if (*format == '*') ++format;
        if (!strcmp(format, "a")) {
            size = advance = remaining;
        } else if (!strcmp(format, "l") || !strcmp(format, "L")) {
            if (!remaining) return 0;
            const char *newline = memchr(start, '\n', remaining);
            size = newline ? (size_t)(newline - start) : remaining;
            advance = size + (newline != NULL);
            if (*format == 'L') size = advance;
        } else {
            return luaL_argerror(lua, 2, "expected l, L, a, or a byte count");
        }
    }
    lua_pushlstring(lua, start, size);
    file->position += advance;
    return 1;
}

static int io_close(lua_State *lua)
{
    read_handle_t *file = luaL_checkudata(lua, 1, read_handle);
    file->closed = true;
    lua_pushboolean(lua, 1);
    return 1;
}

static int evaluate(lua_State *lua)
{
    const struct { const char *name; lua_CFunction open; } libraries[] = {
        {LUA_GNAME, luaopen_base}, {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8},
    };
    for (size_t i = 0; i < sizeof(libraries) / sizeof(libraries[0]); ++i) {
        luaL_requiref(lua, libraries[i].name, libraries[i].open, 1);
        lua_pop(lua, 1);
    }
    const char *const removed[] = {"load", "loadfile", "dofile", "pcall", "xpcall", "collectgarbage", "warn"};
    for (size_t i = 0; i < sizeof(removed) / sizeof(removed[0]); ++i) {
        lua_pushnil(lua);
        lua_setglobal(lua, removed[i]);
    }
    lua_pushcfunction(lua, capture_print);
    lua_setglobal(lua, "print");
    lua_newtable(lua);
    lua_pushcfunction(lua, read_file);
    lua_setfield(lua, -2, "read");
    lua_setglobal(lua, "workspace");

    luaL_newmetatable(lua, read_handle);
    lua_pushliteral(lua, "read-only file");
    lua_setfield(lua, -2, "__metatable");
    lua_pushcfunction(lua, io_close);
    lua_setfield(lua, -2, "__close");
    lua_newtable(lua);
    lua_pushcfunction(lua, io_read);
    lua_setfield(lua, -2, "read");
    lua_pushcfunction(lua, io_close);
    lua_setfield(lua, -2, "close");
    lua_setfield(lua, -2, "__index");
    lua_pop(lua, 1);
    lua_newtable(lua);
    lua_pushcfunction(lua, io_open);
    lua_setfield(lua, -2, "open");
    lua_setglobal(lua, "io");

    const runner_t *state = runner(lua);
    if (state->io) {
        lua_newtable(lua);
        if (state->io->read_pin) {
            lua_pushcfunction(lua, read_pin);
            lua_setfield(lua, -2, "read");
        }
        if (state->io->list_devices) {
            lua_pushcfunction(lua, list_devices);
            lua_setfield(lua, -2, "devices");
        }
        lua_setglobal(lua, "probe");
        if (state->io->read_gpio) {
            lua_newtable(lua);
            lua_pushcfunction(lua, gpio_get_level);
            lua_setfield(lua, -2, "gpio_get_level");
            lua_setglobal(lua, "esp");
        }
    }
    if (luaL_loadbufferx(lua, state->code, state->code_length, state->path, "t") != LUA_OK) {
        return lua_error(lua);
    }
    lua_sethook(lua, budget_hook, LUA_MASKCOUNT, HOOK_INTERVAL);
    lua_call(lua, 0, 0);
    return 0;
}

static int run_script(const probe_workspace_t *workspace, const char *path,
                      const probe_lua_io_t *io, cJSON **result)
{
    if (!result || !path) {
        return EINVAL;
    }
    *result = NULL;
    const size_t length = strlen(path);
    if (length < 5 || strcmp(path + length - 4, ".lua")) {
        return EINVAL;
    }
    probe_file_info_t info;
    int error = probe_workspace_stat(workspace, path, &info);
    if (error || info.directory || info.size > SOURCE_LIMIT) {
        return error ? error : info.directory ? EISDIR : EFBIG;
    }
    runner_t *state = calloc(1, sizeof(*state));
    const size_t code_size = info.size ? (size_t)info.size : 1;
#ifdef ESP_PLATFORM
    char *code = heap_caps_malloc(code_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    char *code = malloc(code_size);
#endif
    if (!state || !code) {
        free(state);
        free(code);
        return ENOMEM;
    }
    while (!error && state->code_length < info.size) {
        const size_t remaining = (size_t)info.size - state->code_length;
        const size_t capacity = remaining < PROBE_READ_MAX ? remaining : PROBE_READ_MAX;
        size_t read = 0;
        error = probe_workspace_read(workspace, path, state->code_length, code + state->code_length,
                                     capacity, &read);
        if (!error && read != capacity) error = EIO;
        state->code_length += read;
    }
    state->workspace = workspace;
    state->path = path;
    state->code = code;
    state->io = io;
    lua_State *lua = error ? NULL : lua_newstate(allocate, state);
    if (!error && !lua) {
        error = ENOMEM;
    }
    if (lua) {
        *(runner_t **)lua_getextraspace(lua) = state;
        lua_pushcfunction(lua, evaluate);
        const int status = lua_pcall(lua, 0, 0, 0);
        char message[512] = "Lua error";
        if (status != LUA_OK && lua_type(lua, -1) == LUA_TSTRING) {
            size_t message_size;
            const char *error_text = lua_tolstring(lua, -1, &message_size);
            bool truncated = false;
            copy_text(message, sizeof(message) - 1, error_text, message_size, &truncated);
        }
        cJSON *root = cJSON_CreateObject();
        if (!root || !cJSON_AddBoolToObject(root, "ok", status == LUA_OK) ||
            !cJSON_AddStringToObject(root, "stdout", state->output) ||
            !cJSON_AddBoolToObject(root, "truncated", state->truncated) ||
            (status != LUA_OK && !cJSON_AddStringToObject(root, "error", message))) {
            cJSON_Delete(root);
            error = ENOMEM;
        } else {
            *result = root;
        }
        lua_close(lua);
    }
    free(code);
    free(state);
    return error;
}

int probe_lua_run(const probe_workspace_t *workspace, const char *path, cJSON **result)
{
    return probe_lua_run_with_pin_reader(workspace, path, NULL, result);
}

int probe_lua_run_with_pin_reader(const probe_workspace_t *workspace, const char *path,
                                 probe_lua_pin_read_fn pin_reader, cJSON **result)
{
    const probe_lua_io_t io = {.read_pin = pin_reader};
    return probe_lua_run_with_io(workspace, path, pin_reader ? &io : NULL, result);
}

int probe_lua_run_with_io(const probe_workspace_t *workspace, const char *path,
                          const probe_lua_io_t *io, cJSON **result)
{
    probe_workspace_enter(workspace);
    const int error = run_script(workspace, path, io, result);
    probe_workspace_leave(workspace);
    return error;
}
