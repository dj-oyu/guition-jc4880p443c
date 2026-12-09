"""Use the non-cacheable SRAM alias for CPU access to P4 SDMMC descriptors."""


def instrument_uncached_descriptors(bench, edit):
    host = bench.parent / "idf554/components/esp_driver_sdmmc/src/sdmmc_host.c"
    include = '#include "hal/sdmmc_ll.h"'
    edit(host, include, include + '\n#include "hal/cache_ll.h"')
    ring = 'DRAM_DMA_ALIGNED_ATTR static sdmmc_desc_t s_dma_desc[SDMMC_DMA_DESC_CNT];'
    edit(host, ring, ring + """
/* The controller uses the original bus addresses. All CPU reads and writes
 * after initialization use the non-cacheable alias of the same SRAM. */
static inline volatile sdmmc_desc_t *dma_desc_cpu(size_t index)
{
    return (volatile sdmmc_desc_t *)CACHE_LL_L2MEM_NON_CACHE_ADDR(&s_dma_desc[index]);
}

static inline void dma_desc_fence(void)
{
    __asm__ volatile("fence iorw, iorw" ::: "memory");
}
""")
    setup = "    //enable bus clock for registers"
    edit(host, setup, """    esp_err_t ring_sync = esp_cache_msync(s_dma_desc, sizeof(s_dma_desc),
            ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    if (ring_sync != ESP_OK) {
        return ring_sync;
    }
    ESP_LOGI(TAG, "SDMMC descriptor ring uses uncached CPU addresses");

""" + setup)
    edit(host, "sdmmc_desc_t* desc = &s_dma_desc[(next + i) % SDMMC_DMA_DESC_CNT];",
         "volatile sdmmc_desc_t *desc = dma_desc_cpu((next + i) % SDMMC_DMA_DESC_CNT);")
    edit(host, "sdmmc_desc_t* desc = &s_dma_desc[next];",
         "volatile sdmmc_desc_t *desc = dma_desc_cpu(next);")
    for stage, direction in [(2, "C2M"), (3, "M2C")]:
        edit(host, f"""#if SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE
        esp_err_t ret = guition_sdmmc_cache_sync({stage}, desc, sizeof(sdmmc_desc_t), ESP_CACHE_MSYNC_FLAG_DIR_{direction});
        assert(ret == ESP_OK);
#endif
""", "")
    edit(host, """        if (desc->owned_by_idmac) {
            break;
        }
        ++count;""", """        if (desc->owned_by_idmac) {
            break;
        }
        dma_desc_fence();
        ++count;""")
    edit(host, "        desc->owned_by_idmac = 1;\n", "")
    edit(host, "        desc->buffer1_size = (size_to_fill + 3) & (~3);",
         """        desc->buffer1_size = (size_to_fill + 3) & (~3);
        /* Publish the address, length and flags before handing the slot to IDMAC. */
        dma_desc_fence();
        desc->owned_by_idmac = 1;""")
    edit(host, "    memset(s_dma_desc, 0, sizeof(s_dma_desc));",
         "    memset((void *)dma_desc_cpu(0), 0, sizeof(s_dma_desc));")
    edit(host, "    s_dma_desc[0].first_descriptor = 1;",
         "    dma_desc_cpu(0)->first_descriptor = 1;")
    edit(host, "    sdmmc_ll_poll_demand(s_host_ctx.hal.dev);",
         "    dma_desc_fence();\n    sdmmc_ll_poll_demand(s_host_ctx.hal.dev);")
