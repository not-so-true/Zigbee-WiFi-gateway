#ifndef ZIGBEE_H
#define ZIGBEE_H

#include "esp_zigbee.h"
#include "ezbee/zha.h"

#define ZIGBEE_PARTITION            "zb_storage"
#define ZIGBEE_PRIMARY_CHANNELS     ((1UL << 15) | (1UL << 20))
#define ZIGBEE_SECONDARY_CHANNELS   ((1UL << 11) | (1UL << 17) | (1UL << 22))
#define ZIGBEE_MAX_DEVICES          (CONFIG_LWIP_IPV6_NUM_ADDRESSES-2)
#define ZIGBEE_MAX_PAYLOAD          (98)

#define ZIGBEE_APS_HEADER           (8)
#define ZIGBEE_ZCL_HEADER           (5)
#define ZIGBEE_UNICAST_DELIVERY     (0b00)
#define ZIGBEE_BROADCAST_DELIVERY   (0b10)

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

// Zigbee Cluster Library 2.4.1 - struktura ramki ZCL
typedef struct {
    struct {
        uint8_t  frame_type : 2;    // ZCL 2.4.1.1.1 - 1 jeśli Cluster specific, 0 jeśli Global
        uint8_t  manuf_spec : 1;    // ZCL 2.4.1.1.2 - 1 jeśli Manufacturer Code obecny, 0 jeśli nie
        uint8_t  direction  : 1;    // ZCL 2.4.1.1.3 - 1 jeśli kierunek z Serwera do Klienta, 0 jeśli odwrotnie
        uint8_t  dis_def_rsp : 1;  // ZCL 2.4.1.1.4 - 1 jeśli default response wyłączona, 0 jeśli włączona
        uint8_t  not_used   : 3;
    }        frame_control; // ZCL 2.4.1.1 - struktura pola Frame Control
    uint8_t manuf_code_LSB; // ZCL 2.4.1.2 - kod producenta, jeśli manuf_spec == 1
    uint8_t manuf_code_MSB; // ZCL 2.4.1.2 - kod producenta, jeśli manuf_spec == 1
    uint8_t TSN;
    uint8_t cmd_id;
    uint8_t length;        // brak w specyfikacji, pole pomocnicze
    uint8_t payload[ZIGBEE_MAX_PAYLOAD];
} zigbee_zcl_frame_t;

// Zigbee Specification 2.2.5.2.1 - struktura ramki APSDE
typedef struct {
    union {
        uint32_t ipv6[4];
        uint64_t ieee;
    } addr;
    struct {
        uint8_t frame_type    : 2;  // ZS 2.2.5.1.1.1 - wspierane tylko 0b00
        uint8_t delivery_mode : 2;  // ZS 2.2.5.1.1.2 - wspierane tylko 0b00 oraz 0b10
        uint8_t ACK_format    : 1;  // ZS 2.2.5.1.1.3 - wspierane tylko 0b00
        uint8_t security      : 1;  //                - 1 jeśli szyfrowanie na warstwie APS, 0 jeśli nie
        uint8_t ACK_request   : 1;  // ZS 2.2.5.1.1.5 - musi być 0, ACK tylko na jednym łączu
        uint8_t ext_header    : 1;  // ZS 2.2.5.1.1.6 - niewspierany, musi być ustawiony na 0 
    }        frame_control; // ZS 2.2.5.1.1 - struktura pola Frame Control
    uint8_t  dst_ep;
    uint16_t cluster_id;
    uint16_t profile_id;
    uint8_t  src_ep;
    uint8_t  aps_counter;   // ZS 2.2.5.1.7 - systemowy licznik 8-bitowy
    zigbee_zcl_frame_t payload;
} zigbee_apsde_frame_t;

extern QueueHandle_t wifi_tx_queue;

void zigbee_init(void);

void zigbee_stack_task(void* pvParameters);

bool zigbee_handler(const ezb_app_signal_t* signal);

bool zigbee_rx_callback(const ezb_apsde_data_ind_t *ind);

void zigbee_start_pairing(void);

void zigbee_print_network_info(void);

void zigbee_print_active_devices(void);

#endif // ZIGBEE_H