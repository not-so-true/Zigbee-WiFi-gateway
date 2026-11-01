#include "config.h"
#include "tools.h"
#include "wifi.h"
#include "zigbee.h"
#include "matter.h"

#include "esp_coexist.h"

EventGroupHandle_t event_group;
QueueHandle_t program_state_queue;
TimerHandle_t program_state_timer;

void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_erase_partition("zb_storage")); // tylko dla testów!

    vTaskDelay(pdMS_TO_TICKS(5000));

    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_coex_wifi_i154_enable());
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());

    event_group = xEventGroupCreate();

    xTaskCreate(led_blink_task, "led_blink", 3072, NULL, 2, NULL);

    xEventGroupWaitBits(event_group, SYSTEM_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    xTaskCreate(zigbee_stack_task, "zigbee_stack", 8192, NULL, 12, NULL);

    // odczekanie na formację sieci Zigbee, ze względu na wymagające skanowanie kanałów
    xEventGroupWaitBits(event_group, ZIGBEE_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    zigbee_print_network_info();

    xTaskCreate(matter_stack_task, "matter_stack", 6144, NULL, 8, NULL);

    // odczekanie na uruchomienie interfejsu i podłączenie do sieci WiFi
    xEventGroupWaitBits(event_group, WIFI_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    wifi_print_network_info();

    zigbee_start_pairing();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(40000));

        zigbee_print_network_info();
        wifi_print_network_info();
    }
}