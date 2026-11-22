#include "config.h"
#include "tools.h"
#include "zigbee.h"
#include "wifi.h"
#include "matter.h"

#include "esp_coexist.h"

EventGroupHandle_t event_group;

TaskHandle_t    led_blink_handle;
TaskHandle_t    zigbee_stack_handle;
TaskHandle_t    wifi_tx_handle;
TaskHandle_t    wifi_rx_handle;

QueueHandle_t   program_state_queue;
TimerHandle_t   program_state_timer;

void app_main(void) {
    /* ----------- tylko dla testów! ----------- */
    ESP_ERROR_CHECK(nvs_flash_erase_partition("zb_storage"));
    esp_log_level_set(TAG_ZIGBEE, ESP_LOG_DEBUG);
    esp_log_level_set(TAG_WIFI, ESP_LOG_DEBUG);
    /* ----------------------------------------- */

    vTaskDelay(pdMS_TO_TICKS(5000));

    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_coex_wifi_i154_enable());
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());

    event_group = xEventGroupCreate();

    xTaskCreate(led_blink_task, "led_blink", 3072, NULL, 2, &led_blink_handle);

    // oczekiwanie na uruchomienie systemu sygnalizacji LED
    xEventGroupWaitBits(event_group, SYSTEM_BIT, pdTRUE, pdTRUE, portMAX_DELAY);

    zigbee_init();

    xTaskCreate(zigbee_stack_task, "zigbee_stack", 8192, NULL, 10, &zigbee_stack_handle);

    // oczekiwanie na formację sieci Zigbee, ze względu na wymagające skanowanie kanałów
    xEventGroupWaitBits(event_group, ZIGBEE_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    zigbee_print_network_info();

    wifi_init();

    // oczekiwanie na uruchomienie interfejsu i podłączenie do sieci WiFi
    xEventGroupWaitBits(event_group, WIFI_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    wifi_print_network_info();

    xTaskCreate(wifi_tx_task, "wifi_tx", 6144, NULL, 8, &wifi_tx_handle);
    xTaskCreate(wifi_rx_task, "wifi_rx", 6144, NULL, 12, &wifi_rx_handle);

    zigbee_start_pairing();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(60000));

        zigbee_print_network_info();
        wifi_print_network_info();
    }
}