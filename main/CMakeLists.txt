# main component CMakeLists.txt
# WiFi Gateway application

idf_component_register(
    SRCS "main.c"
         "uart_manager.c"
         "wifi_prov.c"
         "http_server.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash
             esp_wifi
             esp_http_server
             esp_netif
             esp_event
             esp_timer
             spiffs
             json
    PRIV_REQUIRES esp_driver_gpio
                  esp_driver_uart
)

# Embed the web UI (copied from CLCode01/web) into the SPIFFS partition.
spiffs_create_partition_image(storage ../web FLASH_IN_PROJECT)
