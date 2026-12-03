idf_component_register(SRCS "main.c" "ble_svc.c" "led_status.c" "ui_lcd.c"
                       INCLUDE_DIRS "."
                       REQUIRES bt nvs_flash driver esp_timer esp_lcd BSP)