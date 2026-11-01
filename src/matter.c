#include "config.h"
#include "tools.h"
#include "matter.h"
#include "wifi.h"
#include "zigbee.h"

void matter_stack_task(void* pvParameters) {
    wifi_init();

    program_state_post(PROCESSING);
    ESP_ERROR_CHECK(esp_wifi_start());

    zigbee_msg_t msg;

    while (1) {
        xQueueReceive(zigbee_msg_queue, &msg, portMAX_DELAY);

        ESP_LOGI(TAG_ZIGBEE, "src_ieee: 0x%016llx", msg.ieee_addr);
        ESP_LOGI(TAG_ZIGBEE, "src_short: 0x%04x", msg.short_addr);
        ESP_LOGI(TAG_ZIGBEE, "cluster_id: 0x%04x", msg.cluster_id);
        ESP_LOGI(TAG_ZIGBEE, "cmd_id: 0x%04x", msg.cmd_id);
        for (uint8_t i = 0; i < msg.length; i += 2)
            ESP_LOGI(TAG_ZIGBEE, "%02x %02x", msg.payload[i], msg.payload[i+1]);
    }

    esp_wifi_deinit();
    vTaskDelete(NULL);
}