#include "led_status.h"
#include <stdatomic.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "led.h"
#include "oled.h"
#include "ui_lcd.h"
#if CONFIG_STATUS_LED_AUDIO_ENABLE
#include "es8311_audio.h"
#endif

/* 当前状态（BLE写入回调与LED任务跨任务共享，使用原子变量） */
static atomic_uint_fast8_t s_state = LED_STATUS_IDLE;

/* BLE 中心连接状态（GAP 回调写入，渲染任务读取） */
static atomic_bool s_link_up = false;

void led_status_set(uint8_t state)
{
    if (state > LED_STATUS_DONE)
    {
        return;
    }

    /* 只有状态真正跃迁才触发播报，bridge 重连后补发的同值状态不重播 */
    uint8_t prev = (uint8_t)atomic_exchange(&s_state, state);
    if (prev == state)
    {
        return;
    }

#if CONFIG_STATUS_LED_AUDIO_ENABLE
    if (state == LED_STATUS_PROCESSING)
    {
        audio_prompt_play(AUDIO_PROMPT_PROCESSING);
    }
    else if (state == LED_STATUS_ATTENTION)
    {
        audio_prompt_play(AUDIO_PROMPT_ATTENTION);
    }
    else if (state == LED_STATUS_DONE)
    {
        audio_prompt_play(AUDIO_PROMPT_DONE);
    }
#endif
}

uint8_t led_status_get(void)
{
    return (uint8_t)atomic_load(&s_state);
}

void led_status_set_link(bool up)
{
    atomic_store(&s_link_up, up);
}

bool led_status_link_up(void)
{
    return atomic_load(&s_link_up);
}

/* ===== 屏幕每态配置：上半部画图标，下半部显示下面自定义文字 ===== */
#if BSP_OLED_ENABLE
/* processing 动画节流：整屏 I2C 刷新约 25ms，逐周期刷会挤占一半总线并拖慢 LED */
#define OLED_FRAME_MS   150     /* 每 150ms 一步 */
#define OLED_FRAMES     12      /* 每步 30°，1.8s 转一圈 */

static const char *OLED_LABEL[4] = {
    "IDLE",        /* 0 idle       😀 笑脸  */
    "WORKING",     /* 1 processing 🏃 旋转 spinner */
    "NEED YOU",    /* 2 attention  👨‍🔧 扳手   */
    "DONE",        /* 3 done       👌 对勾   */
};

/* 按状态绘制单色图标（cx,cy 为中心），processing 带旋转动画 */
static void draw_state_icon(uint8_t s, int cx, int cy, uint32_t elapsed)
{
    switch (s)
    {
        case LED_STATUS_IDLE:            /* 😀 笑脸：圆脸+双眼+微笑 */
            oled_circle(cx, cy, 17);
            oled_circle(cx, cy, 16);
            oled_fill_rect(cx - 8, cy - 6, 3, 5);
            oled_fill_rect(cx + 6, cy - 6, 3, 5);
            for (int dx = -9; dx <= 9; dx++)
            {
                int my = cy + 4 + (dx * dx) / 11;
                oled_pixel(cx + dx, my);
                oled_pixel(cx + dx, my + 1);
            }
            break;

        case LED_STATUS_PROCESSING:      /* 🏃 忙碌：带缺口环 + 旋转头 */
            oled_arc(cx, cy, 14, 20, 320);
            oled_arc(cx, cy, 13, 20, 320);
            {
                int frame = (int)(elapsed / OLED_FRAME_MS) % OLED_FRAMES;
                double rad = (double)(frame * (360 / OLED_FRAMES)) * M_PI / 180.0;
                int hx = cx + (int)lround(13.5 * cos(rad));
                int hy = cy + (int)lround(13.5 * sin(rad));
                oled_fill_circle(hx, hy, 3);
            }
            break;

        case LED_STATUS_ATTENTION:       /* 👨‍🔧 需介入：扳手(手柄+开口环) */
            oled_thick_line(cx - 10, cy + 12, cx + 3, cy - 1, 4);
            oled_circle(cx + 8, cy - 6, 6);
            oled_circle(cx + 8, cy - 6, 5);
            break;

        case LED_STATUS_DONE:            /* 👌 完成：大号对勾 */
            oled_thick_line(cx - 11, cy + 1, cx - 3, cy + 10, 3);
            oled_thick_line(cx - 3, cy + 10, cx + 12, cy - 11, 3);
            break;

        default:
            break;
    }
}

static char s_last_l1[20] = {0};
static int s_last_sig = -1;

/* 状态 -> 屏幕内容；图标/文字无变化时不落屏，避免每 50ms 刷 I2C */
static void status_display_render(uint8_t s, uint32_t elapsed)
{
    if (s > 3)
    {
        s = 0;
    }
    const char *l1 = OLED_LABEL[s];
    bool link = led_status_link_up();
    /* processing 的旋转头按帧推进，用帧号做签名；其余仅按状态。
     * 最低位携带连接状态：断连/重连时强制重绘右上角角标 */
    int sig = (s == LED_STATUS_PROCESSING)
                  ? (int)(1000 + (elapsed / OLED_FRAME_MS) % OLED_FRAMES)
                  : (int)(s * 10);
    sig = sig * 2 + (link ? 1 : 0);
    if (sig == s_last_sig && strcmp(l1, s_last_l1) == 0)
    {
        return;
    }
    s_last_sig = sig;
    strncpy(s_last_l1, l1, sizeof(s_last_l1) - 1);
    s_last_l1[sizeof(s_last_l1) - 1] = 0;

    oled_clear();
    draw_state_icon(s, 64, 24, elapsed);   /* 上半部图标 */
    oled_draw_string_center(50, l1, 1);    /* 底部文字 */
    /* 右上角连接角标：实心点=已连接，空心点=未连接 */
    oled_draw_string(102, 0, "BT", 1);
    if (link)
    {
        oled_fill_circle(121, 4, 2);
    }
    else
    {
        oled_circle(121, 4, 2);
    }
    oled_flush();
}
#endif

#if BSP_LED_IS_WS2812

/* 三角波亮度 0~255，周期 period(ms)，用于呼吸灯效果 */
static uint8_t breath(uint32_t t, uint32_t period)
{
    uint32_t half = period / 2;
    uint32_t p = t % period;
    uint32_t x = (p < half) ? p : (period - p);   /* 0..half 的三角 */
    return (uint8_t)(x * 255 / half);
}

/**
 * @brief       LED状态机任务（WS2812 单颗 RGB，按状态显示不同颜色）
 * @note        idle=灭 processing=青色呼吸 attention=红色快闪 done=绿色慢闪
 */
static void led_status_task(void *arg)
{
    uint8_t last = 0xFF;
    uint32_t elapsed = 0;       /* 当前状态已持续时长(ms)，取单调时钟实测值 */
    uint32_t next_toggle = 0;   /* 下一次翻转相位的时刻 */
    bool phase = false;
    int64_t t0 = esp_timer_get_time();
    TickType_t wake = xTaskGetTickCount();

    for (;;)
    {
        uint8_t s = led_status_get();

        if (s != last)              /* 状态切换：先熄灭并重置计时 */
        {
            last = s;
            t0 = esp_timer_get_time();
            elapsed = 0;
            next_toggle = 0;
            phase = false;
            led_clear();
        }

        switch (s)
        {
            case LED_STATUS_PROCESSING:   /* 青色呼吸 ~1.2s */
                {
                    uint8_t b = breath(elapsed, 1200);
                    led_set_rgb(0, b, b);
                }
                break;

            case LED_STATUS_ATTENTION:    /* 红色快闪 150ms */
                if (elapsed >= next_toggle)   /* 按时刻而非整除：周期抖动不漏拍 */
                {
                    phase = !phase;
                    next_toggle = elapsed + 150;
                }
                led_set_rgb(phase ? 200 : 0, 0, 0);
                break;

            case LED_STATUS_DONE:         /* 绿色慢闪 1000ms */
                if (elapsed >= next_toggle)
                {
                    phase = !phase;
                    next_toggle = elapsed + 1000;
                }
                led_set_rgb(0, phase ? 180 : 0, 0);
                break;

            default:                      /* idle：熄灭 */
                led_clear();
                break;
        }

#if BSP_OLED_ENABLE
        status_display_render(s, elapsed);
#elif UI_LCD_ENABLE
        ui_lcd_render(s, elapsed);
#endif
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(50));
        elapsed = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    }
}

#else  /* 普通 GPIO 双灯 */

/**
 * @brief       LED状态机任务：50ms轮询，按状态驱动闪烁模式
 * @note        板载LED为低电平点亮：LED0(0)=亮，LED0(1)=灭
 */
static void led_status_task(void *arg)
{
    uint8_t last = 0xFF;        /* 上次状态，用于检测切换 */
    uint32_t elapsed = 0;       /* 当前状态已持续时长(ms)，取单调时钟实测值 */
    uint32_t next_toggle = 0;   /* 下一次翻转相位的时刻 */
    bool phase = false;         /* 闪烁相位 */
    int64_t t0 = esp_timer_get_time();
    TickType_t wake = xTaskGetTickCount();

    for (;;)
    {
        uint8_t s = led_status_get();

        if (s != last)          /* 状态切换：重置相位并熄灯 */
        {
            last = s;
            t0 = esp_timer_get_time();
            elapsed = 0;
            next_toggle = 0;
            phase = false;
            LED0(1);
            LED1(1);
        }

        switch (s)
        {
            case LED_STATUS_PROCESSING:     /* 交替闪烁，300ms切换 */
                if (elapsed >= next_toggle) /* 按时刻而非整除：周期抖动不漏拍 */
                {
                    phase = !phase;
                    next_toggle = elapsed + 300;
                    LED0(phase ? 0 : 1);
                    LED1(phase ? 1 : 0);
                }
                break;

            case LED_STATUS_ATTENTION:      /* 同步快闪，150ms切换 */
                if (elapsed >= next_toggle)
                {
                    phase = !phase;
                    next_toggle = elapsed + 150;
                    LED0(phase ? 0 : 1);
                    LED1(phase ? 0 : 1);
                }
                break;

            case LED_STATUS_DONE:           /* LED0慢闪1000ms，LED1灭 */
                LED1(1);
                if (elapsed >= next_toggle)
                {
                    phase = !phase;
                    next_toggle = elapsed + 1000;
                    LED0(phase ? 0 : 1);
                }
                break;

            default:                        /* idle：两灯全灭 */
                LED0(1);
                LED1(1);
                break;
        }

#if BSP_OLED_ENABLE
        status_display_render(s, elapsed);
#elif UI_LCD_ENABLE
        ui_lcd_render(s, elapsed);
#endif
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(50));
        elapsed = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    }
}

#endif  /* BSP_LED_IS_WS2812 */

void led_status_start(void)
{
#if BSP_OLED_ENABLE
    oled_init();
#endif
#if UI_LCD_ENABLE
    ui_lcd_init();
#endif
    /* 栈需容纳浮点绘制 + I2C 驱动调用链，4KB 留足余量 */
    xTaskCreate(led_status_task, "led_status", 4096, NULL, 5, NULL);
}
