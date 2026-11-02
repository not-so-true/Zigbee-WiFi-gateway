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

        ESP_LOGI(TAG_ZIGBEE, "src_ieee: " IEEESTR, IEEE2STR(msg.ieee_addr));
        ESP_LOGI(TAG_ZIGBEE, "src_short: 0x%04X", msg.short_addr);
        ESP_LOGI(TAG_ZIGBEE, "cluster_id: 0x%04x", msg.cluster_id);
        ESP_LOGI(TAG_ZIGBEE, "cmd_id: 0x%04x", msg.cmd_id);
    }

    esp_wifi_deinit();
    vTaskDelete(NULL);
}