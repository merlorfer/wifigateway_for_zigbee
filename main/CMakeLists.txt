# main component CMakeLists.txt
# WiFi Gateway application

idf_component_register(
    SRCS "oled_display.c" "main.c"
         "uart_manager.c"
         "wifi_prov.c"
         "http_server.c"
         "link_health.c"
         "oled_button.c"
         "gw_identity.c"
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
                  esp_driver_i2c
)

# The SPIFFS image needs to combine two directories: ../web (copied
# unmodified from CLCode01) and ../gw_web (this project's own UI
# additions, kept separate on purpose). spiffs_create_partition_image only
# takes one source directory, so stage both into one folder first.
set(GW_SPIFFS_STAGING_DIR "${CMAKE_BINARY_DIR}/spiffs_staging")
file(MAKE_DIRECTORY "${GW_SPIFFS_STAGING_DIR}")
file(COPY "${CMAKE_SOURCE_DIR}/web/" DESTINATION "${GW_SPIFFS_STAGING_DIR}")
file(COPY "${CMAKE_SOURCE_DIR}/gw_web/" DESTINATION "${GW_SPIFFS_STAGING_DIR}")

spiffs_create_partition_image(storage "${GW_SPIFFS_STAGING_DIR}" FLASH_IN_PROJECT)
