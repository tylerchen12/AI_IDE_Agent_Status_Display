#include "led.h"

#if BSP_LED_IS_WS2812

#include "esp_err.h"
#include "esp_log.h"
#include "driver/rmt_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* WS2812 时序（RMT 时钟 80MHz，1 tick = 12.5ns）：
 *   逻辑0: 高 ~0.4us(32) + 低 ~0.85us(68)
 *   逻辑1: 高 ~0.8us(64) + 低 ~0.45us(36)
 *   复位:  >50us 低电平（靠帧间空闲自动满足）
 */
#define WS2812_RMTResolution   (80 * 1000 * 1000)   /* 80MHz */
#define WS2812_NUM_LEDS        1

static rmt_channel_handle_t s_rmt_chan = NULL;
static rmt_encoder_handle_t s_rmt_enc  = NULL;
static uint8_t s_grb[WS2812_NUM_LEDS * 3];          /* WS2812 字节序为 G-R-B */
static uint8_t s_cur[3] = {0xFF, 0xFF, 0xFF};        /* 最近一次下发的颜色，用于跳帧去重 */

void led_init(void)
{
    /* 1. 创建 RMT 发送通道 */
    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num           = WS2812_GPIO_PIN,
        .clk_src            = RMT_CLK_SRC_DEFAULT,
        .resolution_hz      = WS2812_RMTResolution,
        .mem_block_symbols  = 64,
        .trans_queue_depth  = 4,
    };
    ESP_ERROR_CHECK(rmt_new_tx_channel(&tx_cfg, &s_rmt_chan));

    /* 2. 创建字节编码器：把每个 bit 按上面时序展开成 RMT 符号，MSB first */
    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .duration0 = 32, .level0 = 1, .duration1 = 68, .level1 = 0 },
        .bit1 = { .duration0 = 64, .level0 = 1, .duration1 = 36, .level1 = 0 },
        .flags.msb_first = 1,
    };
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&enc_cfg, &s_rmt_enc));

    /* 3. 使能通道 */
    ESP_ERROR_CHECK(rmt_enable(s_rmt_chan));

    led_clear();    /* 上电熄灭，避免花屏 */
}

void led_set_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    if (s_rmt_chan == NULL)
    {
        return;     /* 未初始化保护 */
    }
    if (r == s_cur[0] && g == s_cur[1] && b == s_cur[2])
    {
        return;     /* 颜色未变：跳过 RMT 发送，避免 50ms 周期的无意义阻塞 */
    }
    s_cur[0] = r;
    s_cur[1] = g;
    s_cur[2] = b;

    s_grb[0] = g;
    s_grb[1] = r;
    s_grb[2] = b;

    rmt_transmit_config_t tx = { .loop_count = 0 };
    if (rmt_transmit(s_rmt_chan, s_rmt_enc, s_grb, sizeof(s_grb), &tx) != ESP_OK)
    {
        return;     /* 运行期失败只丢一帧，不触发 abort 重启 */
    }
    rmt_tx_wait_all_done(s_rmt_chan, 1000);   /* 有限等待，保证帧间复位电平且不永久卡死 */
}

void led_clear(void)
{
    led_set_rgb(0, 0, 0);
}

#if LED_PROBE_ON_BOOT
/* 候选引脚：常见第三方 S3 开发板（N16R8 / DevKitC 克隆）的 RGB 数据脚。
 * 每颗引脚闪烁次数 = 序号+1，看到闪几下就知道是第几个引脚。 */
static const int s_probe_pins[] = {48, 38, 21, 47, 14, 2};

static void probe_blink(int gpio, int times)
{
    rmt_channel_handle_t chan = NULL;
    rmt_encoder_handle_t enc  = NULL;

    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num           = gpio,
        .clk_src            = RMT_CLK_SRC_DEFAULT,
        .resolution_hz      = WS2812_RMTResolution,
        .mem_block_symbols  = 64,
        .trans_queue_depth  = 4,
    };
    if (rmt_new_tx_channel(&tx_cfg, &chan) != ESP_OK)
    {
        ESP_LOGW("led_probe", "GPIO%d 不可用", gpio);
        return;
    }

    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .duration0 = 32, .level0 = 1, .duration1 = 68, .level1 = 0 },
        .bit1 = { .duration0 = 64, .level0 = 1, .duration1 = 36, .level1 = 0 },
        .flags.msb_first = 1,
    };
    if (rmt_new_bytes_encoder(&enc_cfg, &enc) != ESP_OK)
    {
        rmt_del_channel(chan);
        return;
    }
    rmt_enable(chan);

    uint8_t on[3]  = { 32, 0, 0 };   /* GRB：低亮度绿，避免刺眼 */
    uint8_t off[3] = { 0, 0, 0 };
    rmt_transmit_config_t tx = { .loop_count = 0 };

    for (int i = 0; i < times; i++)
    {
        rmt_transmit(chan, enc, on, sizeof(on), &tx);
        rmt_tx_wait_all_done(chan, 100);
        vTaskDelay(pdMS_TO_TICKS(250));
        rmt_transmit(chan, enc, off, sizeof(off), &tx);
        rmt_tx_wait_all_done(chan, 100);
        vTaskDelay(pdMS_TO_TICKS(350));
    }

    rmt_disable(chan);
    rmt_del_encoder(enc);
    rmt_del_channel(chan);
}

void led_probe_scan(void)
{
    const int n = (int)(sizeof(s_probe_pins) / sizeof(s_probe_pins[0]));
    ESP_LOGW("led_probe", "开始探测：数一下 RGB 灯闪了几下");
    for (int i = 0; i < n; i++)
    {
        ESP_LOGW("led_probe", "GPIO %d -> 闪 %d 下", s_probe_pins[i], i + 1);
        probe_blink(s_probe_pins[i], i + 1);
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    ESP_LOGW("led_probe", "探测结束");
}
#else
void led_probe_scan(void)
{
    /* 诊断开关关闭时为空实现，不影响正常启动时序 */
}
#endif  /* LED_PROBE_ON_BOOT */

#else  /* 普通 GPIO 双灯 */

void led_init(void)
{
    gpio_config_t gpio_init_struct = {0};

    gpio_init_struct.intr_type = GPIO_INTR_DISABLE;         /* 失能引脚中断 */
    gpio_init_struct.mode = GPIO_MODE_OUTPUT;               /* 纯输出模式 */
    gpio_init_struct.pull_up_en = GPIO_PULLUP_DISABLE;      /* 失能上拉 */
    gpio_init_struct.pull_down_en = GPIO_PULLDOWN_DISABLE;  /* 失能下拉 */

    /* 配置LED0引脚 */
    gpio_init_struct.pin_bit_mask = 1ull << LED0_GPIO_PIN;
    ESP_ERROR_CHECK(gpio_config(&gpio_init_struct));        /* 配置GPIO */

    /* 配置LED1引脚 */
    gpio_init_struct.pin_bit_mask = 1ull << LED1_GPIO_PIN;
    ESP_ERROR_CHECK(gpio_config(&gpio_init_struct));        /* 配置GPIO */

    LED0(1);     /* 关闭LED0 */
    LED1(1);     /* 关闭LED1 */
}

void led_probe_scan(void)
{
    /* 普通 GPIO 双灯板无需引脚探测 */
}

#endif  /* BSP_LED_IS_WS2812 */
