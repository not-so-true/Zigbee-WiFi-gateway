#include "config.h"
#include "gateway.h"
#include "zigbee.h"
#include "wifi.h"
#include "mgmt.h"
#include "tools.h"

static atomic_uint pending = 0;
static uint8_t aps_counter = 0;



static esp_err_t zigbee_init_descriptors(void) {
    ezb_zcl_basic_cluster_server_config_t basic_cfg = {
        .zcl_version = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_DC_SOURCE
    };

    // klastry serwerowe
    ezb_zcl_cluster_desc_t zcl_basic = ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_cluster_desc_t zcl_identify = ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_cluster_desc_t zcl_time = ezb_zcl_time_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
    
    ezb_zcl_basic_server_generic_device_type_t generic_device_type = EZB_ZCL_BASIC_GENERIC_DEVICE_TYPE_GATEWAY_OR_BRIDGE;
    ezb_zcl_basic_cluster_desc_add_attr(zcl_basic, EZB_ZCL_ATTR_BASIC_GENERIC_DEVICE_TYPE_ID, &generic_device_type);

    // klastry klienckie - brak, ze względu na gateway_endpoint, który pomija weryfikację klastrów klienckich w wymianie danych
    // ezb_zcl_cluster_desc_t zcl_basic_c = ezb_zcl_basic_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT);
    // ezb_zcl_cluster_desc_t zcl_identify_c = ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT);

    ezb_af_ep_config_t endpoint_cfg = {
        .ep_id = 1,
        .app_profile_id = EZB_AF_HA_PROFILE_ID,
        .app_device_id = EZB_ZHA_HOME_GATEWAY_DEVICE_ID,
        .app_device_version = 0
    };

    ezb_af_ep_desc_t zcl_endpoint = ezb_af_create_gateway_endpoint(&endpoint_cfg);
    if (zcl_endpoint == EZB_INVALID_AF_EP_DESC)
        return ESP_ERR_NOT_FINISHED;
    
    ezb_af_endpoint_add_cluster_desc(zcl_endpoint, zcl_basic);
    ezb_af_endpoint_add_cluster_desc(zcl_endpoint, zcl_identify);
    ezb_af_endpoint_add_cluster_desc(zcl_endpoint, zcl_time);
        
    ezb_af_device_desc_t zcl_node = ezb_af_create_device_desc();
    if (zcl_node == EZB_INVALID_AF_DEVICE_DESC)
        return ESP_ERR_NOT_FINISHED;
    
    ezb_err_t err1 = ezb_af_device_add_endpoint_desc(zcl_node, zcl_endpoint);
    ezb_err_t err2 = ezb_af_device_desc_register(zcl_node);

    if (err1 != EZB_ERR_NONE || err2 != EZB_ERR_NONE)
        return ESP_ERR_NOT_FINISHED;

    return ESP_OK;
}

static bool is_cluster_to_bind(uint16_t cluster_id) {
    switch (cluster_id) {
        case 0x0000: // Basic
        case 0x0003: // Identify
        case 0x0004: // Groups
        case 0x0005: // Scenes
        case 0x0007: // Switch Configuration
        case 0x000A: // Time
        case 0x0015: // Commissioning
        case 0x0019: // OTA Upgrade
        case 0x0021: // Green Power
        case 0x0500: // IAS Zone
        case 0x0704: // Tunneling
        case 0x0B01: // Meter Identification
        case 0x1000: // Touchlink
            return false;
        default:
            return true;
    }
}

static void zdo_bind_callback(const ezb_zdp_bind_req_result_t *result, void *user_ctx) {
    pending--;

    ezb_err_t err = result->error;
    if (err == EZB_ERR_NONE) {
        ezb_zdp_status_t status = result->rsp->status;
        ESP_LOGD(TAG_ZIGBEE, "Done at zdo_bind_req, status: 0x%02x", status);
    } else
        ESP_LOGE(TAG_ZIGBEE, "Error occured, code: 0x%04x", err);

    if (pending == 0) ESP_LOGI(TAG_ZIGBEE, "ZDO Interview and Binding finished");
}

static void zdo_simple_desc_callback(const ezb_zdo_simple_desc_req_result_t *result, void *user_ctx) {
    pending--;

    ezb_err_t err = result->error;
    ESP_RETURN_VOID_ON_ERROR(esp_zigbee_err_to_esp(err), TAG_ZIGBEE, "Error occured, code: 0x%04x", err);

    ezb_zdp_status_t status     = result->rsp->status;
    ezb_shortaddr_t  short_addr = result->rsp->nwk_addr_of_interest;
    ezb_af_simple_desc_t desc   = result->rsp->desc; 

    if (status != EZB_ZDP_STATUS_SUCCESS) {
        ESP_LOGE(TAG_ZIGBEE, "Failure at simple_desc_req, status: 0x%02x", status);
        program_state_post(ERROR);

        return;
    }
    
    ezb_extaddr_t ieee_addr = {0};
    zigbee_device_t* device = gateway_find_device_by_short(short_addr);
    
    if (device == NULL)
        ezb_address_extended_by_short(short_addr, &ieee_addr);
    else
        ieee_addr.u64 = device->ieee_addr;

    if (ieee_addr.u64 == 0) return; // nieznane urządzenie

    ezb_zdo_bind_req_t req = {
        .dst_nwk_addr = short_addr,
        .field = {
            .src_addr       = ieee_addr,
            .src_ep         = desc.ep_id,
            .dst_addr_mode  = EZB_ADDR_MODE_SHORT,
            .dst_addr.short_addr = 0x0000,
            .dst_ep         = 0x01,
        },
        .cb = zdo_bind_callback
    };

    uint8_t in_count  = desc.app_input_cluster_count;
    uint8_t out_count = desc.app_output_cluster_count;
    
    uint16_t binded_clusters[255] = {0};

    mgmt_frame_t report_input = {
        .cmd  = MGMT_CMD_REPORT_ED,
        .length  = 10,
        .data[0] = TOOLS_GET_BYTE(ieee_addr.u64, 0),
        .data[1] = TOOLS_GET_BYTE(ieee_addr.u64, 1),
        .data[2] = TOOLS_GET_BYTE(ieee_addr.u64, 2),
        .data[3] = TOOLS_GET_BYTE(ieee_addr.u64, 3),
        .data[4] = TOOLS_GET_BYTE(ieee_addr.u64, 4),
        .data[5] = TOOLS_GET_BYTE(ieee_addr.u64, 5),
        .data[6] = TOOLS_GET_BYTE(ieee_addr.u64, 6),
        .data[7] = TOOLS_GET_BYTE(ieee_addr.u64, 7),
        .data[8] = desc.ep_id,
        .data[9] = MGMT_SERVER_CLUSTER(in_count), // obcięcie do 7b, bo najczęściej mniej niż 128 
    };

    // klastry input (Server)
    for (uint8_t i = 0; i < in_count; i++) {
        uint16_t current_cluster = desc.app_cluster_list[i];

        // zapis do ramki MGMT dla serwera
        report_input.data[report_input.length] = (uint8_t) TOOLS_GET_BYTE(current_cluster, 0);
        report_input.length++;
        report_input.data[report_input.length] = (uint8_t) TOOLS_GET_BYTE(current_cluster, 1);
        report_input.length++;

        ESP_LOGI(TAG_ZIGBEE, "Cluster discovered, type: server, id: 0x%04x", current_cluster);
        
        if (is_cluster_to_bind(current_cluster) && desc.ep_id < 0xf1) {
            binded_clusters[i] = current_cluster;
            
            ESP_LOGD(TAG_ZIGBEE, "Binding 0x%04x from endpoint %d...", current_cluster, desc.ep_id);

            req.field.cluster_id = current_cluster;
            ezb_zdo_bind_req(&req);
            
            pending++;
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }

    if (xQueueSend(mgmt_tx_queue, &report_input, pdMS_TO_TICKS(10000)) == errQUEUE_FULL)
        ESP_LOGE(TAG_MGMT, "Error at TX, frame processing timeout");
    else
        program_state_post(PROCESSING);

    mgmt_frame_t report_output = {
        .cmd  = MGMT_CMD_REPORT_ED,
        .length  = 10,
        .data[0] = TOOLS_GET_BYTE(ieee_addr.u64, 0),
        .data[1] = TOOLS_GET_BYTE(ieee_addr.u64, 1),
        .data[2] = TOOLS_GET_BYTE(ieee_addr.u64, 2),
        .data[3] = TOOLS_GET_BYTE(ieee_addr.u64, 3),
        .data[4] = TOOLS_GET_BYTE(ieee_addr.u64, 4),
        .data[5] = TOOLS_GET_BYTE(ieee_addr.u64, 5),
        .data[6] = TOOLS_GET_BYTE(ieee_addr.u64, 6),
        .data[7] = TOOLS_GET_BYTE(ieee_addr.u64, 7),
        .data[8] = desc.ep_id,
        .data[9] = MGMT_SERVER_CLUSTER(out_count), // obcięcie do 7b, bo najczęściej mniej niż 128 
    };

    // klastry output (Client)
    for (uint8_t i = in_count; i < in_count + out_count; i++) {
        uint16_t current_cluster = desc.app_cluster_list[i];

        // zapis do ramki MGMT dla serwera
        report_input.data[report_input.length] = (uint8_t) TOOLS_GET_BYTE(current_cluster, 0);
        report_input.length++;
        report_input.data[report_input.length] = (uint8_t) TOOLS_GET_BYTE(current_cluster, 1);
        report_input.length++;

        ESP_LOGI(TAG_ZIGBEE, "Cluster discovered, type: client, id: 0x%04x", current_cluster);

        if (is_cluster_to_bind(current_cluster) && desc.ep_id < 0xf1) {
            bool was_binded = false;
            for (uint8_t j = 0; j < in_count; j++) {
                if (binded_clusters[j] != 0)
                    was_binded = binded_clusters[j] == current_cluster ? true : false;
                else
                    break;
            }

            if (!was_binded) {
                ESP_LOGD(TAG_ZIGBEE, "Binding 0x%04x from endpoint %d...", current_cluster, desc.ep_id);
                
                req.field.cluster_id = current_cluster;
                ezb_zdo_bind_req(&req);
                
                pending++;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }

    if (xQueueSend(mgmt_tx_queue, &report_output, pdMS_TO_TICKS(10000)) == errQUEUE_FULL)
        ESP_LOGE(TAG_MGMT, "Error at TX, frame processing timeout");
    else
        program_state_post(PROCESSING);
}

static void zdo_active_ep_callback(const ezb_zdo_active_ep_req_result_t *result, void *user_ctx) {
    pending--;

    ezb_err_t err = result->error;
    ESP_RETURN_VOID_ON_ERROR(esp_zigbee_err_to_esp(err), TAG_ZIGBEE, "Error occured, code: 0x%04x", err);

    ezb_zdp_status_t status             = result->rsp->status;
    ezb_shortaddr_t  short_addr         = result->rsp->nwk_addr_of_interest;
    uint8_t          active_ep_count    = result->rsp->active_ep_count;
    uint8_t         *active_ep_list     = result->rsp->active_ep_list;

    if (status != EZB_ZDP_STATUS_SUCCESS) {
        ESP_LOGE(TAG_ZIGBEE, "Failure at active_ep_req, status: %02x", status);
        program_state_post(ERROR);

        return;
    }

    ezb_zdo_simple_desc_req_t req = {
        .dst_nwk_addr = short_addr,
        .field = { .nwk_addr_of_interest = short_addr },
        .cb         = zdo_simple_desc_callback
    };

    for (uint16_t i = 0; i < active_ep_count; i++) {
        req.field.endpoint = active_ep_list[i];
        ezb_zdo_simple_desc_req(&req);

        pending++;
    }
}

static void zigbee_start_interview(ezb_shortaddr_t short_addr) {
    ezb_zdo_active_ep_req_t req = {
        .dst_nwk_addr = short_addr,
        .field.nwk_addr_of_interest = short_addr,
        .cb = zdo_active_ep_callback
    };

    ESP_LOGI(TAG_ZIGBEE, "Starting ZDO Interview...");

    ezb_zdo_active_ep_req(&req);
    pending++;
}



void zigbee_init(void) {
    ESP_ERROR_CHECK(nvs_flash_init_partition(ZIGBEE_PARTITION));

    esp_zigbee_device_config_t zigbee_role = {
        .device_type = EZB_NWK_DEVICE_TYPE_COORDINATOR,
        .install_code_policy = false, // security setting, for later considaration
        .zczr_config = {.max_children = 32} // directly connected devices (other through routers)
    };
    esp_zigbee_platform_config_t zigbee_modem = {
        .storage_partition_name = ZIGBEE_PARTITION,
        .radio_config = {.radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE}, // external or internal radio
    };
    esp_zigbee_config_t zigbee_cfg = {
        .device_config = zigbee_role,
        .platform_config = zigbee_modem
    };

    ESP_ERROR_CHECK(esp_zigbee_init(&zigbee_cfg));
    ESP_ERROR_CHECK(zigbee_init_descriptors());

    ezb_app_signal_add_handler(zigbee_handler);
    ezb_apsde_data_indication_handler_register(zigbee_rx_callback);
    
    // ezb_mem_config_t zigbee_memory_cfg = {
    //     /** The capacity of the buffer pool */
    //     .buffer_pool_size = ,
    //     /** The capacity of the address table */
    //     .address_table_size = ,
    //     /** The capacity of the neighbor table */
    //     .neighbor_table_size = ,
    //     /** The capacity of the route table */
    //     .route_table_size = ,
    //     /** The capacity of the route discovery table */
    //     .route_discovery_table_size = ,
    //     /** The capacity of the route record table */
    //     .route_record_table_size = ,
    //     /** The capacity of the APS device key pair set */
    //     .aps_key_pair_set_size = ,
    //     /** The capacity of source entries in the APS binding table */
    //     .aps_bind_table_src_size = ,
    //     /** The capacity of destination entries in the APS binding table */
    //     .aps_bind_table_dst_size = 
    // };
    // ezb_config_memory(&zigbee_memory_cfg);
    
    //ezb_aps_secur_enable_distributed_security(false);
    ezb_bdb_set_primary_channel_set(ZIGBEE_PRIMARY_CHANNELS);
    ezb_bdb_set_secondary_channel_set(ZIGBEE_SECONDARY_CHANNELS);

    wifi_tx_queue = xQueueCreate(12, sizeof(zigbee_apsde_frame_t));

    ESP_LOGI(TAG_ZIGBEE, "Initialized successfully");
}

void zigbee_stack_task(void* pvParameters) {
    program_state_post(PROCESSING);
    ESP_ERROR_CHECK(esp_zigbee_start(false));

    esp_zigbee_launch_mainloop();

    esp_zigbee_deinit();
    vTaskDelete(NULL);
}

bool zigbee_handler(const ezb_app_signal_t* signal) {
    ezb_app_signal_type_t signal_type = ezb_app_signal_get_type(signal);
    ezb_err_t err = EZB_ERR_NONE;

    switch (signal_type) {
        case EZB_ZDO_SIGNAL_SKIP_STARTUP: {
            err = ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
            break;
        }
        case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
        case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
            ezb_bdb_signal_simple_params_t params = *((ezb_bdb_signal_simple_params_t *)ezb_app_signal_get_params(signal));
            if (params.status == EZB_BDB_STATUS_SUCCESS) {
                if (ezb_bdb_is_factory_new()) {
                    gateway_map_init(); // utworzenie mapy urządzeń

                    ESP_LOGI(TAG_ZIGBEE, "Factory new device, creating network...");
                    err = ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_FORMATION);
                } else {
                    gateway_restore_map();

                    ESP_LOGI(TAG_ZIGBEE, "Device reboot, network recreated");
                    program_state_post(DONE);
                }

                xEventGroupSetBits(event_group, ZIGBEE_BIT);
            } else {
                ESP_LOGE(TAG_ZIGBEE, "Network initialisation failure (status: 0x%02x), retrying...", params.status);
                program_state_post(ERROR);

                err = ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
            }
            break;
        }
        case EZB_BDB_SIGNAL_FORMATION: { // formacja sieci przy ustawieniach fabrycznych (pierwszy start)
            ezb_bdb_signal_simple_params_t params = *((ezb_bdb_signal_simple_params_t *)ezb_app_signal_get_params(signal));
            if (params.status == EZB_BDB_STATUS_SUCCESS) {
                ESP_LOGI(TAG_ZIGBEE, "Network creation successful");
                program_state_post(DONE);

                xEventGroupSetBits(event_group, ZIGBEE_BIT);
            } else {
                ESP_LOGE(TAG_ZIGBEE, "Network creation failure (status: 0x%02x), retrying...", params.status);
                program_state_post(ERROR);

                err = ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_FORMATION);
            }
            break;
        }
        case EZB_BDB_SIGNAL_STEERING: {
            ezb_bdb_signal_simple_params_t params = *((ezb_bdb_signal_simple_params_t *)ezb_app_signal_get_params(signal));

            if (params.status != EZB_BDB_STATUS_SUCCESS) {
                ESP_LOGE(TAG_ZIGBEE, "Network steering failure (status: 0x%02x), retrying...", params.status);
                program_state_post(ERROR);

                err = ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
            }
            break;
        }


        case EZB_NWK_SIGNAL_PANID_CONFLICT_DETECTED: {
            break;
        }
        case EZB_NWK_SIGNAL_NETWORK_STATUS: { // statusy błędów zwracane w sieci
            ezb_nwk_signal_network_status_params_t params = *((ezb_nwk_signal_network_status_params_t *)ezb_app_signal_get_params(signal));
            ezb_extaddr_t extaddr;
            err = ezb_address_extended_by_short(params.network_addr, &extaddr); // inny error handling!
            ESP_LOGE(TAG_ZIGBEE, "Device " IEEESTR " reported %s", IEEE2STR(extaddr.u64), ezb_nwk_network_status_to_string(params.status));
            break;
        }
        case EZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: { // informacja o zamknieciu lub otwarciu sieci
            ezb_nwk_signal_permit_join_status_params_t params = *((ezb_nwk_signal_permit_join_status_params_t *)ezb_app_signal_get_params(signal));
            if (params.duration > 0) {
                ESP_LOGI(TAG_ZIGBEE, "Network open for %d s", params.duration);
                program_state_post(PROCESSING);
            } else {
                ESP_LOGI(TAG_ZIGBEE, "Network pairing closed");
                program_state_post(IDLE);
            }
            break;
        }


        case EZB_ZDO_SIGNAL_DEVICE_ANNCE: { // rejestracja urządzenia w sieci
            ezb_zdo_signal_device_annce_params_t params = *((ezb_zdo_signal_device_annce_params_t *)ezb_app_signal_get_params(signal));

            esp_ip6_addr_t ipv6;

            gateway_ipv6_from_ieee(&ipv6, &params.device_addr.u64);
            esp_netif_add_ip6_address(wifi_netif, ipv6, false);
            
            gateway_map_insert(params.device_addr.u64, params.short_addr);

            ESP_LOGI(TAG_ZIGBEE, "========== NEW DEVICE =========");
            ESP_LOGI(TAG_ZIGBEE, "short addr: 0x%04X", params.short_addr);
            ESP_LOGI(TAG_ZIGBEE, "IEEE addr:  " IEEESTR, IEEE2STR(params.device_addr.u64));
            ESP_LOGI(TAG_ZIGBEE, "IPv6 addr:  " IPV6STR, IPV62STR(ipv6));
            ESP_LOGI(TAG_ZIGBEE, "===============================");
            break;
        }
        case EZB_ZDO_SIGNAL_DEVICE_AUTHORIZED: {
            ezb_zdo_signal_device_authorized_params_t params = *((ezb_zdo_signal_device_authorized_params_t *)ezb_app_signal_get_params(signal));
            
            if (params.status == EZB_ZDO_AUTH_STATUS_SUCCESS) {
                program_state_post(DONE);
                zigbee_start_interview(params.short_addr);
            }

            break;
        }
        case EZB_ZDO_SIGNAL_DEVICE_UNAVAILABLE: { // urządzenie nieosiągalne
            ezb_zdo_signal_device_unavailable_params_t params = *((ezb_zdo_signal_device_unavailable_params_t *)ezb_app_signal_get_params(signal));
            ESP_LOGI(TAG_ZIGBEE, "Device " IEEESTR " unreachable", IEEE2STR(params.device_addr.u64));
            break;
        }
        case EZB_ZDO_SIGNAL_LEAVE_INDICATION: { // powiadomienie o wyjściu urządzenia z sieci
            ezb_zdo_signal_leave_indication_params_t params = *((ezb_zdo_signal_leave_indication_params_t *)ezb_app_signal_get_params(signal));
            
            gateway_map_remove_by_ieee(params.device_addr.u64);
            
            if (params.leave_type == EZB_ZDO_LEAVE_TYPE_REJOIN)
                ESP_LOGI(TAG_ZIGBEE, "Device " IEEESTR " left the network, will try to rejoin", IEEE2STR(params.device_addr.u64));
            else
                ESP_LOGI(TAG_ZIGBEE, "Device " IEEESTR " left the network", IEEE2STR(params.device_addr.u64));
            break;
        }
        case EZB_ZDO_SIGNAL_LEAVE: { // wyjście bramki z sieci
            ezb_zdo_signal_leave_params_t params = *((ezb_zdo_signal_leave_params_t *)ezb_app_signal_get_params(signal));
            if (params.leave_type == EZB_ZDO_LEAVE_TYPE_REJOIN)
                ESP_LOGI(TAG_ZIGBEE, "Left the network, will try to rejoin");
            else
                ESP_LOGI(TAG_ZIGBEE, "Left the network");

            xEventGroupClearBits(event_group, ZIGBEE_BIT);
            break;
        }
        case EZB_ZDO_SIGNAL_ERROR: {
            ESP_LOGE(TAG_ZIGBEE, "Generic error in signaling detected");
            break;
        }
        default: {
            ESP_LOGW(TAG_ZIGBEE, "Unhandled signal received: %s", ezb_app_signal_to_string(signal_type));
            return false;
        }
    }

    if (err != EZB_ERR_NONE) {
        ESP_LOGE(TAG_ZIGBEE, "Error at %s, code: 0x%02X", ezb_app_signal_to_string(signal_type), err);
        program_state_post(ERROR);
    }

    return true;
}

bool zigbee_rx_callback(const ezb_apsde_data_ind_t *ind) {
    // ZS 2.2.5.1.2 - endpoint = 0 oznacza ramkę ZDO, którą przetworzy stos
    if (ind->dst_endpoint == 0 || ind->profile_id == EZB_AF_ZDP_PROFILE_ID) return false;

    // wspierane endpointy ZCL to 1-240 oraz niewspierane są profile inne niż HA
    if (ind->dst_endpoint > 240 || ind->profile_id != EZB_AF_HA_PROFILE_ID) return true;

    if (ind->asdu == NULL) return false;

    zigbee_apsde_frame_t frame = {0};

    switch(ind->src_address.addr_mode) {
        case EZB_ADDR_MODE_SHORT: {
            ezb_shortaddr_t short_addr = ind->src_address.u.short_addr;
            const zigbee_device_t* device = gateway_find_device_by_short(short_addr);
            if (device == NULL) {
                ezb_extaddr_t ext_addr = {0};
                ezb_address_extended_by_short(short_addr, &ext_addr);
                frame.addr.ieee = ext_addr.u64;
            } else
                frame.addr.ieee = device->ieee_addr;
            break;
        }
        case EZB_ADDR_MODE_EXT: {
            frame.addr.ieee = ind->src_address.u.extended_addr.u64;
            break;
        }
        default: return true; // brak obsługi niewspieranych trybów adresowania
    }

    if (frame.addr.ieee == 0) return true; // nieznane urządzenie

    if (ind->dst_address.addr_mode == EZB_ADDR_MODE_SHORT && ind->dst_address.u.short_addr >= 0xfff8)
        frame.frame_control.delivery_mode = ZIGBEE_BROADCAST_DELIVERY;
    else
        frame.frame_control.delivery_mode = ZIGBEE_UNICAST_DELIVERY;
    
    frame.frame_control.ACK_request = 0; // ACK obsługiwane już na łączu Zigbee
    frame.dst_ep      = ind->dst_endpoint;
    frame.cluster_id  = ind->cluster_id;
    frame.profile_id  = ind->profile_id;
    frame.src_ep      = ind->src_endpoint;
    frame.aps_counter = aps_counter;

    aps_counter++; // inkrementacja systemowego licznika

    frame.payload.frame_control.frame_type   = ind->asdu[0]      & 0b0000'0011;
    frame.payload.frame_control.manuf_spec   = ind->asdu[0] >> 2 & 0b0000'0001;
    frame.payload.frame_control.direction    = ind->asdu[0] >> 3 & 0b0000'0001;
    frame.payload.frame_control.dis_def_rsp  = ind->asdu[0] >> 4 & 0b0000'0001;
    
    uint8_t offset = 0;

    if (frame.payload.frame_control.manuf_spec == 1) {
        frame.payload.manuf_code_LSB = ind->asdu[1];
        frame.payload.manuf_code_MSB = ind->asdu[2];
        frame.payload.TSN            = ind->asdu[3];
        frame.payload.cmd_id         = ind->asdu[4];
        frame.payload.length         = ind->asdu_length - 5; // ZCL header ma 5B długości
        offset = 5;
    } else {
        frame.payload.TSN            = ind->asdu[1];
        frame.payload.cmd_id         = ind->asdu[2];
        frame.payload.length         = ind->asdu_length - 3; // ZCL header ma 3B długości
        offset = 3;
    }

    if (frame.payload.length > 0) 
        memcpy(frame.payload.payload, ind->asdu + offset, (size_t) frame.payload.length);

    if (xQueueSend(wifi_tx_queue, &frame, pdMS_TO_TICKS(10000)) == errQUEUE_FULL)
        ESP_LOGE(TAG_ZIGBEE, "Error at RX, frame processing timeout");
    else
        program_state_post(PROCESSING);

    return true;
}

void zigbee_start_pairing(uint8_t duration) {
    ZIGBEE_LOCK(ezb_bdb_open_network(duration));
}

void zigbee_print_network_info(void) {
    if (esp_zigbee_lock_acquire(portMAX_DELAY) == true) {
        uint8_t channel = ezb_nwk_get_current_channel();
        ezb_panid_t panid = ezb_nwk_get_panid();
        ezb_shortaddr_t shortaddr = ezb_nwk_get_short_address();

        ezb_extaddr_t extaddr;
        ezb_nwk_get_extended_address(&extaddr);
        ezb_extpanid_t extpanid;
        ezb_nwk_get_extended_panid(&extpanid);

        esp_zigbee_lock_release();

        ESP_LOGI(TAG_ZIGBEE, "======== NETWORK INFO =========");
        ESP_LOGI(TAG_ZIGBEE, "Channel:     %d", channel);
        ESP_LOGI(TAG_ZIGBEE, "PAN ID:      0x%04X", panid);
        ESP_LOGI(TAG_ZIGBEE, "Ext PAN ID:  0x%016llX", extpanid.u64);
        ESP_LOGI(TAG_ZIGBEE, "Coord Addr:  0x%04X", shortaddr);
        ESP_LOGI(TAG_ZIGBEE, "Coord MAC:   "IEEESTR, IEEE2STR(extaddr.u64));
        ESP_LOGI(TAG_ZIGBEE, "===============================");
    }
}

void zigbee_print_active_devices(void) {
    if (esp_zigbee_lock_acquire(portMAX_DELAY) == true) {
        // ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
        // ezb_nwk_neighbor_info_t record;
        // uint16_t count = 0;

        ESP_LOGI(TAG_ZIGBEE, "====== CONNECTED DEVICES ======");
        // while (ezb_nwk_nbr_iterator_next(&it, &record) == EZB_ERR_NONE) {
        //     const char *role = (record.device_type == EZB_NWK_DEVICE_TYPE_ROUTER) ? "Router" :
        //                        (record.device_type == EZB_NWK_DEVICE_TYPE_END_DEVICE) ? "EndDev" : "Other";

        //     ESP_LOGI(TAG_ZIGBEE, "[%d] Short: 0x%04X | IEEE: 0x%016llX | Role: %s | LQI: %d | RSSI: %d dBm",
        //              ++count, record.short_addr, record.ieee_addr.u64, role, record.lqi, record.rssi);
        // }

        // if (count == 0) {
        //     ESP_LOGI(TAG_ZIGBEE, "No devices connected.");

        ESP_LOGI(TAG_ZIGBEE, "===============================");

        esp_zigbee_lock_release();
    }
}
