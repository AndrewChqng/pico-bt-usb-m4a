#ifndef PICO_BT_USB_M4A_BTSTACK_CONFIG_H
#define PICO_BT_USB_M4A_BTSTACK_CONFIG_H

/* Port related features */
#define HAVE_EMBEDDED_TIME_MS
#define HAVE_ASSERT
#define ENABLE_LOG_ERROR
#define ENABLE_PRINTF_HEXDUMP
#define ENABLE_SOFTWARE_AES128

/* Bluetooth Classic features */
#ifndef ENABLE_CLASSIC
#define ENABLE_CLASSIC
#endif
#define ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE
#define ENABLE_GOEP_L2CAP

/* Bound L2CAP MTU to 916 bytes so single-frame RTP+LATM+AAC fits inside 896B raw AAC */
#define HCI_OUTGOING_PRE_BUFFER_SIZE                4
#define HCI_ACL_PAYLOAD_SIZE                        (916 + 4)
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT                4

/* Limit controller/host ACL buffers to prevent CYW43439 shared PIO-SPI bus overruns */
#define MAX_NR_CONTROLLER_ACL_BUFFERS               3
#define MAX_NR_CONTROLLER_SCO_PACKETS               3
#define ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL
#define HCI_HOST_ACL_PACKET_LEN                     1024
#define HCI_HOST_ACL_PACKET_NUM                     3
#define HCI_HOST_SCO_PACKET_LEN                     120
#define HCI_HOST_SCO_PACKET_NUM                     3

/* BTstack pool sizing */
#define MAX_NR_AVDTP_CONNECTIONS                    2
#define MAX_NR_AVDTP_STREAM_ENDPOINTS               2
#define MAX_NR_AVRCP_CONNECTIONS                    2
#define MAX_NR_BNEP_CHANNELS                        0
#define MAX_NR_BNEP_SERVICES                        0
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES   4
#define MAX_NR_GATT_CLIENTS                         0
#define MAX_NR_HCI_CONNECTIONS                      2
#define MAX_NR_HFP_CONNECTIONS                      0
#define MAX_NR_L2CAP_CHANNELS                       8
#define MAX_NR_L2CAP_SERVICES                       5
#define MAX_NR_RFCOMM_CHANNELS                      0
#define MAX_NR_RFCOMM_MULTIPLEXERS                  0
#define MAX_NR_RFCOMM_SERVICES                      0
#define MAX_NR_SERVICE_RECORD_ITEMS                 6
#define MAX_NR_SM_LOOKUP_ENTRIES                    3
#define MAX_NR_WHITELIST_ENTRIES                    1

#define MAX_NUM_LINK_KEYS                           8

/* Persistent TLV storage in flash for Bluetooth bonding keys */
#define NVM_NUM_DEVICE_DB_ENTRIES                   8
#define NVM_NUM_LINK_KEYS                           8

#endif /* PICO_BT_USB_M4A_BTSTACK_CONFIG_H */
