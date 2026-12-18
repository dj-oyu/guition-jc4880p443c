#include "esp_err.h"
#include "nvs_flash.h"
#include "p4_panel.h"
#include "p4_standby.h"
#include "p4_ui.h"

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    p4_standby_prepare_boot();
    ESP_ERROR_CHECK(panel_init());
    p4_ui_run();
}
