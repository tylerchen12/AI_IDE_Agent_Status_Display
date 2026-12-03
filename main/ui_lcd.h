#ifndef __UI_LCD_H
#define __UI_LCD_H

#include <stdint.h>
#include "spilcd.h"

/* 屏幕后端选择：=1 时用 SPI ST7789 彩色屏显示状态（与 OLED 二选一） */
#define UI_LCD_ENABLE   BSP_LCD_ENABLE

void ui_lcd_init(void);                                  /* 初始化屏幕与背光 */
void ui_lcd_render(uint8_t state, uint32_t elapsed_ms);  /* 按状态渲染一帧 */

#endif  /* __UI_LCD_H */
