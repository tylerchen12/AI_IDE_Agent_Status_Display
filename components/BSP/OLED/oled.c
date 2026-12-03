#include "oled.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "esp_err.h"
#include "esp_log.h"

#if BSP_OLED_ENABLE

static const char *TAG = "oled";

/* 128x64 = 8 页 x 128 列 帧缓冲；bit=1 表示点亮 */
static uint8_t s_fb[8][128];
static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static bool s_ready = false;

#if BSP_OLED_IS_SH1106
#define COL_OFFSET  2
#else
#define COL_OFFSET  0
#endif

/* 经典 public-domain 5x7 字体，覆盖 ASCII 0x20~0x7E。
 * 每字符 5 列，每列 1 字节，bit0=顶行 … bit6=底行。 */
static const uint8_t FONT5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // space
    {0x00,0x00,0x5F,0x00,0x00}, // !
    {0x00,0x07,0x00,0x07,0x00}, // "
    {0x14,0x7F,0x14,0x7F,0x14}, // #
    {0x24,0x2A,0x7F,0x2A,0x12}, // $
    {0x23,0x13,0x08,0x64,0x62}, // %
    {0x36,0x49,0x55,0x22,0x50}, // &
    {0x00,0x05,0x03,0x00,0x00}, // '
    {0x00,0x1C,0x22,0x41,0x00}, // (
    {0x00,0x41,0x22,0x1C,0x00}, // )
    {0x14,0x08,0x3E,0x08,0x14}, // *
    {0x08,0x08,0x3E,0x08,0x08}, // +
    {0x00,0x50,0x30,0x00,0x00}, // ,
    {0x08,0x08,0x08,0x08,0x08}, // -
    {0x00,0x60,0x60,0x00,0x00}, // .
    {0x20,0x10,0x08,0x04,0x02}, // /
    {0x3E,0x51,0x49,0x45,0x3E}, // 0
    {0x00,0x42,0x7F,0x40,0x00}, // 1
    {0x42,0x61,0x51,0x49,0x46}, // 2
    {0x21,0x41,0x45,0x4B,0x36}, // 3
    {0x18,0x14,0x12,0x7F,0x10}, // 4
    {0x27,0x45,0x45,0x45,0x39}, // 5
    {0x3C,0x4A,0x49,0x49,0x30}, // 6
    {0x01,0x71,0x09,0x05,0x03}, // 7
    {0x36,0x49,0x49,0x49,0x36}, // 8
    {0x06,0x49,0x49,0x29,0x1E}, // 9
    {0x00,0x36,0x36,0x00,0x00}, // :
    {0x00,0x56,0x36,0x00,0x00}, // ;
    {0x08,0x14,0x22,0x41,0x00}, // <
    {0x14,0x14,0x14,0x14,0x14}, // =
    {0x00,0x41,0x22,0x14,0x08}, // >
    {0x02,0x01,0x51,0x09,0x06}, // ?
    {0x32,0x49,0x79,0x41,0x3E}, // @
    {0x7E,0x11,0x11,0x11,0x7E}, // A
    {0x7F,0x49,0x49,0x49,0x36}, // B
    {0x3E,0x41,0x41,0x41,0x22}, // C
    {0x7F,0x41,0x41,0x22,0x1C}, // D
    {0x7F,0x49,0x49,0x49,0x41}, // E
    {0x7F,0x09,0x09,0x09,0x01}, // F
    {0x3E,0x41,0x49,0x49,0x7A}, // G
    {0x7F,0x08,0x08,0x08,0x7F}, // H
    {0x00,0x41,0x7F,0x41,0x00}, // I
    {0x20,0x40,0x41,0x3F,0x01}, // J
    {0x7F,0x08,0x14,0x22,0x41}, // K
    {0x7F,0x40,0x40,0x40,0x40}, // L
    {0x7F,0x02,0x0C,0x02,0x7F}, // M
    {0x7F,0x04,0x08,0x10,0x7F}, // N
    {0x3E,0x41,0x41,0x41,0x3E}, // O
    {0x7F,0x09,0x09,0x09,0x06}, // P
    {0x3E,0x41,0x51,0x21,0x5E}, // Q
    {0x7F,0x09,0x19,0x29,0x46}, // R
    {0x46,0x49,0x49,0x49,0x31}, // S
    {0x01,0x01,0x7F,0x01,0x01}, // T
    {0x3F,0x40,0x40,0x40,0x3F}, // U
    {0x1F,0x20,0x40,0x20,0x1F}, // V
    {0x7F,0x20,0x18,0x20,0x7F}, // W
    {0x63,0x14,0x08,0x14,0x63}, // X
    {0x07,0x08,0x70,0x08,0x07}, // Y
    {0x61,0x51,0x49,0x45,0x43}, // Z
    {0x00,0x7F,0x41,0x41,0x00}, // [
    {0x02,0x04,0x08,0x10,0x20}, // backslash
    {0x00,0x41,0x41,0x7F,0x00}, // ]
    {0x04,0x02,0x01,0x02,0x04}, // ^
    {0x40,0x40,0x40,0x40,0x40}, // _
    {0x00,0x01,0x02,0x04,0x00}, // `
    {0x20,0x54,0x54,0x54,0x78}, // a
    {0x7F,0x48,0x44,0x44,0x38}, // b
    {0x38,0x44,0x44,0x44,0x20}, // c
    {0x38,0x44,0x44,0x48,0x7F}, // d
    {0x38,0x54,0x54,0x54,0x18}, // e
    {0x08,0x7E,0x09,0x01,0x02}, // f
    {0x0C,0x52,0x52,0x52,0x3E}, // g
    {0x7F,0x08,0x04,0x04,0x78}, // h
    {0x00,0x44,0x7D,0x40,0x00}, // i
    {0x20,0x40,0x44,0x3D,0x00}, // j
    {0x7F,0x10,0x28,0x44,0x00}, // k
    {0x00,0x41,0x7F,0x40,0x00}, // l
    {0x7C,0x04,0x18,0x04,0x78}, // m
    {0x7C,0x08,0x04,0x04,0x78}, // n
    {0x38,0x44,0x44,0x44,0x38}, // o
    {0x7C,0x14,0x14,0x14,0x08}, // p
    {0x08,0x14,0x14,0x18,0x7C}, // q
    {0x7C,0x08,0x04,0x04,0x08}, // r
    {0x48,0x54,0x54,0x54,0x20}, // s
    {0x04,0x3F,0x44,0x40,0x20}, // t
    {0x3C,0x40,0x40,0x20,0x7C}, // u
    {0x1C,0x20,0x40,0x20,0x1C}, // v
    {0x3C,0x40,0x30,0x40,0x3C}, // w
    {0x44,0x28,0x10,0x28,0x44}, // x
    {0x0C,0x50,0x50,0x50,0x3C}, // y
    {0x44,0x64,0x54,0x4C,0x44}, // z
    {0x00,0x08,0x36,0x41,0x00}, // {
    {0x00,0x00,0x7F,0x00,0x00}, // |
    {0x00,0x41,0x36,0x08,0x00}, // }
    {0x08,0x04,0x08,0x10,0x08}, // ~
};

static void oled_cmd(uint8_t c)
{
    if (!s_ready)
    {
        return;
    }
    uint8_t d[2] = {0x00, c};
    if (i2c_master_transmit(s_dev, d, sizeof(d), 100) != ESP_OK)
    {
        s_ready = false;    /* 传输失败(未接/拔线/接反)：停用，避免每页都阻塞等超时 */
    }
}

static void oled_init_controller(void)
{
    static const uint8_t seq[] = {
        0xAE,               // display off
        0xD5, 0x80,         // clock divide
        0xA8, 0x3F,         // multiplex ratio = 64
        0xD3, 0x00,         // display offset = 0
        0x40,               // start line = 0
        0x8D, 0x14,         // charge pump on
        0x20, 0x02,         // page addressing mode
        0xA1,               // segment remap (col 128 -> 0)
        0xC8,               // COM scan remapped
        0xDA, 0x12,         // COM pins
        0x81, 0xFF,         // contrast max
        0xD9, 0x1F,         // pre-charge
        0xDB, 0x30,         // VCOMH
        0xA4,               // resume RAM
        0xA6,               // normal (not inverted)
        0xAF,               // display on
    };
    for (unsigned i = 0; i < sizeof(seq); i++)
    {
        oled_cmd(seq[i]);
    }
}

void oled_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = OLED_I2C_PORT,
        .sda_io_num = OLED_SDA_PIN,
        .scl_io_num = OLED_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &s_bus) != ESP_OK)
    {
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDR,
        .scl_speed_hz = OLED_I2C_SPEED_HZ,
    };
    if (i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev) != ESP_OK)
    {
        return;
    }

    /* 探测设备是否真实在线：没接/接反/地址错时直接放弃，不阻塞后续任务 */
    if (i2c_master_probe(s_bus, OLED_I2C_ADDR, 100) != ESP_OK)
    {
        ESP_LOGW(TAG, "no OLED ack @0x%02X, display disabled", OLED_I2C_ADDR);
        return;
    }

    s_ready = true;
    oled_init_controller();
    oled_clear();
    oled_flush();
}

void oled_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

static void set_pixel(int x, int y)
{
    if (x >= 0 && x < 128 && y >= 0 && y < 64)
    {
        s_fb[y >> 3][x] |= (uint8_t)(1 << (y & 7));
    }
}

void oled_pixel(int x, int y) { set_pixel(x, y); }

void oled_fill_rect(int x, int y, int w, int h)
{
    for (int j = 0; j < h; j++)
    {
        for (int i = 0; i < w; i++)
        {
            set_pixel(x + i, y + j);
        }
    }
}

void oled_rect(int x, int y, int w, int h)
{
    for (int i = 0; i < w; i++) { set_pixel(x + i, y); set_pixel(x + i, y + h - 1); }
    for (int j = 0; j < h; j++) { set_pixel(x, y + j); set_pixel(x + w - 1, y + j); }
}

void oled_line(int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, e2;
    for (;;)                                    /* Bresenham */
    {
        set_pixel(x0, y0);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void oled_thick_line(int x0, int y0, int x1, int y1, int th)
{
    if (th < 1) th = 1;
    for (int k = 0; k < th; k++)                /* 垂直叠加增粗 */
    {
        oled_line(x0, y0 + k, x1, y1 + k);
    }
}

void oled_circle(int cx, int cy, int r)
{
    int x = r, y = 0, err = 1 - r;              /* 中点圆算法 */
    while (x >= y)
    {
        set_pixel(cx + x, cy + y); set_pixel(cx + y, cy + x);
        set_pixel(cx - y, cy + x); set_pixel(cx - x, cy + y);
        set_pixel(cx - x, cy - y); set_pixel(cx - y, cy - x);
        set_pixel(cx + y, cy - x); set_pixel(cx + x, cy - y);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

void oled_fill_circle(int cx, int cy, int r)
{
    for (int dy = -r; dy <= r; dy++)
    {
        for (int dx = -r; dx <= r; dx++)
        {
            if (dx * dx + dy * dy <= r * r) set_pixel(cx + dx, cy + dy);
        }
    }
}

void oled_arc(int cx, int cy, int r, int deg0, int deg1)
{
    for (int a = deg0; a <= deg1; a++)
    {
        double rad = a * M_PI / 180.0;
        set_pixel(cx + (int)lround(r * cos(rad)), cy + (int)lround(r * sin(rad)));
    }
}

static void draw_char(uint8_t x_px, uint8_t y_px, char ch, uint8_t scale)
{
    if (ch < 32 || ch > 126)
    {
        ch = '?';
    }
    const uint8_t *g = FONT5x7[ch - 32];
    for (uint8_t col = 0; col < 5; col++)
    {
        uint8_t bits = g[col];
        for (uint8_t row = 0; row < 7; row++)
        {
            if (bits & (1 << row))
            {
                for (uint8_t dx = 0; dx < scale; dx++)
                {
                    for (uint8_t dy = 0; dy < scale; dy++)
                    {
                        set_pixel(x_px + col * scale + dx, y_px + row * scale + dy);
                    }
                }
            }
        }
    }
}

void oled_draw_string(uint8_t x_px, uint8_t y_px, const char *s, uint8_t scale)
{
    if (scale == 0)
    {
        scale = 1;
    }
    uint8_t x = x_px;
    for (const char *p = s; *p; p++)
    {
        draw_char(x, y_px, *p, scale);
        x += 6 * scale;   /* 5 像素 + 1 间隔 */
    }
}

void oled_draw_string_center(uint8_t y_px, const char *s, uint8_t scale)
{
    if (scale == 0)
    {
        scale = 1;
    }
    uint16_t len = (uint16_t)strlen(s);
    uint16_t width = len * 6 * scale;
    uint16_t x = (width < 128) ? ((128 - width) / 2) : 0;
    oled_draw_string((uint8_t)x, y_px, s, scale);
}

void oled_flush(void)
{
    if (!s_ready)
    {
        return;
    }
    for (uint8_t page = 0; page < 8 && s_ready; page++)
    {
        oled_cmd(0xB0 | page);                              // set page
        oled_cmd(0x00 | ((COL_OFFSET) & 0x0F));             // col low
        oled_cmd(0x10 | ((COL_OFFSET >> 4) & 0x0F));        // col high
        uint8_t buf[129];
        buf[0] = 0x40;                                       // 数据模式控制字节
        memcpy(buf + 1, s_fb[page], 128);
        if (i2c_master_transmit(s_dev, buf, sizeof(buf), 100) != ESP_OK)
        {
            s_ready = false;   /* 中途失效：不再刷剩余页，避免每页都阻塞等超时 */
        }
    }
}

#if OLED_BUS_SCAN_ON_BOOT
/* 常见 S3 板 OLED 接线组合（两种极性都试），只探 SSD1306/SH1106 常用的 0x3C/0x3D */
void oled_bus_scan(void)
{
    static const struct { int sda, scl; } cand[] = {
        { 8,  9}, { 9,  8}, {17, 18}, {18, 17}, {41, 42}, {42, 41},
        { 1,  2}, { 2,  1}, {47, 48}, {48, 47}, { 4,  5}, { 5,  4},
        {15, 16}, {16, 15}, { 6,  7}, { 7,  6}, {21, 14}, {14, 21},
        {39, 40}, {40, 39},
    };
    static const uint8_t addrs[] = { OLED_I2C_ADDR, 0x3D };
    int hits = 0;

    ESP_LOGW(TAG, "I2C 扫描开始（仅探 0x3C/0x3D）");
    for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]); i++)
    {
        i2c_master_bus_handle_t bus = NULL;
        i2c_master_bus_config_t cfg = {
            .i2c_port    = OLED_I2C_PORT,
            .sda_io_num  = cand[i].sda,
            .scl_io_num  = cand[i].scl,
            .clk_source  = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        if (i2c_new_master_bus(&cfg, &bus) != ESP_OK)
        {
            continue;   /* 引脚不可用（被占用/非法），跳过 */
        }
        for (unsigned k = 0; k < sizeof(addrs) / sizeof(addrs[0]); k++)
        {
            if (i2c_master_probe(bus, addrs[k], 20) == ESP_OK)
            {
                ESP_LOGW(TAG, "★ 命中: SDA=%d SCL=%d ADDR=0x%02X",
                         cand[i].sda, cand[i].scl, addrs[k]);
                hits++;
            }
        }
        i2c_del_master_bus(bus);
    }
    ESP_LOGW(TAG, "I2C 扫描结束，命中 %d 处", hits);
}
#else
void oled_bus_scan(void)
{
    /* 诊断开关关闭时为空实现 */
}
#endif  /* OLED_BUS_SCAN_ON_BOOT */

#else  /* !BSP_OLED_ENABLE */

void oled_bus_scan(void)
{
    /* 屏幕功能已禁用 */
}

#endif  /* BSP_OLED_ENABLE */
