#include "zclaw_agent.h"

#include <errno.h>
#include <string.h>

static const zclaw_tool_t *find_tool(const zclaw_registry_t *registry, const char *name)
{
    for (size_t i = 0; i < registry->count; ++i) {
        if (!strcmp(registry->tools[i].spec.name, name)) {
            return &registry->tools[i];
        }
    }
    return NULL;
}

int zclaw_register_tool(zclaw_registry_t *registry, const zclaw_tool_t *tool)
{
    if (!registry || !tool || !tool->call || !tool->spec.name || !*tool->spec.name ||
        strlen(tool->spec.name) > 63 ||
        strspn(tool->spec.name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") !=
            strlen(tool->spec.name) || !tool->spec.description || !tool->spec.input_schema_json) {
        return EINVAL;
    }
    if (find_tool(registry, tool->spec.name)) {
        return EEXIST;
    }
    if (registry->count == ZCLAW_MAX_TOOLS) {
        return ENOSPC;
    }
    cJSON *schema = cJSON_ParseWithOpts(tool->spec.input_schema_json, NULL, true);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(schema, "type"));
    const bool valid = cJSON_IsObject(schema) && type && !strcmp(type, "object");
    cJSON_Delete(schema);
    if (!valid) {
        return EINVAL;
    }
    registry->tools[registry->count++] = *tool;
    return 0;
}

int zclaw_tool_call(const zclaw_registry_t *registry, const char *name, const cJSON *args, cJSON **result)
{
    if (!result) {
        return EINVAL;
    }
    *result = NULL;
    if (!registry || !name || !cJSON_IsObject(args)) {
        return EINVAL;
    }
    const zclaw_tool_t *tool = find_tool(registry, name);
    if (!tool) {
        return ENOSYS;
    }
    const int error = tool->call(tool->context, name, args, result);
    if (error) {
        cJSON_Delete(*result);
        *result = NULL;
    }
    return error;
}

int zclaw_tool_request(const zclaw_registry_t *registry, const char *method,
                       const cJSON *params, cJSON **result)
{
    if (!result) {
        return EINVAL;
    }
    *result = NULL;
    if (!registry || !method) {
        return EINVAL;
    }
    if (strcmp(method, "tools/call") == 0) {
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "name"));
        return zclaw_tool_call(registry, name, cJSON_GetObjectItemCaseSensitive(params, "arguments"), result);
    }
    if (strcmp(method, "tools/list") != 0) {
        return ENOSYS;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *list = root ? cJSON_AddArrayToObject(root, "tools") : NULL;
    if (!list) {
        cJSON_Delete(root);
        return ENOMEM;
    }
    for (size_t i = 0; i < registry->count; ++i) {
        const zclaw_tool_spec_t *spec = &registry->tools[i].spec;
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(list, item)) {
            cJSON_Delete(item);
            cJSON_Delete(root);
            return ENOMEM;
        }
        cJSON *schema = cJSON_Parse(spec->input_schema_json);
        if (!schema || !cJSON_AddItemToObject(item, "inputSchema", schema)) {
            cJSON_Delete(schema);
            cJSON_Delete(root);
            return ENOMEM;
        }
        if (!cJSON_AddStringToObject(item, "name", spec->name) ||
            !cJSON_AddStringToObject(item, "description", spec->description)) {
            cJSON_Delete(root);
            return ENOMEM;
        }
    }
    *result = root;
    return 0;
}
