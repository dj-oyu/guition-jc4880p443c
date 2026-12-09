#pragma once

#include <stdbool.h>

#include "esp_transport.h"

/* The caller owns the handle and destroys it after the HTTP client. */
esp_transport_handle_t p4_socket_transport_init(bool secure);
