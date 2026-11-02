#ifndef WIFI_H
#define WIFI_H

#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_wifi.h"
#include "lwip/udp.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"

// #define WIFI_SSID   "Konwaliowa 19D"
// #define WIFI_PASS   "MK1234ak"
// #define WIFI_SSID   "Honor Magic V6"
// #define WIFI_PASS   "1234abcd"
#define WIFI_SSID   "ZTE T3000"
#define WIFI_PASS   "SwietaRodzinka36"

#define WIFI_SERVER_ADDR    "fe80::8afd:c139:1a6a:41af"
#define WIFI_UDP_PORT       3636
#define WIFI_MAX_PAYLOAD    96 // równy ZIGBEE_MAX_PAYLOAD

typedef struct __attribute__((packed)) {
    uint16_t profile_id;
    uint16_t cluster_id;
    uint16_t manuf_code;      // Kod producenta (jeśli manuf_specific == 1)
    uint8_t  src_ep;          // Endpoint źródłowy
    uint8_t  dst_ep;          // Endpoint docelowy
    uint8_t  tsn;             // Transaction Sequence Number
    uint8_t  cmd_id;          // ID komendy ZCL
    uint16_t length;          // Długość payloadu ZCL
    uint8_t  payload[WIFI_MAX_PAYLOAD]; 
} wifi_udp_payload_t;

extern esp_netif_t* wifi_netif;

void wifi_init(void);

void wifi_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void ip_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void udp_set_server(void /*esp_ip_addr_t* ip*/);

void wifi_tx_task(void *pvParameters);

void wifi_rx_task(void *pvParameters);

void wifi_print_network_info(void);

#endif // WIFI_H