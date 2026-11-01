#ifndef ZIGBEE_H
#define ZIGBEE_H

#include "esp_zigbee.h"
#include "ezbee/zha.h"

#define ZIGBEE_PARTITION        "zb_storage"
#define ZIGBEE_PRIMARY_CHANNELS ((1UL << 17) | (1UL << 18))
#define ZIGBEE_MAX_DEVICES      (CONFIG_LWIP_IPV6_NUM_ADDRESSES-2)

#define ZIGBEE_MAX_PAYLOAD 96 // maksymalny rozmiar payloadu ZCL w ramce 802.15.4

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

// clusters not to bind: Basic, Identify, OTA, Touchlink
#define CLUSTERS_NOT_TO_BIND(x) \
    x == 0x0000 || x == 0x0003 || \
    x == 0x0019 || x == 0x1000

typedef struct {
    uint64_t ieee_addr;       // Rozwiązany 64-bitowy MAC nadawcy
    uint16_t short_addr;      // 16-bitowy adres nadawcy
    uint16_t profile_id;      // np. 0x0104 (HA)
    uint16_t cluster_id;      // ID klastra (np. 0x0006, 0x0402)
    uint16_t manuf_code;      // Kod producenta (jeśli manuf_specific == 1)
    uint8_t  src_ep;          // Endpoint źródłowy
    uint8_t  dst_ep;          // Endpoint docelowy (1)
    uint8_t  frame_type : 2;  // 0 = Global (Profile-wide), 1 = Cluster-specific
    uint8_t  manuf_spec : 1;
    uint8_t  direction : 1;   // Kierunek (Client->Server lub Server->Client)
    uint8_t  not_used : 4;
    uint8_t  tsn;             // Transaction Sequence Number (do zmapowania na Exchange ID)
    uint8_t  cmd_id;          // ID komendy ZCL (np. 0x0A = Report, 0x01 = ReadRsp)
    uint16_t length;          // Długość surowego ładunku ZCL
    uint8_t  payload[ZIGBEE_MAX_PAYLOAD]; // Surowe bajty ZCL Payload
} zigbee_msg_t;

extern QueueHandle_t zigbee_msg_queue;

void zigbee_init(void);

void zigbee_stack_task(void* pvParameters);

bool zigbee_handler(const ezb_app_signal_t* signal);

bool zigbee_frame_handler(const ezb_zcl_raw_frame_t *raw_frame);

void zigbee_cluster_handler(ezb_zcl_core_action_callback_id_t callback_id, void *message);

void zigbee_start_pairing(void);

void zigbee_print_network_info(void);

void zigbee_print_active_devices(void);

#endif // ZIGBEE_H