// Allocation/teardown only. Radio is never initialized and storage is never mounted.
#include "microlink.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <stdio.h>
esp_err_t __wrap_nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
    (void)name; (void)mode; (void)out;
    return ESP_ERR_NVS_NOT_INITIALIZED;
}
static void sample(const char *phase, unsigned round) {
    printf("RR-NATIVE1 %s %u %u %u %u\n", phase, round,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    fflush(stdout);
}
void app_main(void) {
    esp_log_level_set("*", ESP_LOG_ERROR);
    // No start/enrollment, route, listener, OTA, owner NVS or SD in this binary.
    microlink_config_t cfg={.device_name="reader-probe", .max_peers=1};
    for (unsigned i=1;i<=3;i++) {
        sample("BEFORE",i);
        microlink_t *ml=microlink_init(&cfg);
        if (!ml) { sample("INIT_FAILED",i); return; }
        sample("ALLOCATED",i);
        microlink_destroy(ml);
        sample("RELEASED",i);
    }
    puts("RR-NATIVE1 DONE");
}
