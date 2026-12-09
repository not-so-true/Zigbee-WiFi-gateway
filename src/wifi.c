#include "config.h"
#include "gateway.h"
#include "zigbee.h"
#include "wifi.h"
#include "mgmt.h"
#include "tools.h"

esp_netif_t*  wifi_netif;
QueueHandle_t wifi_tx_queue;
QueueHandle_t wifi_rx_queue;
QueueHandle_t mgmt_tx_queue;
QueueHandle_t mgmt_rx_queue;

static ip_addr_t SERVER_IP = { .type = IPADDR_TYPE_V6 };
static struct udp_pcb* udp_gateway_socket = NULL;
static struct udp_pcb* udp_mgmt_socket = NULL;
static uint8_t mgmt_counter = 0;



/* inicjalizacja socketów, należy wywołać razem z udp_set_server()! */
static esp_err_t udp_socket_init(void) {
    esp_err_t err = ESP_FAIL;

    LOCK_TCPIP_CORE();
    udp_gateway_socket = udp_new_ip_type(IPADDR_TYPE_V6);
    udp_mgmt_socket    = udp_new_ip_type(IPADDR_TYPE_V6);

    if (udp_gateway_socket != NULL && udp_mgmt_socket != NULL) {
        udp_bind(udp_gateway_socket, IP6_ADDR_ANY, WIFI_GATEWAY_PORT);
        udp_recv(udp_gateway_socket, udp_rx_callback, NULL);

        udp_bind(udp_mgmt_socket, IP6_ADDR_ANY, WIFI_MGMT_PORT);
        udp_recv(udp_mgmt_socket, udp_rx_callback, NULL);
        
        err = ESP_OK;
    }
    UNLOCK_TCPIP_CORE();

    return err;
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

    ESP_ERROR_CHECK(esp_wifi_start());

    mgmt_tx_queue = xQueueCreate(4, sizeof(mgmt_frame_t));
    mgmt_rx_queue = xQueueCreate(4, sizeof(mgmt_frame_t));
    wifi_rx_queue = xQueueCreate(12, sizeof(zigbee_apsde_frame_t));

    ESP_LOGI(TAG_WIFI, "Initialized successfully");
}

void wifi_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    switch (event_id) {
    case WIFI_EVENT_STA_START: {
        program_state_post(PROCESSING);
        udp_socket_init();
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
        wifi_event_sta_disconnected_t sta_disconnected = *((wifi_event_sta_disconnected_t*) event_data);
        ESP_LOGI(TAG_WIFI, "Connection with \"%s\" lost (reason: %d)", sta_disconnected.ssid, sta_disconnected.reason);
        program_state_post(ERROR);

        xEventGroupClearBits(event_group, WIFI_BIT);
        break;
    }
    default:
        ESP_LOGW(TAG_WIFI, "Unhandled event received: %d", event_id);
        break;
    }
}

void ip_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    switch (event_id) {
    case IP_EVENT_STA_GOT_IP: {
        xEventGroupSetBits(event_group, WIFI_BIT);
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
        // L2 traffic, turned off in menuconfig
        break;
    }
    default:
        ESP_LOGW(TAG_WIFI, "Unknown event: %d", event_id);
        break;
    }
}



/* callback wywoływany w wątku lwIP przy odbiorze pakietu UDP */
void udp_rx_callback(void* arg, struct udp_pcb* pcb, struct pbuf* packet, const ip_addr_t* addr, u16_t port) {
    if (packet == NULL) return;

    switch(pcb->local_port) {
        case WIFI_MGMT_PORT: {
            uint16_t total_length = packet->tot_len;

            // odrzucenie za krótkich pakietów
            if (total_length < MGMT_FRAME_HEADER) {
                ESP_LOGE(TAG_MGMT, "Error at RX, packet too short");
                pbuf_free(packet);
                return;
            }

            // odrzucenie za długich pakietów
            if (total_length > MGMT_FRAME_HEADER + MGMT_MAX_LENGTH) {
                ESP_LOGE(TAG_MGMT, "Error at RX from, packet too long");
                pbuf_free(packet);
                return;
            }

            mgmt_frame_t frame = {0};

            // // pobranie adresu docelowego ramki UDP
            // esp_ip6_addr_t ip6 = {0};
            // memcpy(&ip6.addr, ip_2_ip6(ip_current_dest_addr()), sizeof(ip6.addr));

            // ezb_extaddr_t dst_addr = {0};
            // gateway_ieee_from_ipv6(&dst_addr.u64, &ip6);
            
            // ezb_extaddr_t coord_addr = {0};
            // ezb_get_extended_address(&coord_addr);

            // // weryfikacja adresacji ramki MGMT
            // if (memcmp(&dst_addr, &coord_addr, sizeof(ezb_extaddr_t)) != 0) {
            //     pbuf_free(packet);
            //     return;
            // }

            pbuf_copy_partial(packet, &frame, total_length, 0);

            if (xQueueSend(mgmt_rx_queue, &frame, pdMS_TO_TICKS(100)) == errQUEUE_FULL)
                ESP_LOGW(TAG_MGMT, "Error at RX, frame processing timeout");
            else
                program_state_post(PROCESSING);
        } break;
        case WIFI_GATEWAY_PORT: {
            uint16_t total_length = packet->tot_len;

            zigbee_apsde_frame_t frame = {0};

            // wpisanie adresu urządzenia końcowego
            const ip_addr_t* dest_ip = ip_current_dest_addr();
            memcpy(&frame.addr.ipv6, ip_2_ip6(dest_ip), sizeof(frame.addr.ipv6));
            
            // odrzucenie za krótkich pakietów
            if (total_length < ZIGBEE_APS_HEADER + ZIGBEE_ZCL_HEADER - 2) {
                ESP_LOGE(TAG_WIFI, "Error at RX from "IPV6STR", packet too short", IPV62STR(dest_ip->u_addr.ip6));
                pbuf_free(packet);
                return;
            }

            // odrzucenie za długich pakietów
            if (total_length > ZIGBEE_APS_HEADER + ZIGBEE_ZCL_HEADER + ZIGBEE_MAX_PAYLOAD) {
                ESP_LOGE(TAG_WIFI, "Error at RX from "IPV6STR", packet too long", IPV62STR(dest_ip->u_addr.ip6));
                pbuf_free(packet);
                return;
            }

            uint8_t manuf_spec = *((uint8_t*) packet->payload + ZIGBEE_APS_HEADER) >> 2 & 0b0000'0001;

            uint16_t ZCL_HEADER = ZIGBEE_ZCL_HEADER;
            if (manuf_spec == 0)
                ZCL_HEADER -= 2; // brak pola manuf_code

            uint8_t position = 0;

            // APS header
            pbuf_copy_partial(packet, &frame.frame_control, ZIGBEE_APS_HEADER, position);
            position += ZIGBEE_APS_HEADER;

            // ZCL header
            if (manuf_spec == 0) {
                pbuf_copy_partial(packet, &frame.payload.frame_control, 1, position);
                pbuf_copy_partial(packet, &frame.payload.TSN, 2, position + 1);
            } else {
                pbuf_copy_partial(packet, &frame.payload.frame_control, ZCL_HEADER, position);
            }
            position += ZCL_HEADER;

            frame.payload.length = total_length - ZIGBEE_APS_HEADER - ZCL_HEADER;

            // ZCL payload
            if (frame.payload.length > 0)
                pbuf_copy_partial(packet, &frame.payload.payload, frame.payload.length, position);
            
            if (xQueueSend(wifi_rx_queue, &frame, pdMS_TO_TICKS(10000)) == errQUEUE_FULL)
                ESP_LOGE(TAG_WIFI, "Error at RX, frame processing timeout");
            else
                program_state_post(PROCESSING);
        } break;
        default: {
            ESP_LOGW(TAG_WIFI, "Unhandled UDP packet from "IPV6STR" on port %d", IPV62STR(addr->u_addr.ip6), pcb->local_port);
        }
    }

    pbuf_free(packet);
}

void mgmt_tx_task(void *pvParameters) {
    struct netif* lwip_netif = (struct netif*) esp_netif_get_netif_impl(wifi_netif);

    err_t err = ERR_OK;
    mgmt_frame_t frame = {0};

    while (1) {
        xEventGroupWaitBits(event_group, WIFI_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        if (xQueueReceive(mgmt_tx_queue, &frame, portMAX_DELAY) == pdTRUE) {
            uint16_t total_length = MGMT_FRAME_HEADER + frame.length;
            
            struct pbuf* packet = pbuf_alloc(PBUF_TRANSPORT, total_length, PBUF_RAM);

            if (frame.cmd != MGMT_CMD_ACK) {
                frame.TSN = mgmt_counter;
                mgmt_counter++;
            }
                
            memcpy(packet->payload, &frame, total_length);

            LOCK_TCPIP_CORE();
            // trzykrotna próba wysłania pakietu
            for (int8_t i = 3; i > 0; i--) {
                err = udp_sendto_if(udp_mgmt_socket, packet, &SERVER_IP, WIFI_MGMT_PORT, lwip_netif);
                if (err == ERR_OK) {
                    ESP_LOGD(TAG_MGMT, "TX with TSN %d", frame.TSN);
                    program_state_post(DONE);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            UNLOCK_TCPIP_CORE();
            
            if (err != ERR_OK) {
                ESP_LOGW(TAG_MGMT, "Error at TX, (code: %d)", err);
                program_state_post(ERROR);
            }

            pbuf_free(packet);
            memset(&frame, 0, sizeof(mgmt_frame_t));

            err = ERR_OK; // czyszczenie błędu
        }
    }

    vTaskDelete(NULL);
}

void mgmt_rx_task(void *pvParameters) {
    mgmt_frame_t frame = {0};

    while (1) {
        xEventGroupWaitBits(event_group, WIFI_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        if (xQueueReceive(mgmt_rx_queue, &frame, portMAX_DELAY) == pdTRUE) {
            if (frame.cmd != MGMT_CMD_ACK) {
                mgmt_frame_t rsp = {
                    .cmd = MGMT_CMD_ACK,
                    .TSN = frame.TSN
                };

                xQueueSend(mgmt_tx_queue, &rsp, 0);
            }

            ESP_LOGD(TAG_MGMT, "RX with TSN %d", frame.TSN);

            switch (frame.cmd) {
                case MGMT_CMD_ACK: {
                    if (frame.length > 0)
                        ESP_LOGD(TAG_MGMT, "ACK for TSN %d, status: 0x%02X", frame.TSN, frame.data[0]);
                    else
                        ESP_LOGD(TAG_MGMT, "ACK for TSN %d", frame.TSN);
                } break;
                case MGMT_CMD_SET_WIFI: {
                    wifi_config_t new_wifi_cfg = {
                        .sta = {
                            .failure_retry_cnt = 4
                        },
                    };

                    strncpy((char*) new_wifi_cfg.sta.ssid,     (const char*) frame.data,        sizeof(new_wifi_cfg.sta.ssid));
                    strncpy((char*) new_wifi_cfg.sta.password, (const char*) (frame.data + 32), sizeof(new_wifi_cfg.sta.password));

                    esp_wifi_disconnect();
                    esp_wifi_set_config(WIFI_IF_STA, &new_wifi_cfg);
                    esp_wifi_connect();
                } break;
                case MGMT_CMD_SET_SERVER: {
                    if (frame.length != 16) break;

                    esp_ip6_addr_t ip6 = {0};
                    memcpy(&ip6.addr, &frame.data, 4 * sizeof(uint32_t));

                    SERVER_IP.u_addr.ip6.addr[0] = ip6.addr[0];
                    SERVER_IP.u_addr.ip6.addr[1] = ip6.addr[1];
                    SERVER_IP.u_addr.ip6.addr[2] = ip6.addr[2];
                    SERVER_IP.u_addr.ip6.addr[3] = ip6.addr[3];

                    ESP_LOGI(TAG_MGMT, "Server IPv6 changed to: "IPV6STR, IPV62STR(ip6));
                } break;
                case MGMT_CMD_START_PAIRING: {
                    if (frame.length != 1) break;
                    zigbee_start_pairing(frame.data[0]);
                } break;
                default:
                    break;
            }

            memset(&frame, 0, sizeof(mgmt_frame_t));
        }
    }

    vTaskDelete(NULL);
}

void wifi_tx_task(void *pvParameters) {
    struct netif* lwip_netif = (struct netif*) esp_netif_get_netif_impl(wifi_netif);
    
    err_t err = ERR_OK;
    zigbee_apsde_frame_t frame = {0};

    while (1) {
        // blokada zadania jeśli WiFi nie działa
        xEventGroupWaitBits(event_group, WIFI_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        if (xQueueReceive(wifi_tx_queue, &frame, portMAX_DELAY) == pdTRUE) {
            esp_ip6_addr_t ip6 = {0};
            gateway_ipv6_from_ieee(&ip6, &frame.addr.ieee);
            ip_addr_t src_ip = IPADDR6_INIT(ip6.addr[0], ip6.addr[1], ip6.addr[2], ip6.addr[3]);

            uint16_t ZCL_HEADER = ZIGBEE_ZCL_HEADER;
            if (frame.payload.frame_control.manuf_spec == 0)
                ZCL_HEADER -= 2; // brak pola manuf_code
            
            uint16_t total_length = ZIGBEE_APS_HEADER + ZCL_HEADER + frame.payload.length;
            
            struct pbuf* packet = pbuf_alloc(PBUF_TRANSPORT, total_length, PBUF_RAM);

            uint8_t position = 0;

            // APS header
            memcpy(packet->payload + position, &frame.frame_control, ZIGBEE_APS_HEADER);
            position += ZIGBEE_APS_HEADER;

            // ZCL header
            if (frame.payload.frame_control.manuf_spec == 0) {
                memcpy(packet->payload + position, &frame.payload.frame_control, 1);
                memcpy(packet->payload + position + 1, &frame.payload.TSN, 2);
            } else 
                memcpy(packet->payload + position, &frame.payload.frame_control, ZCL_HEADER);

            position += ZCL_HEADER;

            // ZCL payload
            if (frame.payload.length > 0)
                memcpy(packet->payload + position, &frame.payload.payload, frame.payload.length);
            
            LOCK_TCPIP_CORE();
            // trzykrotna próba wysłania pakietu
            for (int8_t i = 3; i > 0; i--) {
                err = udp_sendto_if_src(udp_gateway_socket, packet, &SERVER_IP, WIFI_GATEWAY_PORT, lwip_netif, &src_ip);

                if (err == ERR_OK) {
                    ESP_LOGD(TAG_WIFI, "TX from " IPV6STR, IPV62STR(ip6));
                    program_state_post(DONE);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            UNLOCK_TCPIP_CORE();
            
            if (err != ERR_OK) {
                ESP_LOGW(TAG_WIFI, "Error at TX from "IPV6STR", (code: %d)", IPV62STR(ip6), err);
                program_state_post(ERROR);
            }

            pbuf_free(packet);
            memset(&frame, 0, sizeof(zigbee_apsde_frame_t));

            err = ERR_OK; // czyszczenie błędu
        }
    }

    vTaskDelete(NULL);
}

void wifi_rx_task(void *pvParameters) {
    ezb_err_t err = EZB_ERR_FAIL;

    zigbee_apsde_frame_t frame = {0};

    while (1) {
        // blokada zadania jeśli WiFi nie działa
        xEventGroupWaitBits(event_group, WIFI_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        if (xQueueReceive(wifi_rx_queue, &frame, portMAX_DELAY) == pdTRUE) {
            uint64_t ieee_addr = 0;
            gateway_ieee_from_ipv6(&ieee_addr, (esp_ip6_addr_t*) &frame.addr);

            const zigbee_device_t* dst_device = gateway_find_device_by_ieee(ieee_addr);
            if (dst_device == NULL || !dst_device->is_active) {
                ESP_LOGE(TAG_ZIGBEE, "Error at TX to "IEEESTR", device not active", IEEE2STR(ieee_addr));
                program_state_post(ERROR);

                continue;
            }

            uint16_t ZCL_HEADER = ZIGBEE_ZCL_HEADER;
            if (frame.payload.frame_control.manuf_spec == 0)
                ZCL_HEADER -= 2; // brak pola manuf_code

            ezb_apsde_data_req_t req = {
                .dst_address  = {
                    .addr_mode = EZB_ADDR_MODE_SHORT,
                    .u.short_addr = dst_device->short_addr,
                },
                .src_endpoint = frame.src_ep,
                .dst_endpoint = frame.dst_ep,
                .cluster_id   = frame.cluster_id,
                .profile_id   = frame.profile_id,
                .radius       = 0,
                .tx_options   = 0, // ACK obsługiwane już na łaczu WiFi
                .asdu_length  = ZCL_HEADER + frame.payload.length,
            };

            uint8_t buf[sizeof(zigbee_zcl_frame_t)] = {0};

            // ZCL header
            if (frame.payload.frame_control.manuf_spec == 0) {
                memcpy(buf, &frame.payload.frame_control, 1);
                memcpy(buf + 1, &frame.payload.TSN, 2);
            } else 
                memcpy(buf, &frame.payload.frame_control, ZCL_HEADER);

            // ZCL payload
            if (frame.payload.length > 0)
                memcpy(buf + ZCL_HEADER, &frame.payload.payload, frame.payload.length);

            req.asdu = buf;

            // trzykrotna próba wysłania pakietu
            for (int8_t i = 3; i > 0; i--) {
                ZIGBEE_LOCK_WITH_ERR(err, ezb_apsde_data_request(&req));

                if (err == EZB_ERR_NONE) {
                    ESP_LOGD(TAG_ZIGBEE, "TX to "IEEESTR, IEEE2STR(ieee_addr));
                    program_state_post(DONE);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }

            if (err != EZB_ERR_NONE) {
                ESP_LOGW(TAG_ZIGBEE, "Error at TX to "IEEESTR", (code: %04x)", IEEE2STR(ieee_addr), err);
                program_state_post(ERROR);
            }

            memset(&frame, 0, sizeof(zigbee_apsde_frame_t));
            err = EZB_ERR_FAIL; // czyszczenie błędu
        }
    }

    vTaskDelete(NULL);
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
