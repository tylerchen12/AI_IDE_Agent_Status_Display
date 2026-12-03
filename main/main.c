#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "led.h"
#include "oled.h"
#include "led_status.h"
#include "ble_svc.h"
#if CONFIG_STATUS_LED_AUDIO_ENABLE
#include "es8311_audio.h"
#endif

static const char *TAG = "main";

/**
 * @brief       程序入口
 * @param       无
 * @retval      无
 */
void app_main(void)
{
    esp_err_t ret;

    ret = nvs_flash_init();     /* 初始化NVS */
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    else if (ret != ESP_OK)
    {
        /* NVS 不可用不阻塞点灯：BLE 未使用持久化配置 */
        ESP_LOGW(TAG, "nvs init failed: %s (continue anyway)", esp_err_to_name(ret));
    }

    led_probe_scan();           /* 换板诊断：LED_PROBE_ON_BOOT=1 时定位 RGB 引脚 */
    oled_bus_scan();            /* 换板诊断：OLED_BUS_SCAN_ON_BOOT=1 时定位屏幕接线 */
    led_init();                 /* 初始化LED */
    led_status_start();         /* 启动LED状态机任务 */

#if CONFIG_STATUS_LED_AUDIO_ENABLE
    /* 语音播报：初始化失败只禁用播报，不影响点灯与BLE */
    if (audio_prompt_init() != ESP_OK)
    {
        ESP_LOGW(TAG, "audio prompt init failed, voice disabled");
    }
#endif

    ble_svc_init();             /* 初始化BLE GATT服务并开始广播 */

    /* 启动日志：复位原因帮助区分上电/烧录/看门狗，堆信息用于发现内存泄漏 */
    ESP_LOGI(TAG, "ai_ide_agent_status_display started, reset_reason=%d free_heap=%u",
             (int)esp_reset_reason(), (unsigned)esp_get_free_heap_size());
}