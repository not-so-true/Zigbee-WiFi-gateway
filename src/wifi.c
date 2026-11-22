#include "config.h"
#include "gateway.h"
#include "zigbee.h"
#include "wifi.h"
#include "tools.h"

esp_netif_t* wifi_netif;
QueueHandle_t zigbee_tx_raw_queue;

static ip_addr_t server_ip;
static struct udp_pcb* udp_raw_socket = NULL;
static struct udp_pcb* udp_matter_socket = NULL;



/* 
inicjalizacja socketów UDP, należy wywołać razem z udp_set_server()!
*/
static esp_err_t udp_socket_init(void) {
    esp_err_t err = ESP_FAIL;

    LOCK_TCPIP_CORE();
    udp_raw_socket      = udp_new_ip_type(IPADDR_TYPE_V6);
    udp_matter_socket   = udp_new_ip_type(IPADDR_TYPE_V6);

    if (udp_raw_socket != NULL && udp_matter_socket != NULL) {
        udp_bind(udp_raw_socket, IP6_ADDR_ANY, WIFI_RAW_PORT);
        udp_recv(udp_raw_socket, udp_rx_callback, NULL);

        udp_bind(udp_matter_socket, IP6_ADDR_ANY, WIFI_MATTER_PORT);
        udp_recv(udp_matter_socket, udp_rx_callback, NULL);
        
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

    ESP_ERROR_CHECK(udp_socket_init());
    
    udp_set_server();

    ESP_ERROR_CHECK(esp_wifi_start());

    zigbee_tx_raw_queue = xQueueCreate(10, sizeof(wifi_raw_frame_t));
    //zigbee_tx_matter_queue = xQueueCreate(10, sizeof(wifi_matter_frame_t));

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
        wifi_event_sta_disconnected_t sta_disconnected = *((wifi_event_sta_disconnected_t*) event_data);
        ESP_LOGI(TAG_WIFI, "Connection with \"%s\" lost (reason: %d), retrying...", sta_disconnected.ssid, sta_disconnected.reason);
        program_state_post(ERROR);

        if (wifi_tx_handle != NULL && wifi_rx_handle != NULL) {
            vTaskSuspend(wifi_tx_handle);
            vTaskSuspend(wifi_rx_handle);
        }
        
        esp_wifi_connect();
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
        // L2 traffic, turned off in menuconfig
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

/* callback wywoływany w wątku lwIP przy odbiorze pakietu UDP */
void udp_rx_callback(void* arg, struct udp_pcb* pcb, struct pbuf* packet, const ip_addr_t* addr, u16_t port) {
    if (packet == NULL) return;

    switch(pcb->local_port) {
        case WIFI_MATTER_PORT: {

            break;
        }
        case WIFI_RAW_PORT: {
            uint16_t total_length = packet->tot_len;

            // ograniczenie pakietów dłuższych niż ustalone wifi_raw_msg_t
            if (total_length > sizeof(zigbee_msg_t)) total_length = sizeof(zigbee_msg_t);

            wifi_raw_frame_t frame = {0};

            // kopia payloadu UDP do struktury wifi_raw_msg_t
            pbuf_copy_partial(packet, &frame.msg, total_length, 0);

            // wpisanie adresu urządzenia końcowego
            const ip_addr_t* dest_ip = ip_current_dest_addr();
            memcpy(&frame.ip6, ip_2_ip6(dest_ip), sizeof(esp_ip6_addr_t));

            // ograniczenie payloadu ZIGBEE dłuższego niż ustalone WIFI_MAX_PAYLOAD
            if (frame.msg.length > ZIGBEE_MAX_PAYLOAD) frame.msg.length = ZIGBEE_MAX_PAYLOAD;

            if (xQueueSend(zigbee_tx_raw_queue, &frame, 0) == errQUEUE_FULL) {
                // reakcja na zigbee_msg
            } else 
                program_state_post(PROCESSING);

            break;
        }
        default: {
            ESP_LOGW(TAG_WIFI, "Unhandled UDP packet from "IPV6STR" on port %d", IPV62STR(addr->u_addr.ip6), pcb->local_port);
        }
    }

    pbuf_free(packet);
}

void wifi_tx_task(void *pvParameters) {
    struct netif* lwip_netif = (struct netif*) esp_netif_get_netif_impl(wifi_netif);
    err_t err = ERR_OK;
    zigbee_frame_t frame = {0};

    while (1) {
        err = ERR_OK;
        memset(&frame, 0, sizeof(zigbee_frame_t));

        if (xQueueReceive(wifi_tx_queue, &frame, portMAX_DELAY) == pdTRUE) {
            esp_ip6_addr_t ip6 = {0};
            gateway_ipv6_from_ieee(&ip6, &frame.ieee_addr);

            ip_addr_t src_ip = IPADDR6_INIT(ip6.addr[0], ip6.addr[1], ip6.addr[2], ip6.addr[3]);

            uint16_t total_length = offsetof(zigbee_msg_t, payload) + frame.msg.length;
            struct pbuf* packet = pbuf_alloc(PBUF_TRANSPORT, total_length, PBUF_RAM);
            memcpy(packet->payload, &frame.msg, total_length);
            
            LOCK_TCPIP_CORE();
            err = udp_sendto_if_src(udp_raw_socket, packet, &server_ip, WIFI_RAW_PORT, lwip_netif, &src_ip);
            UNLOCK_TCPIP_CORE();
            
            pbuf_free(packet);
            
            if (err == ERR_OK) {
                ESP_LOGD(TAG_WIFI, "TX from " IPV6STR, IPV62STR(ip6));
                program_state_post(DONE);
            } else {
                ESP_LOGW(TAG_WIFI, "Error at TX from " IPV6STR ", (code: %d)", IPV62STR(ip6), err);
                program_state_post(ERROR);
            }
        }
    }

    vTaskDelete(NULL);
}

void wifi_rx_task(void *pvParameters) {
    ezb_err_t err = EZB_ERR_FAIL;
    wifi_raw_frame_t frame = {0};

    while (1) {
        err = EZB_ERR_FAIL;
        memset(&frame, 0, sizeof(wifi_raw_frame_t));

        if (xQueueReceive(zigbee_tx_raw_queue, &frame, portMAX_DELAY) == pdTRUE) {
            uint64_t ieee_addr = 0;
            gateway_ieee_from_ipv6(&ieee_addr, &frame.ip6);

            const zigbee_device_t* dst_device = gateway_find_device_by_ieee(ieee_addr);
            if (dst_device == NULL || !dst_device->is_active) {
                ESP_LOGE(TAG_WIFI, "Error at TX to "IPV6STR", device not active", IPV62STR(frame.ip6));
                program_state_post(ERROR);

                continue;
            }

            ezb_address_t dst_addr = {
                .addr_mode = EZB_ADDR_MODE_SHORT,
                .u.short_addr = dst_device->short_addr
            };

            ezb_zcl_cmd_ctrl_t cmd_ctrl = {   
                .dst_addr = dst_addr,
                .dst_ep = frame.msg.dst_ep,
                .src_ep = frame.msg.src_ep,
                .cluster_id = frame.msg.cluster_id,
                .fc ={
                    .manuf_specific = frame.msg.manuf_spec,
                    .direction = frame.msg.direction,
                    .dis_default_rsp = frame.msg.def_resp
                }
            };

            if (frame.msg.manuf_spec == 1)
                cmd_ctrl.manuf_code = frame.msg.manuf_code;
            else
                cmd_ctrl.manuf_code = EZB_ZCL_STD_MANUF_CODE;

            switch (frame.msg.frame_type) {
            case EZB_ZCL_FRAME_TYPE_CLUSTER_SPECIFIC: {
                ezb_zcl_custom_cmd_t custom_cmd = {
                    .cmd_ctrl = cmd_ctrl,
                    .cmd_id = frame.msg.cmd_id,
                    .data_length = frame.msg.length,
                    .data = (frame.msg.length > 0) ? frame.msg.payload : NULL
                };
                
                ZIGBEE_LOCK_WITH_ERR(err, ezb_zcl_custom_cmd_req(&custom_cmd));
                break;
            }
            case EZB_ZCL_FRAME_TYPE_COMMON: {
                switch (frame.msg.cmd_id) {
                // case EZB_ZCL_CMD_READ_ATTRIBUTES: {
                //     break;
                // }
                // case EZB_ZCL_CMD_WRITE_ATTRIBUTES:
                // case EZB_ZCL_CMD_WRITE_ATTRIBUTES_UNDIVIDED:
                // case EZB_ZCL_CMD_WRITE_ATTRIBUTES_NO_RESPONSE: {
                //     break;
                // }
                case EZB_ZCL_CMD_CONFIGURE_REPORTING: { // działa jedynie dla stałych 24B struktur w frame.msg.payload
                    uint16_t record_number = frame.msg.length / sizeof(ezb_zcl_config_report_record_t);
                    if (record_number == 0) {
                        err = EZB_ERR_EMPTY_DATA;
                        break;
                    }

                    ezb_zcl_config_report_record_t records[ZIGBEE_MAX_PAYLOAD / sizeof(ezb_zcl_config_report_record_t)];
                    memcpy(records, frame.msg.payload, record_number * sizeof(ezb_zcl_config_report_record_t));

                    ezb_zcl_config_report_cmd_t config_report = {
                        .cmd_ctrl = cmd_ctrl,
                        .payload = {
                            .record_number = record_number,
                            .record_field = records
                        }
                    };

                    ZIGBEE_LOCK_WITH_ERR(err, ezb_zcl_config_report_cmd_req(&config_report));
                    break;
                }
                // case EZB_ZCL_CMD_READ_REPORTING_CONFIGURATION: {
                //     break;
                // }
                // case EZB_ZCL_CMD_REPORT_ATTRIBUTES: {
                //     // zgłoszenie bez odpytania, np. serwer czas
                //     break;
                // }
                // case EZB_ZCL_CMD_DEFAULT_RESPONSE: {
                //     break;
                // }
                // case EZB_ZCL_CMD_DISCOVER_ATTRIBUTES:
                // case EZB_ZCL_CMD_DISCOVER_ATTRIBUTES_EXTENDED: {
                //     break;
                // }
                // case EZB_ZCL_CMD_DISCOVER_COMMANDS_RECEIVED: {
                //     break;
                // }
                // case EZB_ZCL_CMD_DISCOVER_COMMANDS_GENERATED: {
                //     break;
                // }
                default: 
                    err = EZB_ERR_FAIL;
                }

                break;
            }
            default: 
                err = EZB_ERR_FAIL;
            }

            if (err == EZB_ERR_NONE) {
                ESP_LOGD(TAG_ZIGBEE, "TX to "IEEESTR, IEEE2STR(ieee_addr));
                program_state_post(DONE);
            } else {
                ESP_LOGW(TAG_ZIGBEE, "Error at TX to "IEEESTR", (code: %04x)", IEEE2STR(ieee_addr), err);
                program_state_post(ERROR);
            }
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
