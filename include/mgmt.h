#ifndef MGMT_H
#define MGMT_H

// długiść nagłówka ramki MGMT
#define MGMT_FRAME_HEADER       3
// maksymalna długość payloadu ramki MGMT
#define MGMT_MAX_LENGTH         256

/* struktura ramki zarządzającej bramką */
typedef struct {
    uint8_t cmd;
    uint8_t TSN;
    uint8_t length;
    uint8_t data[MGMT_MAX_LENGTH];
} mgmt_frame_t;

// potwierdzenie odebrania / wykonania komendy
// payload: (opcjonalnie) STATUS (1B) 
#define MGMT_CMD_ACK            0x00
#define MGMT_ERR_OK             0x00
#define MGMT_ERR_FAIL           0x01

// ustawienie nazwy i hasła WiFi
// payload: SSID \0 (32B) | PASSWORD \0 (64B) 
#define MGMT_CMD_SET_WIFI       0x01

// ustawienie adresu IPv6 serwera
// payload: IPV6_ADDR (16B)
#define MGMT_CMD_SET_SERVER     0x02
// ustawienie typu klastrów (MSB) na 1
#define MGMT_SERVER_CLUSTER(x)  (0b1000'0000 | x)
// ustawienie typu klastrów (MSB) na 0
#define MGMT_CLIENT_CLUSTER(x)  (0b0111'1111 & x)

// otwarcie sieci Zigbee na parowanie
// payload: TIME_S (1B)
#define MGMT_CMD_START_PAIRING  0x03

// raport EP i CL z urządzenia końcowego
// payload: IEEE_ADDR (8B) | EP_ID (1B) | CLUSTER_TYPE (1b) | COUNT (7b) | CLUSTERS_LIST
#define MGMT_CMD_REPORT_ED      0x04



#endif // MGMT_H