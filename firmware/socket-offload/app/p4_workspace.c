#include "p4_workspace.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#include "driver/sdmmc_host.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static StaticSemaphore_t mutex_storage;
static SemaphoreHandle_t workspace_mutex;

static void lock_files(void *context)
{
    (void)context;
    xSemaphoreTake(workspace_mutex, portMAX_DELAY);
}

static void unlock_files(void *context)
{
    (void)context;
    xSemaphoreGive(workspace_mutex);
}

static const probe_workspace_t workspace = {
    .root = P4_SD_ROOT "/agent", .writable = true, .fat_replace = true,
    .lock = lock_files, .unlock = unlock_files,
};
static const probe_workspace_t flash_workspace = {
    .root = "/agentfs/agent", .writable = true, .fat_replace = true,
    .lock = lock_files, .unlock = unlock_files,
};
static esp_ldo_channel_handle_t supply;
static sdmmc_card_t *card;
static wl_handle_t flash_volume = WL_INVALID_HANDLE;
static bool flash_ready;
static const probe_workspace_t *active_workspace;

static void mount_card(void)
{
    if (card) {
        return;
    }
    const esp_ldo_channel_config_t ldo = { .chan_id = 4, .voltage_mv = 3300 };
    esp_err_t err = esp_ldo_acquire_channel(&ldo, &supply);
    if (err != ESP_OK) {
        ESP_LOGW("workspace", "SD power: %s", esp_err_to_name(err));
        return;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0; // Slot 1 is used by ESP-Hosted for the C6.
    host.flags &= ~SDMMC_HOST_FLAG_DDR;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_43;
    slot.cmd = GPIO_NUM_44;
    slot.d0 = GPIO_NUM_39;
    slot.d1 = GPIO_NUM_40;
    slot.d2 = GPIO_NUM_41;
    slot.d3 = GPIO_NUM_42;
    slot.width = 4;
    const esp_vfs_fat_mount_config_t mount = { .max_files = 13, .format_if_mount_failed = false };
    err = esp_vfs_fat_sdmmc_mount(P4_SD_ROOT, &host, &slot, &mount, &card);
    if (err != ESP_OK) {
        card = NULL;
        esp_ldo_release_channel(supply);
        ESP_LOGW("workspace", "SD mount: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI("workspace", "microSD mounted at %s", P4_SD_ROOT);
}

static bool blank_flash_workspace(void)
{
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "agentfs");
    const void *data;
    esp_partition_mmap_handle_t handle;
    if (!partition || esp_partition_mmap(partition, 0, partition->size, ESP_PARTITION_MMAP_DATA,
                                         &data, &handle) != ESP_OK) {
        return false;
    }
    const uint32_t *words = data;
    size_t offset = 0;
    while (offset < partition->size / sizeof(*words) && words[offset] == UINT32_MAX) {
        ++offset;
    }
    esp_partition_munmap(handle);
    return offset == partition->size / sizeof(*words);
}

static void mount_flash(void)
{
    if (flash_volume != WL_INVALID_HANDLE) {
        return;
    }
    const esp_vfs_fat_mount_config_t mount = {
        .max_files = 13, .format_if_mount_failed = blank_flash_workspace()
    };
    esp_err_t error = esp_vfs_fat_spiflash_mount_rw_wl("/agentfs", "agentfs", &mount, &flash_volume);
    if (error != ESP_OK) {
        ESP_LOGW("workspace", "Internal workspace mount: %s", esp_err_to_name(error));
        return;
    }
    struct stat info;
    if (mkdir(flash_workspace.root, 0777) != 0 &&
        (errno != EEXIST || stat(flash_workspace.root, &info) != 0 || !S_ISDIR(info.st_mode))) {
        ESP_LOGW("workspace", "Could not create internal workspace");
        return;
    }
    flash_ready = true;
    ESP_LOGI("workspace", "Internal workspace mounted at %s", flash_workspace.root);
}

void p4_workspace_mount(void)
{
    if (!workspace_mutex) workspace_mutex = xSemaphoreCreateMutexStatic(&mutex_storage);
    if (!workspace_mutex) return;
    mount_card();
    mount_flash();
    probe_file_info_t root;
    active_workspace = card && !probe_workspace_stat(&workspace, "", &root) && root.directory ?
        &workspace : flash_ready ? &flash_workspace : NULL;
}

const probe_workspace_t *p4_workspace(void)
{
    return active_workspace;
}

bool p4_workspace_config_line(FILE *file, char *text, size_t capacity)
{
    const bool first = ftell(file) == 0;
    if (!fgets(text, capacity, file)) {
        return false;
    }
    size_t length = strlen(text);
    if (!length || (text[length - 1] != '\n' && !feof(file))) {
        return false;
    }
    while (length && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[--length] = 0;
    }
    const char bom[] = "\xef\xbb\xbf";
    if (first && length >= sizeof(bom) - 1 && !memcmp(text, bom, sizeof(bom) - 1)) {
        length -= sizeof(bom) - 1;
        memmove(text, text + sizeof(bom) - 1, length + 1);
    }
    return length != 0;
}
