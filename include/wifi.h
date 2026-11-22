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
#define WIFI_RAW_PORT       3636
#define WIFI_MATTER_PORT    6363

struct zigbee_msg_t;

typedef struct __attribute__((packed)) {
    esp_ip6_addr_t ip6;
    zigbee_msg_t msg;
} wifi_raw_frame_t;

extern esp_netif_t* wifi_netif;

void wifi_init(void);

void wifi_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void ip_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void udp_set_server(void /*esp_ip_addr_t* ip*/);

void udp_rx_callback(void* arg, struct udp_pcb* pcb, struct pbuf* packet, const ip_addr_t* addr, u16_t port);

void wifi_tx_task(void *pvParameters);

void wifi_rx_task(void *pvParameters);

void wifi_print_network_info(void);

#endif // WIFI_H