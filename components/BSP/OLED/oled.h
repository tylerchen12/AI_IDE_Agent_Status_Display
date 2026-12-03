#ifndef __OLED_H
#define __OLED_H

#include "sdkconfig.h"
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"

/* =========================================================================
 * I2C OLED (SSD1306 / SH1106, 128x64)
 * 是否启用及引脚由 menuconfig 的 "Status LED" 菜单配置：
 *   STATUS_LED_DISPLAY_OLED / STATUS_LED_OLED_* 
 * ========================================================================= */
#if defined(CONFIG_STATUS_LED_DISPLAY_OLED)
#define BSP_OLED_ENABLE      1
#define OLED_SDA_PIN         ((gpio_num_t)CONFIG_STATUS_LED_OLED_SDA_GPIO)
#define OLED_SCL_PIN         ((gpio_num_t)CONFIG_STATUS_LED_OLED_SCL_GPIO)
#define OLED_I2C_ADDR        CONFIG_STATUS_LED_OLED_ADDR
#if defined(CONFIG_STATUS_LED_OLED_SH1106)
#define BSP_OLED_IS_SH1106   1
#else
#define BSP_OLED_IS_SH1106   0
#endif
#else
#define BSP_OLED_ENABLE      0
#define OLED_SDA_PIN         GPIO_NUM_8
#define OLED_SCL_PIN         GPIO_NUM_9
#define OLED_I2C_ADDR        0x3C
#define BSP_OLED_IS_SH1106   0
#endif

/* 诊断开关：=1 时上电扫描常见 I2C 引脚组合与 OLED 地址，
 * 结果打印到串口，用于定位屏幕接线；定位完改回 0 */
#ifndef OLED_BUS_SCAN_ON_BOOT
#define OLED_BUS_SCAN_ON_BOOT  0
#endif

#define OLED_I2C_PORT        I2C_NUM_0
#define OLED_I2C_SPEED_HZ    400000

/* 对外接口 */
void oled_init(void);                                      /* 初始化 I2C + 屏 */
void oled_bus_scan(void);                                  /* 诊断：扫描常见 I2C 引脚组合 */
void oled_clear(void);                                     /* 清空帧缓冲(不落屏) */
void oled_draw_string(uint8_t x_px, uint8_t y_px, const char *s, uint8_t scale);
void oled_draw_string_center(uint8_t y_px, const char *s, uint8_t scale);
void oled_flush(void);                                     /* 帧缓冲刷到屏 */

/* 图元原语(供上层绘制表情/状态图标) */
void oled_pixel(int x, int y);
void oled_fill_rect(int x, int y, int w, int h);
void oled_rect(int x, int y, int w, int h);
void oled_line(int x0, int y0, int x1, int y1);
void oled_thick_line(int x0, int y0, int x1, int y1, int th);
void oled_circle(int cx, int cy, int r);
void oled_fill_circle(int cx, int cy, int r);
void oled_arc(int cx, int cy, int r, int deg0, int deg1);

#endif  /* __OLED_H */
