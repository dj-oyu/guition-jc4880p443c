#include <stdint.h>

#include "esp_log.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"
#include "lwip/tcpip.h"
#ifdef GUITION_TAILNET_ACCEPT_OTA_TRIAL
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

static const char *const tag = "tailnet_accept";
static const char response[] = "GUITION C6 TCP probe\r\n";
static struct tcp_pcb *listener;
static struct netif *bound_netif;
static uint32_t bound_ip;

static err_t accept_one(void *context, struct tcp_pcb *client, err_t status)
{
    (void)context;
    if (status != ERR_OK) return status;
    ESP_LOGI(tag, "Accepted TCP/22 on WireGuard");
    if (tcp_write(client, response, sizeof(response) - 1, TCP_WRITE_FLAG_COPY) == ERR_OK &&
        tcp_close(client) == ERR_OK) {
        return ERR_OK;
    }
    tcp_abort(client);
    return ERR_ABRT;
}

static struct netif *wireguard_interface(uint32_t vpn_ip)
{
    struct netif *netif;
    NETIF_FOREACH(netif) {
        if (netif_is_up(netif) && netif->name[0] == 'w' && netif->name[1] == 'g' &&
            ip4_addr_get_u32(netif_ip4_addr(netif)) == vpn_ip) {
            return netif;
        }
    }
    return NULL;
}

static void update_listener(void *context)
{
    const uint32_t ip = lwip_htonl(*(const uint32_t *)context);
    struct netif *netif = ip ? wireguard_interface(ip) : NULL;
    if (listener && bound_netif == netif && bound_ip == ip) return;
    if (listener) {
        tcp_close(listener);
        listener = NULL;
        bound_netif = NULL;
        bound_ip = 0;
    }
    if (!netif) return;

    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) return;
    ip_addr_t address;
    ip_addr_copy_from_ip4(address, *netif_ip4_addr(netif));
    tcp_bind_netif(pcb, netif);
    if (tcp_bind(pcb, &address, 22) == ERR_OK) {
        listener = tcp_listen_with_backlog(pcb, 1);
    }
    if (!listener) {
        tcp_close(pcb);
        return;
    }
    bound_netif = netif;
    bound_ip = ip;
    tcp_accept(listener, accept_one);
    ESP_LOGI(tag, "Listening on WireGuard TCP/22");
}

void c6_tailnet_probe_update(uint32_t vpn_ip)
{
    // All listener state and the WireGuard netif belong to lwIP's core.
    tcpip_callback_wait(update_listener, &vpn_ip);
}

#ifdef GUITION_TAILNET_ACCEPT_OTA_TRIAL
static void restore_previous(const esp_partition_t *previous)
{
    const esp_err_t result = esp_ota_set_boot_partition(previous);
    if (result == ESP_OK) {
        ESP_LOGI(tag, "Restoring previous C6 OTA slot");
        esp_restart();
    }
    ESP_LOGE(tag, "Cannot restore previous C6 OTA slot: %s", esp_err_to_name(result));
}

static void restore_task(void *previous)
{
    vTaskDelay(pdMS_TO_TICKS(150000));
    restore_previous(previous);
    vTaskDelete(NULL);
}

void c6_tailnet_probe_schedule_restore(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *previous = esp_ota_get_next_update_partition(running);
    esp_app_desc_t description;
    if (!running || !boot || boot->address != running->address || !previous ||
        previous->address == running->address ||
        esp_ota_get_partition_description(previous, &description) != ESP_OK) {
        ESP_LOGE(tag, "Previous C6 OTA slot unavailable");
        return;
    }
    if (xTaskCreate(restore_task, "probe_restore", 4096, (void *)previous, 4, NULL) != pdPASS) {
        restore_previous(previous);
    }
}
#endif
