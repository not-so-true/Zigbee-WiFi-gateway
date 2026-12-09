#ifndef WIFI_H
#define WIFI_H

#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_wifi.h"
#include "lwip/udp.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"

#define WIFI_SSID   "Orange_Swiatlowod_CCF0"
#define WIFI_PASS   "fakinrol"
// #define WIFI_SSID   "Konwaliowa 19D"
// #define WIFI_PASS   "MK1234ak"
// #define WIFI_SSID   "Honor Magic V6"
// #define WIFI_PASS   "1234abcd"
// #define WIFI_SSID   "ZTE T3000"
// #define WIFI_PASS   "SwietaRodzinka36"

#define WIFI_GATEWAY_PORT   (3636)
#define WIFI_MGMT_PORT      (9009)

extern esp_netif_t* wifi_netif;
extern QueueHandle_t wifi_tx_queue;
extern QueueHandle_t mgmt_tx_queue;

void wifi_init(void);

void wifi_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void ip_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);

void udp_rx_callback(void* arg, struct udp_pcb* pcb, struct pbuf* packet, const ip_addr_t* addr, u16_t port);

void mgmt_tx_task(void *pvParameters);

void mgmt_rx_task(void *pvParameters);

void wifi_tx_task(void *pvParameters);

void wifi_rx_task(void *pvParameters);

void wifi_print_network_info(void);

#endif // WIFI_H