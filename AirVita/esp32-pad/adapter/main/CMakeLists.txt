idf_component_register(SRCS "airvita_pad.c" "dhcp_server.c" "avnet.c" "pad.c" "netlog.c" "sta.c" "status.c" "../../../common/avsec.c"
                       INCLUDE_DIRS "" "../../../common"
                       PRIV_REQUIRES esp_wifi esp_netif lwip nvs_flash esp_timer driver spi_flash)
