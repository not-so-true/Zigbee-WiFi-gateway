#ifndef ZIGBEE_H
#define ZIGBEE_H

#include "esp_zigbee.h"
#include "ezbee/zha.h"

#define ZIGBEE_PARTITION        "zb_storage"
#define ZIGBEE_PRIMARY_CHANNELS ((1UL << 17) | (1UL << 18))
#define ZIGBEE_MAX_DEVICES      (CONFIG_LWIP_IPV6_NUM_ADDRESSES-2)

#define ZIGBEE_MAX_PAYLOAD 96 // maksymalny rozmiar payloadu ZCL w ramce 802.15.4

#define ZIGBEE_LOCK(x) do { \
    if (esp_zigbee_lock_acquire(portMAX_DELAY) == true) { \
        x; \
        esp_zigbee_lock_release(); \
    } \
} while (0)

#define ZIGBEE_LOCK_WITH_ERR(err, x) do { \
    if (esp_zigbee_lock_acquire(portMAX_DELAY) == true) { \
        (err) = (x); \
        esp_zigbee_lock_release(); \
    } else \
        (err) = EZB_ERR_BUSY; \
} while (0)

#define IEEE2STR(addr_u64) \
    (uint8_t)(((addr_u64) >> 56) & 0xFF), \
    (uint8_t)(((addr_u64) >> 48) & 0xFF), \
    (uint8_t)(((addr_u64) >> 40) & 0xFF), \
    (uint8_t)(((addr_u64) >> 32) & 0xFF), \
    (uint8_t)(((addr_u64) >> 24) & 0xFF), \
    (uint8_t)(((addr_u64) >> 16) & 0xFF), \
    (uint8_t)(((addr_u64) >> 8)  & 0xFF), \
    (uint8_t)( (addr_u64)        & 0xFF)

#define IEEESTR "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x"

typedef struct __attribute__((packed)) {
    uint8_t  src_ep;          // endpoint źródłowy
    uint8_t  dst_ep;          // endpoint docelowy
    uint16_t cluster_id;
    uint16_t profile_id;
    uint8_t  frame_type : 2;  // 0 = Global (Profile-wide), 1 = Cluster-specific
    uint8_t  manuf_spec : 1;
    uint8_t  direction : 1;   // kierunek (Client->Server lub Server->Client)
    uint8_t  def_resp : 1;    // 1 = disable the default response, 0 = enable
    uint8_t  not_used : 3;
    uint16_t manuf_code;      // kod producenta (jeśli manuf_specific == 1)
    uint8_t  tsn;             // Transaction Sequence Number
    uint8_t  cmd_id;          // ID komendy ZCL
    uint16_t length;          // długość payloadu ZCL
    uint8_t  payload[ZIGBEE_MAX_PAYLOAD];
} zigbee_msg_t;

typedef struct __attribute__((packed)) {
    uint64_t ieee_addr;
    uint16_t short_addr;
    zigbee_msg_t msg;
} zigbee_frame_t;

extern QueueHandle_t wifi_tx_queue;

void zigbee_init(void);

void zigbee_stack_task(void* pvParameters);

bool zigbee_handler(const ezb_app_signal_t* signal);

bool zigbee_rx_callback(const ezb_zcl_raw_frame_t *raw_frame);

//void zigbee_cluster_handler(ezb_zcl_core_action_callback_id_t callback_id, void *message);

void zigbee_start_pairing(void);

void zigbee_print_network_info(void);

void zigbee_print_active_devices(void);

#endif // ZIGBEE_H