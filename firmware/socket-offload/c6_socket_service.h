#pragma once

#include "esp_err.h"
#include "microlink.h"

/* Register once after ESP-Hosted is initialized. The client may connect later. */
esp_err_t c6_socket_service_start(microlink_t *tailnet);
