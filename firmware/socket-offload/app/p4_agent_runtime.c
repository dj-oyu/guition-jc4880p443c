#include "p4_agent_runtime.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "http_parser.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "p4_device_catalog.h"
#include "p4_sdio_socket.h"
#include "p4_socket_transport.h"
#include "p4_workspace.h"
#include "probe_lua.h"

enum { RESPONSE_LIMIT = 65536, IO_TIMEOUT_MS = 30000, RESPONSE_TIMEOUT_US = 75000000 };
static const char *const tag = "agent_runtime";
typedef struct {
    char provider[32];
    char name[96];
    char url[384];
    char key[ZCLAW_KEY_BYTES];
} model_settings_t;

static struct {
    zclaw_model_t model;
    model_settings_t config;
    zclaw_registry_t registry;
    bool ready, tools_ready;
} runtime;

static int file_tool(void *context, const char *name, const cJSON *args, cJSON **result)
{
    const int error = probe_tools_call(context, name, args, result);
    ESP_LOGI(tag, "Tool %s returned %d", name, error);
    return error;
}

static int sample_gpio(gpio_num_t pin, int *level)
{
    const gpio_config_t config = {
        .pin_bit_mask = UINT64_C(1) << pin, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE
    };
    if (gpio_config(&config) != ESP_OK) return EIO;
    *level = gpio_get_level(pin);
    return 0;
}

static int read_probe(const char *name, bool by_path, gpio_num_t *pin, int *level)
{
    if (!name) return EINVAL;
    size_t count;
    const probe_device_t *devices = p4_device_list(P4_JP1_PATH, &count);
    size_t i = 0;
    for (; i < count; ++i) {
        const char *key = by_path ? devices[i].value_path : devices[i].probe;
        if (key && !strcmp(name, key)) break;
    }
    if (i == count) return by_path ? ENOENT : EINVAL;
    *pin = (gpio_num_t)devices[i].gpio;
    return sample_gpio(*pin, level);
}

static int lua_read_gpio(int gpio, int *level)
{
    size_t count;
    const probe_device_t *devices = p4_device_list(P4_JP1_PATH, &count);
    for (size_t i = 0; i < count; ++i) {
        if (devices[i].value_path && devices[i].gpio == gpio) {
            return sample_gpio((gpio_num_t)gpio, level);
        }
    }
    return ENOENT;
}

static int lua_read_probe(const char *name, int *level)
{
    gpio_num_t pin;
    return read_probe(name, false, &pin, level);
}

static int lua_read_value(const char *path, int *level)
{
    gpio_num_t pin;
    return read_probe(path, true, &pin, level);
}

static int list_devices(void *context, const char *name, const cJSON *args, cJSON **result)
{
    (void)context;
    (void)name;
    const cJSON *arg = cJSON_GetObjectItemCaseSensitive(args, "path");
    if (arg && !cJSON_IsString(arg)) return EINVAL;
    const char *path = arg ? arg->valuestring : P4_DEVICE_ROOT;
    size_t count;
    const probe_device_t *devices = p4_device_list(path, &count);
    if (!devices) return ENOENT;

    cJSON *root = cJSON_CreateObject();
    if (!root) return ENOMEM;
    cJSON *items = cJSON_AddArrayToObject(root, "devices");
    if (!items || !cJSON_AddStringToObject(root, "path", path) ||
        !cJSON_AddStringToObject(root, "board", "JC4880P443C_I_W") ||
        !cJSON_AddStringToObject(root, "schematic", "JC4880P443 V1.0")) goto no_memory;
    for (size_t i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(items, item)) {
            cJSON_Delete(item);
            goto no_memory;
        }
        const probe_device_t *device = &devices[i];
        const struct { const char *key, *value; } fields[] = {
            {"name", device->name}, {"path", device->path}, {"role", device->role}, {"signal", device->signal},
            {"function", device->function}, {"value_path", device->value_path}, {"probe", device->probe},
            {"access", device->value_path ? "read" : "metadata"}
        };
        for (size_t j = 0; j < sizeof(fields) / sizeof(fields[0]); ++j) {
            if (fields[j].value && !cJSON_AddStringToObject(item, fields[j].key, fields[j].value)) {
                goto no_memory;
            }
        }
        if ((device->pin && !cJSON_AddNumberToObject(item, "pin", device->pin)) ||
            (device->gpio >= 0 && !cJSON_AddNumberToObject(item, "gpio", device->gpio)) ||
            (device->millivolts >= 0 && !cJSON_AddNumberToObject(item, "millivolts", device->millivolts))) {
            goto no_memory;
        }
    }
    *result = root;
    return 0;

no_memory:
    cJSON_Delete(root);
    return ENOMEM;
}

static int run_lua(void *context, const char *name, const cJSON *args, cJSON **result)
{
    const cJSON *path = cJSON_GetObjectItemCaseSensitive(args, "path");
    static const probe_lua_io_t io = {
        .read_pin = lua_read_probe, .read_value = lua_read_value, .list_devices = p4_device_list,
        .read_gpio = lua_read_gpio
    };
    const int error = probe_lua_run_with_io(context, cJSON_GetStringValue(path), &io, result);
    const bool script_failed = !error && cJSON_HasObjectItem(*result, "error");
    ESP_LOGI(tag, "Tool %s returned %d%s", name, error, script_failed ? " (script error)" : "");
    return error;
}

static int gpio_read(void *context, const char *name, const cJSON *args, cJSON **result)
{
    (void)context;
    (void)name;
    const cJSON *alias = cJSON_GetObjectItemCaseSensitive(args, "probe");
    gpio_num_t pin;
    int level;
    const int error = read_probe(cJSON_GetStringValue(alias), false, &pin, &level);
    if (error) return error;
    cJSON *value = cJSON_CreateObject();
    if (!value || !cJSON_AddNumberToObject(value, "gpio", pin) ||
        !cJSON_AddNumberToObject(value, "level", level)) {
        cJSON_Delete(value);
        return ENOMEM;
    }
    *result = value;
    return 0;
}

static bool model_field(const char *text, size_t capacity)
{
    if (!text || !*text || strnlen(text, capacity) == capacity) {
        return false;
    }
    for (; *text; ++text) {
        if ((unsigned char)*text < '!' || (unsigned char)*text > '~') {
            return false;
        }
    }
    return true;
}

static bool configured_model(model_settings_t *config, zclaw_provider_t *provider)
{
    if (!model_field(config->provider, sizeof(config->provider)) ||
        !model_field(config->name, sizeof(config->name)) ||
        (*config->key && !model_field(config->key, sizeof(config->key)))) {
        return false;
    }
    if (!strcmp(config->provider, "openai")) {
        *provider = ZCLAW_OPENAI;
        strcpy(config->url, "https://api.openai.com/v1/responses");
        return *config->key != 0;
    }
    if (!strcmp(config->provider, "anthropic")) {
        *provider = ZCLAW_ANTHROPIC;
        strcpy(config->url, "https://api.anthropic.com/v1/messages");
        return *config->key != 0;
    }
    if (!strcmp(config->provider, "openai-compatible")) {
        *provider = ZCLAW_OPENAI_COMPATIBLE;
    } else if (!strcmp(config->provider, "anthropic-compatible")) {
        *provider = ZCLAW_ANTHROPIC;
    } else {
        return false;
    }
    if (!model_field(config->url, sizeof(config->url))) {
        return false;
    }
    const bool secure = !strncmp(config->url, "https://", 8);
    if (!secure && (*config->key || strncmp(config->url, "http://", 7))) {
        return false;
    }
    if (strpbrk(config->url, "#\\")) return false;
    struct http_parser_url parsed = {0};
    return http_parser_parse_url(config->url, strlen(config->url), 0, &parsed) == 0 &&
           (parsed.field_set & (1U << UF_HOST)) && !(parsed.field_set & (1U << UF_USERINFO)) &&
           (!(parsed.field_set & (1U << UF_PORT)) || parsed.port);
}

esp_err_t p4_agent_save_model(const char *provider, const char *model, const char *key,
                             const char *endpoint)
{
    model_settings_t config = {0};
    if (!model_field(provider, sizeof(config.provider)) || !model_field(model, sizeof(config.name)) ||
        !key || (*key && !model_field(key, sizeof(config.key))) ||
        (endpoint && !model_field(endpoint, sizeof(config.url)))) {
        return ESP_ERR_INVALID_ARG;
    }
    strcpy(config.provider, provider);
    strcpy(config.name, model);
    strcpy(config.key, key);
    if (endpoint) {
        strcpy(config.url, endpoint);
    }
    zclaw_provider_t encoding;
    esp_err_t error = ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    if (configured_model(&config, &encoding)) {
        error = nvs_open("agent", NVS_READWRITE, &handle);
        if (error == ESP_OK) {
            error = nvs_set_blob(handle, "model", &config, sizeof(config));
            if (error == ESP_OK) {
                error = nvs_commit(handle);
            }
            nvs_close(handle);
        }
    }
    mbedtls_platform_zeroize(&config, sizeof(config));
    return error;
}

static bool load_model(model_settings_t *config, zclaw_provider_t *provider)
{
    nvs_handle_t handle;
    if (nvs_open("agent", NVS_READONLY, &handle) == ESP_OK) {
        size_t length = sizeof(*config);
        const esp_err_t error = nvs_get_blob(handle, "model", config, &length);
        nvs_close(handle);
        if (error == ESP_OK && length == sizeof(*config) &&
            configured_model(config, provider)) {
            return true;
        }
    }
    mbedtls_platform_zeroize(config, sizeof(*config));
    FILE *file = fopen(P4_SD_ROOT "/agent.cfg", "rb");
    if (!file) {
        return false;
    }
    bool valid = p4_workspace_config_line(file, config->provider, sizeof(config->provider)) &&
                 p4_workspace_config_line(file, config->name, sizeof(config->name)) &&
                 p4_workspace_config_line(file, config->key, sizeof(config->key));
    if (valid && (!strcmp(config->provider, "openai-compatible") ||
                  !strcmp(config->provider, "anthropic-compatible"))) {
        valid = p4_workspace_config_line(file, config->url, sizeof(config->url));
    }
    fclose(file);
    return valid && configured_model(config, provider);
}

static bool register_tools(const probe_workspace_t *workspace)
{
    runtime.registry = (zclaw_registry_t){0};
    size_t count;
    const probe_tool_t *files = probe_tools_catalog(&count);
    for (size_t i = 0; i < count; ++i) {
        const zclaw_tool_t tool = {
            .spec = { files[i].name, files[i].description, files[i].input_schema },
            .call = file_tool, .context = (void *)workspace
        };
        if (zclaw_register_tool(&runtime.registry, &tool)) {
            return false;
        }
    }
    const zclaw_tool_t extras[] = {
        {{"run_lua", "Run a Lua file in the workspace. Returns stdout and any Lua error. "
          "Use print() for output and read-only io.open(path, 'r') for workspace files up to 8192 bytes "
          "or device value_path entries from list_devices; handles support read and close. "
          "For a wired input use esp.gpio_get_level(gpio), e.g. esp.gpio_get_level(52) returns 0 or 1. "
          "Pass the P4 GPIO number from a readable probe.devices('/dev/guition/jp1') row. "
          "probe.read(alias) also samples the input.",
          "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
          "\"required\":[\"path\"],\"additionalProperties\":false}"},
         run_lua, (void *)workspace},
        {{"gpio_read", "Read a wired JP1 digital input. probe0 is P4 GPIO52 and probe1 is P4 GPIO51. "
          "Use only for the input the user says is connected.",
          "{\"type\":\"object\",\"properties\":{\"probe\":{\"type\":\"string\",\"enum\":[\"probe0\",\"probe1\"]}},"
          "\"required\":[\"probe\"],\"additionalProperties\":false}"},
         gpio_read, NULL},
        {{"list_devices", "List board connectors under /dev/guition (the default). "
          "Use /dev/guition/jp1 for all 26 physical positions. "
          "Only entries with value_path can be sampled; other entries describe schematic wiring.",
          "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"additionalProperties\":false}"},
         list_devices, NULL}
    };
    for (size_t i = 0; i < sizeof(extras) / sizeof(extras[0]); ++i) {
        if (zclaw_register_tool(&runtime.registry, &extras[i])) {
            return false;
        }
    }
    return true;
}

const zclaw_registry_t *p4_agent_tools(void)
{
    const probe_workspace_t *workspace = p4_workspace();
    if (!workspace) return NULL;
    probe_workspace_enter(workspace);
    if (!runtime.tools_ready) runtime.tools_ready = register_tools(workspace);
    const bool ready = runtime.tools_ready;
    probe_workspace_leave(workspace);
    return ready ? &runtime.registry : NULL;
}

const char *p4_agent_runtime_init(void)
{
    if (runtime.ready) {
        return NULL;
    }
    if (!p4_workspace()) {
        ESP_LOGW(tag, "Workspace directory unavailable");
        return "Workspace unavailable. Update the partition table or use a card with an agent/ folder.";
    }
    if (!load_model(&runtime.config, &runtime.model.provider)) {
        ESP_LOGW(tag, "Provider configuration missing or invalid");
        return "Set the model and API key using Settings > PC Setup.";
    }
    runtime.model.name = runtime.config.name;
    if (!p4_agent_tools()) {
        ESP_LOGE(tag, "Tool registration failed");
        return "Tool registration failed.";
    }
    runtime.ready = true;
    return NULL;
}

static int read_response(esp_http_client_handle_t http, char **response)
{
    const int64_t deadline = esp_timer_get_time() + RESPONSE_TIMEOUT_US;
    size_t capacity = 4096, length = 0;
    char *buffer = heap_caps_malloc(capacity + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buffer) {
        return ENOMEM;
    }
    int error = 0;
    for (;;) {
        if (esp_timer_get_time() >= deadline) {
            error = ETIMEDOUT;
            break;
        }
        if (length == capacity) {
            if (capacity == RESPONSE_LIMIT) {
                char extra;
                const int count = esp_http_client_read(http, &extra, 1);
                error = count > 0 ? EFBIG :
                        count == 0 && esp_http_client_is_complete_data_received(http) ? 0 : EIO;
                break;
            }
            capacity *= 2;
            char *next = heap_caps_realloc(buffer, capacity + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!next) {
                error = ENOMEM;
                break;
            }
            buffer = next;
        }
        const int count = esp_http_client_read(http, buffer + length, capacity - length);
        if (count <= 0) {
            if (count < 0 || !esp_http_client_is_complete_data_received(http)) {
                error = EIO;
            }
            break;
        }
        length += count;
    }
    if (error) {
        free(buffer);
    } else {
        buffer[length] = 0;
        *response = buffer;
    }
    return error;
}

static int request_model(const model_settings_t *settings, zclaw_provider_t provider,
                         const char *request, size_t length, char **response)
{
    if (!p4_sdio_link_ready()) return ENOTCONN;
    const bool secure = !strncmp(settings->url, "https://", 8);
    esp_transport_handle_t transport = p4_socket_transport_init(secure);
    if (!transport) {
        return ENOMEM;
    }
    const esp_http_client_config_t config = {
        .url = settings->url, .transport = transport, .method = HTTP_METHOD_POST,
        .timeout_ms = IO_TIMEOUT_MS, .disable_auto_redirect = true,
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    int error = EIO;
    if (http) {
        char bearer[ZCLAW_BEARER_BYTES] = {0};
        esp_err_t status = esp_http_client_set_header(http, "Content-Type", "application/json");
        if (status == ESP_OK && provider == ZCLAW_ANTHROPIC) {
            if (*settings->key) {
                status = esp_http_client_set_header(http, "x-api-key", settings->key);
            }
            if (status == ESP_OK) {
                status = esp_http_client_set_header(http, "anthropic-version", "2023-06-01");
            }
        } else if (status == ESP_OK && *settings->key) {
            status = zclaw_bearer_auth(settings->key, bearer, sizeof(bearer)) ?
                     esp_http_client_set_header(http, "Authorization", bearer) : ESP_ERR_INVALID_ARG;
        }
        if (status == ESP_OK && esp_http_client_open(http, length) == ESP_OK) {
            size_t sent = 0;
            while (sent < length) {
                const size_t remaining = length - sent;
                const int count = esp_http_client_write(http, request + sent, remaining > 4096 ? 4096 : remaining);
                if (count <= 0) {
                    break;
                }
                sent += count;
            }
            if (sent == length && esp_http_client_fetch_headers(http) >= 0) {
                const int http_status = esp_http_client_get_status_code(http);
                ESP_LOGI(tag, "Provider HTTP status %d", http_status);
                if (http_status == 200) {
                    error = read_response(http, response);
                } else {
                    error = http_status == 401 || http_status == 403 ? EACCES :
                            http_status == 429 ? EAGAIN : EPROTO;
                }
            }
        }
        esp_http_client_cleanup(http);
    }
    esp_transport_destroy(transport);
    return error;
}

static int https_exchange(void *context, const char *request, size_t length, char **response)
{
    (void)context;
    return request_model(&runtime.config, runtime.model.provider, request, length, response);
}

static char *check_request(const model_settings_t *settings, zclaw_provider_t provider)
{
    static const char prompt[] = "Reply with OK.";
    cJSON *root = cJSON_CreateObject();
    char *json = NULL;
    if (!cJSON_AddStringToObject(root, "model", settings->name)) goto done;
    if (provider == ZCLAW_OPENAI) {
        if (!cJSON_AddStringToObject(root, "input", prompt) ||
            !cJSON_AddBoolToObject(root, "store", false) ||
            !cJSON_AddNumberToObject(root, "max_output_tokens", 128)) goto done;
    } else {
        cJSON *messages = cJSON_AddArrayToObject(root, "messages");
        cJSON *user = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(messages, user)) {
            cJSON_Delete(user);
            goto done;
        }
        if (!cJSON_AddStringToObject(user, "role", "user") ||
            !cJSON_AddStringToObject(user, "content", prompt) ||
            !cJSON_AddNumberToObject(root, "max_tokens", 128)) goto done;
    }
    json = cJSON_PrintUnformatted(root);
done:
    cJSON_Delete(root);
    return json;
}

int p4_agent_check_model(void)
{
    model_settings_t settings = {0};
    zclaw_provider_t provider;
    const bool loaded = load_model(&settings, &provider);
    char *request = loaded ? check_request(&settings, provider) : NULL;
    char *response = NULL;
    int error = !loaded ? ENOENT : !request ? ENOMEM :
                request_model(&settings, provider, request, strlen(request), &response);
    if (!error) {
        cJSON *root = cJSON_ParseWithOpts(response, NULL, true);
        const char *list = provider == ZCLAW_OPENAI ? "output" :
                           provider == ZCLAW_ANTHROPIC ? "content" : "choices";
        const cJSON *fault = cJSON_GetObjectItemCaseSensitive(root, "error");
        if (!cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(root, list)) ||
            (fault && !cJSON_IsNull(fault))) error = EPROTO;
        cJSON_Delete(root);
    }
    mbedtls_platform_zeroize(&settings, sizeof(settings));
    free(request);
    free(response);
    return error;
}

int p4_agent_runtime_turn(zclaw_session_t *conversation, const char *prompt, char *response, size_t capacity,
                          zclaw_continue_fn should_continue, zclaw_tool_event_fn tool_event, void *context)
{
    const zclaw_agent_t agent = {
        .model = &runtime.model, .registry = &runtime.registry, .exchange = https_exchange,
        .should_continue = should_continue, .context = context, .tool_event = tool_event
    };
    if (!runtime.ready) {
        return ENODEV;
    }
    const int error = zclaw_agent_turn(&agent, conversation, prompt, response, capacity);
    ESP_LOGI(tag, "Turn returned %d", error);
    return error;
}
