#include "zclaw_agent.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { FRAME_MAX = 65536 };

static int transfer(zclaw_stream_io_fn io, void *context, void *buffer, size_t size)
{
    uint8_t *bytes = buffer;
    for (size_t done = 0; done < size;) {
        const int count = io(context, bytes + done, size - done);
        if (!count && !done) {
            return ENODATA;
        }
        if (count <= 0 || (size_t)count > size - done) {
            return EIO;
        }
        done += count;
    }
    return 0;
}

static char *response_for(const zclaw_registry_t *registry, const cJSON *request)
{
    cJSON *response = cJSON_CreateObject();
    if (!response) {
        return NULL;
    }
    const cJSON *id_in = cJSON_GetObjectItemCaseSensitive(request, "id");
    const bool valid_id = cJSON_IsString(id_in) || cJSON_IsNumber(id_in);
    cJSON *id = valid_id ? cJSON_Duplicate(id_in, true) : cJSON_CreateNull();
    if (!id || !cJSON_AddItemToObject(response, "id", id)) {
        cJSON_Delete(id);
        cJSON_Delete(response);
        return NULL;
    }
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "method"));
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
    cJSON *value = NULL;
    int error = EINVAL;
    if (cJSON_IsObject(request) && valid_id && method) {
        error = zclaw_tool_request(registry, method, params, &value);
    }
    bool encoded;
    if (error) {
        cJSON *details = cJSON_AddObjectToObject(response, "error");
        encoded = details && cJSON_AddNumberToObject(details, "code", error) &&
                  cJSON_AddStringToObject(details, "message", strerror(error));
    } else {
        if (!value) {
            value = cJSON_CreateNull();
        }
        encoded = value && cJSON_AddItemToObject(response, "result", value);
        if (!encoded) {
            cJSON_Delete(value);
        }
    }
    char *json = encoded ? cJSON_PrintUnformatted(response) : NULL;
    cJSON_Delete(response);
    return json;
}

int zclaw_tool_stream(const zclaw_registry_t *registry, zclaw_stream_io_fn read,
                      zclaw_stream_io_fn write, void *context)
{
    if (!registry || !read || !write) {
        return EINVAL;
    }
    for (;;) {
        uint8_t header[4];
        int error = transfer(read, context, header, sizeof(header));
        if (error) {
            return error == ENODATA ? 0 : error;
        }
        const uint32_t length = (uint32_t)header[0] << 24 | (uint32_t)header[1] << 16 |
                                (uint32_t)header[2] << 8 | header[3];
        if (!length || length > FRAME_MAX) {
            return EFBIG;
        }
        char *text = malloc(length + 1);
        if (!text) {
            return ENOMEM;
        }
        error = transfer(read, context, text, length);
        text[length] = 0;
        cJSON *request = error || memchr(text, 0, length) ? NULL : cJSON_ParseWithOpts(text, NULL, true);
        free(text);
        if (error) {
            return error;
        }
        char *response = response_for(registry, request);
        cJSON_Delete(request);
        if (!response) {
            return ENOMEM;
        }
        const size_t size = strlen(response);
        if (size > FRAME_MAX) {
            free(response);
            return EFBIG;
        }
        header[0] = size >> 24;
        header[1] = size >> 16;
        header[2] = size >> 8;
        header[3] = size;
        error = transfer(write, context, header, sizeof(header));
        if (!error) {
            error = transfer(write, context, response, size);
        }
        free(response);
        if (error) {
            return error;
        }
    }
}
