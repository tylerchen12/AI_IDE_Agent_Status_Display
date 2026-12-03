#ifndef __LED_H
#define __LED_H

#include "sdkconfig.h"
#include "driver/gpio.h"
#include <stdint.h>

/* =========================================================================
 * LED 硬件通过 menuconfig 的 "Status LED" 菜单配置：
 *   STATUS_LED_LED_GPIO_DUAL  双单色灯（LED0/LED1，极性可配）
 *   STATUS_LED_LED_WS2812     单颗 WS2812 RGB 灯（RMT 驱动）
 * 上层状态机不感知差异。
 * ========================================================================= */
#if defined(CONFIG_STATUS_LED_LED_WS2812)
#define BSP_LED_IS_WS2812   1
#else
#define BSP_LED_IS_WS2812   0
#endif

/* 换板诊断开关：=1 时上电依次在常见 S3 板载 RGB 引脚上闪烁，
 * 用“闪几下”的计数来定位真实数据脚；定位完改回 0 */
#ifndef LED_PROBE_ON_BOOT
#define LED_PROBE_ON_BOOT   0
#endif

#if BSP_LED_IS_WS2812

#define WS2812_GPIO_PIN     ((gpio_num_t)CONFIG_STATUS_LED_WS2812_GPIO)

void led_init(void);                            /* 初始化 RMT + WS2812 */
void led_set_rgb(uint8_t r, uint8_t g, uint8_t b); /* 设置颜色(0~255)并刷新 */
void led_clear(void);                           /* 熄灭(0,0,0) */

#else  /* 普通 GPIO 双灯 */

/* 引脚定义（menuconfig 可配，默认 43/44） */
#define LED0_GPIO_PIN    ((gpio_num_t)CONFIG_STATUS_LED_LED0_GPIO)
#define LED1_GPIO_PIN    ((gpio_num_t)CONFIG_STATUS_LED_LED1_GPIO)

/* 逻辑值：1=灭，0=亮；高电平熄灭或低电平熄灭由 ACTIVE_LOW 决定 */
#if defined(CONFIG_STATUS_LED_LED_ACTIVE_LOW)
#define LED_OFF_LEVEL    1
#else
#define LED_OFF_LEVEL    0
#endif

/* LED端口定义（参数加括号防止三目表达式展开错误） */
#define LED0(x)          gpio_set_level(LED0_GPIO_PIN, (x) ? LED_OFF_LEVEL : !LED_OFF_LEVEL)
#define LED1(x)          gpio_set_level(LED1_GPIO_PIN, (x) ? LED_OFF_LEVEL : !LED_OFF_LEVEL)

/* LED取反定义 */
#define LED0_TOGGLE()    do { gpio_set_level(LED0_GPIO_PIN, !gpio_get_level(LED0_GPIO_PIN)); } while(0)
#define LED1_TOGGLE()    do { gpio_set_level(LED1_GPIO_PIN, !gpio_get_level(LED1_GPIO_PIN)); } while(0)

void led_init(void);     /* 初始化LED */

#endif  /* BSP_LED_IS_WS2812 */

void led_probe_scan(void);      /* 换板引脚探测：仅 LED_PROBE_ON_BOOT=1 时实际工作 */

#endif  /* __LED_H */
