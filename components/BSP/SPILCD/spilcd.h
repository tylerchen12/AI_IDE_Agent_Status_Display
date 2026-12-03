#ifndef __SPILCD_H
#define __SPILCD_H

#include "sdkconfig.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "esp_log.h"
#include "esp_lcd_panel_st7789.h"
#include "math.h"

/* =========================================================================
 * SPI ST7789 LCD
 * 是否启用、分辨率、方向、背光方式均由 menuconfig 的 "Status LED" 菜单配置：
 *   STATUS_LED_DISPLAY_LCD / STATUS_LED_LCD_*
 * ========================================================================= */
#if defined(CONFIG_STATUS_LED_DISPLAY_LCD)
#define BSP_LCD_ENABLE      1
#define LCD_DC_PIN          ((gpio_num_t)CONFIG_STATUS_LED_LCD_DC_GPIO)
#define LCD_CS_PIN          ((gpio_num_t)CONFIG_STATUS_LED_LCD_CS_GPIO)
#define LCD_SCLK_PIN        ((gpio_num_t)CONFIG_STATUS_LED_LCD_SCLK_GPIO)
#define LCD_MOSI_PIN        ((gpio_num_t)CONFIG_STATUS_LED_LCD_MOSI_GPIO)
#if defined(CONFIG_STATUS_LED_LCD_INVERT)
#define LCD_INVERT_COLOR    1
#else
#define LCD_INVERT_COLOR    0
#endif
#if defined(CONFIG_STATUS_LED_LCD_SWAP_XY)
#define LCD_SWAP_XY         1
#else
#define LCD_SWAP_XY         0
#endif
#if defined(CONFIG_STATUS_LED_LCD_MIRROR_X)
#define LCD_MIRROR_X        1
#else
#define LCD_MIRROR_X        0
#endif
#define LCD_GAP_X           CONFIG_STATUS_LED_LCD_GAP_X
#define LCD_GAP_Y           CONFIG_STATUS_LED_LCD_GAP_Y
#else
#define BSP_LCD_ENABLE      0
#define LCD_DC_PIN          GPIO_NUM_3
#define LCD_CS_PIN          GPIO_NUM_2
#define LCD_SCLK_PIN        GPIO_NUM_21
#define LCD_MOSI_PIN        GPIO_NUM_47
#define LCD_INVERT_COLOR    1
#define LCD_SWAP_XY         1
#define LCD_MIRROR_X        1
#define LCD_GAP_X           0
#define LCD_GAP_Y           0
#endif

#define LCD_RST_PIN         GPIO_NUM_NC
#define LCD_RST_IO          -1

/* 背光控制：XL9555 IO 扩展 / 直连 GPIO / 不控制（常亮） */
#if defined(CONFIG_STATUS_LED_LCD_BL_EXPANDER)
#include "xl9555.h"
#define LCD_PWR(x)          do { (x) ? xl9555_pin_write(BACKLIGHT_IO, 1) : \
                                 xl9555_pin_write(BACKLIGHT_IO, 0); } while(0)
#elif defined(CONFIG_STATUS_LED_LCD_BL_GPIO)
#define LCD_BL_GPIO_NUM     ((gpio_num_t)CONFIG_STATUS_LED_LCD_BL_GPIO_NUM)
#define LCD_PWR(x)          do { gpio_set_level(LCD_BL_GPIO_NUM, (x) ? 1 : 0); } while(0)
#else
#define LCD_PWR(x)          do { (void)(x); } while(0)
#endif

#define LCD_HOST            SPI2_HOST

/* 常用颜色值 */
#define WHITE               0xFFFF      /* 白色 */
#define BLACK               0x0000      /* 黑色 */
#define RED                 0xF800      /* 红色 */
#define GREEN               0x07E0      /* 绿色 */
#define BLUE                0x001F      /* 蓝色 */ 
#define MAGENTA             0XF81F      /* 洋红色 */
#define YELLOW              0XFFE0      /* 黄色 */
#define CYAN                0X07FF      /* 蓝绿色 */

/* 非常用颜色 */
#define BROWN               0XBC40      /* 棕色 */
#define BRRED               0XFC07      /* 棕红色 */
#define GRAY                0X8430      /* 灰色 */ 
#define DARKBLUE            0X01CF      /* 深蓝色 */
#define LIGHTBLUE           0X7D7C      /* 浅蓝色 */ 
#define GRAYBLUE            0X5458      /* 灰蓝色 */ 
#define LIGHTGREEN          0X841F      /* 浅绿色 */  
#define LGRAY               0XC618      /* 浅灰色(PANNEL),窗体背景色 */ 
#define LGRAYBLUE           0XA651      /* 浅灰蓝色(中间层颜色) */ 
#define LBBLUE              0X2B12      /* 浅棕蓝色(选择条目的反色) */ 

typedef struct  
{
    uint32_t pwidth;    /* 临时设定值（宽度） */
    uint32_t pheight;   /* 临时设定值（高度） */
    uint8_t  dir;       /* 屏幕方向 */
    uint16_t width;     /* 宽度 */
    uint16_t height;    /* 高度 */
} _spilcd_dev; 

extern _spilcd_dev spilcddev;;
extern esp_lcd_panel_handle_t panel_handle;

/* 函数声明 */
esp_err_t spilcd_init(void);                /* spilcd初始化 */
void spilcd_set_text_bg(uint16_t color);    /* 设置字符背景色（需与屏背景一致） */
void spilcd_display_dir(uint8_t dir);       /* 设置屏幕方向 */
void spilcd_clear(uint16_t color);          /* 清屏 */
void spilcd_fill(uint16_t sx, uint16_t sy, uint16_t ex, uint16_t ey, uint16_t color);           /* 在指定区域内填充单个颜色 */
void spilcd_draw_point(uint16_t x, uint16_t y, uint16_t color);                                 /* 绘画一个像素点 */
void spilcd_draw_line(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color);      /* 画线函数(直线、斜线) */
void spilcd_draw_hline(uint16_t x, uint16_t y, uint16_t len, uint16_t color);                   /* 画水平线 */
void spilcd_draw_rectangle(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,uint16_t color);  /* 画一个矩形 */
void spilcd_draw_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color);                  /* 画一个空心圆 */
void spilcd_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color);                  /* 画一个实心圆 */
void spilcd_show_char(uint16_t x, uint16_t y, uint8_t chr, uint8_t size, uint8_t mode, uint16_t color);                     /* 在指定位置显示一个字符 */
void spilcd_show_num(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint16_t color);                      /* 显示len个数字 */
void spilcd_show_xnum(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint8_t mode, uint16_t color);       /* 扩展显示len个数字(高位是0也显示) */
void spilcd_show_string(uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint8_t size, char *p, uint16_t color);    /* 显示字符串 */



#endif
