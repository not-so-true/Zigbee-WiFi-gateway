#include "config.h"
#include "wifi.h"
#include "zigbee.h"
#include "gateway.h"
#include "tools.h"

esp_netif_t* wifi_netif;
QueueHandle_t wifi_msg_queue;

static ip_addr_t server_ip;
static struct udp_pcb* udp_pcb = NULL;



// Callback wywoływany w kontekście wątku lwIP (tiT) w momencie odebrania pakietu UDP
static void udp_rx_callback(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port) {
    // if (p == NULL) return;

    // // Weryfikacja minimalnego rozmiaru nagłówka (8 bajtów przed payloadem)
    // if (p->tot_len >= offsetof(udp_zb_packet_t, payload)) {
    //     wifi_rx_item_t item = {0};

    //     // 1. Wyciągnij docelowy adres IPv6, na który uderzył klient z sieci Wi-Fi
    //     const ip6_addr_t *dest_ip6 = ip6_current_dest_addr();
    //     memcpy(item.dst_ipv6.addr, dest_ip6->addr, sizeof(item.dst_ipv6.addr));

    //     // 2. Skopiuj dane z bufora pbuf do struktury
    //     uint16_t copy_len = (p->tot_len > sizeof(udp_zb_packet_t)) ? sizeof(udp_zb_packet_t) : p->tot_len;
    //     pbuf_copy_partial(p, &item.pkt, copy_len, 0);

    //     // 3. Przekaż do tasku wifi_rx_task
    //     xQueueSend(wifi_msg_queue, &item, 0);
    // }

    // pbuf_free(p); // Obowiązkowe zwolnienie bufora lwIP
}

// należy wywołać razem z udp_set_server()
static void udp_socket_init(void) {
    LOCK_TCPIP_CORE();
    udp_pcb = udp_new_ip_type(IPADDR_TYPE_V6);

    if (udp_pcb != NULL) {
        udp_bind(udp_pcb, IP6_ADDR_ANY, WIFI_UDP_PORT);
        udp_recv(udp_pcb, udp_rx_callback, NULL);
    }
    UNLOCK_TCPIP_CORE();
}



void wifi_init(void) {
    wifi_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wifi_cfg = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
            .failure_retry_cnt = 4
        },
    };

    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, &ip_handler, NULL, NULL);

    udp_socket_init();
    udp_set_server();

    ESP_ERROR_CHECK(esp_wifi_start());

    wifi_msg_queue = xQueueCreate(10, sizeof(wifi_udp_payload_t));

    ESP_LOGI(TAG_WIFI, "Initialized successfully");
}

void wifi_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    switch (event_id) {
    case WIFI_EVENT_STA_START: {
        program_state_post(PROCESSING);
        esp_wifi_connect();
        break;
    }
    case WIFI_EVENT_STA_CONNECTED: {
        program_state_post(DONE);
        esp_netif_create_ip6_linklocal(wifi_netif);

        wifi_event_sta_connected_t sta_connected = *((wifi_event_sta_connected_t*) event_data);
        ESP_LOGI(TAG_WIFI, "Connected successfully to \"%s\"", sta_connected.ssid);
        break;
    }
    case WIFI_EVENT_STA_DISCONNECTED: {
        program_state_post(ERROR);
        wifi_event_sta_disconnected_t sta_disconnected = *((wifi_event_sta_disconnected_t*) event_data);
        ESP_LOGI(TAG_WIFI, "Connection with \"%s\" lost (reason: %d), retrying...", sta_disconnected.ssid, sta_disconnected.reason);

        if (wifi_tx_handle != NULL && wifi_rx_handle != NULL) {
            vTaskSuspend(wifi_tx_handle);
            vTaskSuspend(wifi_rx_handle);
        }
        
        esp_wifi_connect();
        break;
    }
    default:
        ESP_LOGW(TAG_WIFI, "Unknown event: %d", event_id);
        break;
    }
}

void ip_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    switch (event_id) {
    case IP_EVENT_STA_GOT_IP: {
        xEventGroupSetBits(event_group, WIFI_BIT);

        if (wifi_tx_handle != NULL && wifi_rx_handle != NULL) {
            vTaskResume(wifi_rx_handle);
            vTaskResume(wifi_tx_handle);
        }
        
        break;
    }
    case IP_EVENT_GOT_IP6: {
        ip_event_got_ip6_t* got_ip6_event = (ip_event_got_ip6_t*) event_data;
        esp_ip6_addr_t ip6 = got_ip6_event->ip6_info.ip;

        if (esp_netif_ip6_get_addr_type(&ip6) == ESP_IP6_ADDR_IS_UNIQUE_LOCAL) {
            // wszystkie adresy to łapie
        }

        break;
    }
    
    case IP_EVENT_TX_RX: {
        ESP_LOGI(TAG_WIFI, "IP packet received/transmitted");
        break;
    }
    default:
        ESP_LOGW(TAG_WIFI, "Unknown event: %d", event_id);
        break;
    }
}

void udp_set_server(void /*esp_ip_addr_t* ip*/) {
    // funkcyjne ustawianie adresu IPv4/IPv6
    // if (ip->type == ESP_IPADDR_TYPE_V6) {
    //     esp_ip6_addr_t* ip6 = &ip->u_addr.ip6;
    //     server_ip = IPADDR6_INIT(ip6->addr[0], ip6->addr[1], ip6->addr[2], ip6->addr[3]);
    // }
    // else if (ip->type == ESP_IPADDR_TYPE_V4) {
    //     esp_ip4_addr_t* ip4 = &ip->u_addr.ip4;
    //     server_ip = IPADDR4_INIT(ip4->addr);
    // }

    // parsowanie tesktu na adres IPv6
    ipaddr_aton(WIFI_SERVER_ADDR, &server_ip);
}

void wifi_tx_task(void *pvParameters) {
    err_t err;
    zigbee_msg_t msg = {0};

    struct netif* lwip_netif;

    do {
        lwip_netif = (struct netif*) esp_netif_get_netif_impl(wifi_netif);
    } while (lwip_netif == NULL);

    while (1) {
        if (xQueueReceive(zigbee_msg_queue, &msg, portMAX_DELAY) == pdTRUE) {
            
            esp_ip6_addr_t temp_ip6;
            gateway_ipv6_from_ieee(&temp_ip6, &msg.ieee_addr);

            ip_addr_t src_ip6 = IPADDR6_INIT(temp_ip6.addr[0], temp_ip6.addr[1], temp_ip6.addr[2], temp_ip6.addr[3]);

            uint16_t udp_payload_size = offsetof(wifi_udp_payload_t, payload) + msg.length;
            struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, udp_payload_size, PBUF_RAM);

            if (packet != NULL) {
                wifi_udp_payload_t* udp_payload = (wifi_udp_payload_t*) packet->payload;
                udp_payload->profile_id = msg.profile_id;
                udp_payload->cluster_id = msg.cluster_id;

                if (msg.manuf_spec == 1) 
                    udp_payload->manuf_code = msg.manuf_code;
                else 
                    udp_payload->manuf_code = 0;
                
                udp_payload->src_ep     = msg.src_ep;
                udp_payload->dst_ep     = msg.dst_ep;
                udp_payload->tsn        = msg.tsn;
                udp_payload->cmd_id     = msg.cmd_id;
                udp_payload->length     = msg.length;

                if (msg.length > 0) memcpy(udp_payload->payload, msg.payload, msg.length);
                
                LOCK_TCPIP_CORE();
                err = udp_sendto_if_src(udp_pcb, packet, &server_ip, WIFI_UDP_PORT, lwip_netif, &src_ip6);
                UNLOCK_TCPIP_CORE();

                pbuf_free(packet);

                program_state_post(DONE);
                ESP_LOGI(TAG_WIFI, "UDP TX from:  " IPV6STR , IPV62STR(temp_ip6));
                ESP_LOGI(TAG_WIFI, "UDP contents: cluster 0x%04X --> command 0x%02X", msg.cluster_id, msg.cmd_id);
            }
        }
    }

    vTaskDelete(NULL);
}

void wifi_rx_task(void *pvParameters) {
    // wifi_rx_item_t item;

    // while (1) {
    //     if (xQueueReceive(wifi_msg_queue, &item, portMAX_DELAY) == pdTRUE) {
    //         // 1. Wyciągnij adres IEEE z docelowego adresu IPv6 pakietu
    //         uint64_t target_ieee = 0;
    //         gateway_ieee_from_ipv6(&target_ieee, &item.dst_ipv6);

    //         // 2. Wyszukaj urządzenie w tablicy mieszającej w O(1)
    //         const zigbee_device_t *dev = gateway_find_device_by_ieee(target_ieee);
    //         if (dev == NULL || !dev->is_active) {
    //             ESP_LOGW(TAG_WIFI, "RX UDP for unknown/inactive IEEE: " IEEESTR, IEEE2STR(target_ieee));
    //             continue;
    //         }

    //         ESP_LOGI(TAG_WIFI, "RX UDP to " IPV6STR " -> Zigbee Short: 0x%04X | cluster: 0x%04X | cmd: 0x%02X",
    //                  IPV62STR(item.dst_ipv6), dev->short_addr, item.pkt.cluster_id, item.pkt.cmd_id);

    //         // 3. Wyślij komendę do sieci Zigbee (z blokadą stosu)
    //         esp_zigbee_lock_acquire(portMAX_DELAY);
    //         // Tutaj wywołanie funkcji wysyłającej ramkę ZCL na dev->short_addr
    //         esp_zigbee_lock_release();
    //     }
    // }
}

void wifi_print_network_info(void) {
    wifi_ap_record_t ap_info;
    esp_netif_ip_info_t ipv4 = {0};
    esp_ip6_addr_t ipv6[CONFIG_LWIP_IPV6_NUM_ADDRESSES] = {0};
    uint8_t mac[6] = {0};

    esp_wifi_get_mac(WIFI_IF_STA, mac);
    esp_netif_get_ip_info(wifi_netif, &ipv4);
    int ipv6_count = esp_netif_get_all_ip6(wifi_netif, ipv6);

    ESP_LOGI(TAG_WIFI, "========= NETWORK INFO ========");
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        ESP_LOGI(TAG_WIFI, "Channel:     %d", ap_info.primary);
        ESP_LOGI(TAG_WIFI, "SSID:        %s", ap_info.ssid);
        ESP_LOGI(TAG_WIFI, "RSSI:        %d dBm", ap_info.rssi);
        ESP_LOGI(TAG_WIFI, "IPv4 addr:   " IPSTR, IP2STR(&ipv4.ip));
        ESP_LOGI(TAG_WIFI, "Netmask:     " IPSTR, IP2STR(&ipv4.netmask));
        ESP_LOGI(TAG_WIFI, "Gateway:     " IPSTR, IP2STR(&ipv4.gw));
        for (int i = 1; i < ipv6_count+1; i++)
            ESP_LOGI(TAG_WIFI, "IPv6 addr %d: " IPV6STR, i, IPV62STR(ipv6[i-1]));
    } else
        ESP_LOGW(TAG_WIFI, "Status:      Not connected");

    ESP_LOGI(TAG_WIFI, "MAC:         %02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ESP_LOGI(TAG_WIFI, "===============================");
}
