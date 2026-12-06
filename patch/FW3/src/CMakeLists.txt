idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "." "../vendor/ArduinoJson/src"
    REQUIRES bt driver esp_timer esp_partition mbedtls app_update nvs_flash spiffs bootloader_support)
spiffs_create_partition_image(spiffs "${CMAKE_CURRENT_LIST_DIR}/../data")
