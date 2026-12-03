#include "ui_lcd.h"
#include <string.h>
#include "esp_log.h"
#include "led_status.h"

/* 运行时分辨率取自 spilcd 驱动，支持任意 ST7789 面板（menuconfig 可配） */
#define LCD_W   (spilcddev.width)
#define LCD_H   (spilcddev.height)

/* 布局基准为 320x240，其余分辨率按比例缩放（原来写死像素坐标，
 * 换成 240x240/240x320 面板后标题会超出屏幕） */
#define UI_REF_W    320
#define UI_REF_H    240

#define PROC_STEP_MS    150     /* processing 扫描条每步 150ms */
#define PROC_STEPS      12      /* 12 步走完整条（约 1.8s 一轮） */
#define ATTN_STEP_MS    250     /* attention 整条闪烁节拍 */

static const char *TAG = "ui_lcd";

static bool s_ready = false;
static int s_last_state = -1;
static int s_last_step = -1;
static int s_last_link = -1;

static int sx(int v) { return v * (int)LCD_W / UI_REF_W; }   /* 横向按比例缩放 */
static int sy(int v) { return v * (int)LCD_H / UI_REF_H; }   /* 纵向按比例缩放 */

/* 0xRRGGBB -> RGB565，屏驱动内部再做字节序交换（宏保证可用于静态初始化） */
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

typedef struct
{
    const char *title;
    const char *sub;
    uint16_t bg;        /* 背景 */
    uint16_t track;     /* 进度条底槽 */
    uint16_t accent;    /* 强调色：色条/进度 */
    uint16_t title_fg;  /* 标题颜色 */
    uint16_t sub_fg;    /* 副标题颜色 */
} theme_t;

static const theme_t THEME[4] = {
    /* idle */
    { "IDLE",      "waiting for task", RGB565(14, 17, 22), RGB565(38, 42, 48),
      RGB565(110, 120, 132), RGB565(210, 215, 222), RGB565(130, 140, 150) },
    /* processing */
    { "WORKING",   "agent is running", RGB565(8, 24, 32), RGB565(24, 52, 62),
      RGB565(0, 190, 205), RGB565(140, 242, 255), RGB565(120, 190, 200) },
    /* attention */
    { "NEED YOU",  "input required",   RGB565(34, 12, 14), RGB565(70, 28, 32),
      RGB565(230, 60, 60), RGB565(255, 92, 92), RGB565(212, 140, 140) },
    /* done */
    { "DONE",      "task finished",    RGB565(10, 28, 20), RGB565(28, 62, 46),
      RGB565(40, 200, 110), RGB565(92, 240, 150), RGB565(132, 200, 160) },
};

/* 以 size 号字体居中显示（size 即字高，字宽为 size/2） */
static void text_center(uint16_t y, uint8_t size, const char *s, uint16_t color)
{
    int w = (int)strlen(s) * (size / 2);
    int x = (LCD_W - w) / 2;
    if (x < 0)
    {
        x = 0;
    }
    spilcd_show_string((uint16_t)x, y, (uint16_t)(LCD_W - x), size, size, (char *)s, color);
}

/* BLE 连接角标：右上角圆点 + "BLE"，已连接=实心绿点，未连接=空心灰点 */
#define LINK_ON_COLOR   RGB565(40, 200, 110)
#define LINK_OFF_COLOR  RGB565(96, 102, 110)

static void draw_link_badge(uint8_t s, bool up)
{
    const theme_t *t = &THEME[s];
    const uint16_t c = up ? LINK_ON_COLOR : LINK_OFF_COLOR;
    const int x_text = LCD_W - sx(24) - 24;   /* "BLE" 3 字符，16 号字宽 8px；右留 24px 避开边框 */
    const int y_text = sy(13);                /* 16px 字高，完全落在 12..30 的阴影带内 */
    const int cx = x_text - 10 - 6;           /* 点与文字间隔 10px */
    const int cy = y_text + 8;
    const int r = 6;

    /* 先擦掉旧角标（实心点切空心点时内圈残留必须清掉） */
    spilcd_fill((uint16_t)(cx - r - 1), (uint16_t)(cy - r - 1),
                (uint16_t)(cx + r + 1), (uint16_t)(cy + r + 1), t->track);
    spilcd_fill((uint16_t)x_text, (uint16_t)y_text,
                (uint16_t)(x_text + 24), (uint16_t)(y_text + 16), t->track);

    if (up)
    {
        spilcd_fill_circle((uint16_t)cx, (uint16_t)cy, (uint16_t)r, c);
    }
    else
    {
        spilcd_draw_circle((uint16_t)cx, (uint16_t)cy, (uint16_t)r, c);
    }

    /* 角标画在顶部阴影带上，字符背景临时换成该带颜色 */
    spilcd_set_text_bg(t->track);
    spilcd_show_string((uint16_t)x_text, (uint16_t)y_text, 24, 16, 16, "BLE", c);
    spilcd_set_text_bg(t->bg);
}

/* 整屏重绘：仅在状态切换时调用 */
static void draw_full(uint8_t s)
{
    const theme_t *t = &THEME[s];
    /* 小屏（高度 < 200）用 24 号大标题，避免 32 号字被裁掉 */
    const uint8_t title_size = (uint8_t)((int)LCD_H >= 200 ? 32 : 24);

    spilcd_clear(t->bg);
    spilcd_set_text_bg(t->bg);                           /* 字符背景跟随主题，避免白块 */

    spilcd_fill(0, 0, LCD_W, (uint16_t)sy(12), t->accent);              /* 顶部状态色条 */
    spilcd_fill(0, (uint16_t)sy(12), LCD_W, (uint16_t)sy(30), t->track);/* 色条下阴影带（需容纳 16px 角标） */

    text_center((uint16_t)sy(52), title_size, t->title, t->title_fg);   /* 大标题 */
    text_center((uint16_t)sy(104), 16, t->sub, t->sub_fg);              /* 副标题 */

    spilcd_fill((uint16_t)sx(40), (uint16_t)sy(152), (uint16_t)sx(280), (uint16_t)sy(154), t->track);  /* 分隔线 */

    spilcd_fill((uint16_t)sx(40), (uint16_t)sy(196), (uint16_t)sx(280), (uint16_t)sy(210), t->track);  /* 进度条底槽 */
    /* 底部品牌行：12号衬线字在 6px 行宽下太糊，统一升到16号并用主题副标题色，
     * 保证 IDLE/WORKING/NEED YOU/DONE 四个状态下都看得清 */
    text_center((uint16_t)sy(220), 16, "AI_IDE_AGENT_STATUS_DISPLAY", t->sub_fg);
    draw_link_badge(s, led_status_link_up());            /* 右上角 BLE 连接角标 */
}

/* 局部重绘：只刷进度条，避免每帧整屏刷新拖慢 LED 节拍 */
static void draw_bar(uint8_t s, int step)
{
    const theme_t *t = &THEME[s];
    const int x0 = sx(40), y0 = sy(196), w = sx(240);
    int h = sy(14);
    if (h < 6)
    {
        h = 6;      /* 极小分辨率下保证可见 */
    }

    spilcd_fill((uint16_t)x0, (uint16_t)y0, (uint16_t)(x0 + w), (uint16_t)(y0 + h), t->track);  /* 先清底槽 */

    if (s == LED_STATUS_PROCESSING)                     /* 60px 扫描块左右滑动 */
    {
        const int bw = sx(60);
        int x = x0 + step * (w - bw) / (PROC_STEPS - 1);
        spilcd_fill((uint16_t)x, (uint16_t)y0, (uint16_t)(x + bw), (uint16_t)(y0 + h), t->accent);
    }
    else if (s == LED_STATUS_ATTENTION)                 /* 整条闪烁 */
    {
        if (step & 1)
        {
            spilcd_fill((uint16_t)x0, (uint16_t)y0, (uint16_t)(x0 + w), (uint16_t)(y0 + h), t->accent);
        }
    }
    else if (s == LED_STATUS_DONE)                      /* 满格表示完成 */
    {
        spilcd_fill((uint16_t)x0, (uint16_t)y0, (uint16_t)(x0 + w), (uint16_t)(y0 + h), t->accent);
    }
    /* idle：保持空槽 */
}

void ui_lcd_init(void)
{
    if (spilcd_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "LCD init failed, screen disabled");
        s_ready = false;
        return;
    }
    s_ready = true;
    s_last_state = -1;
    s_last_step = -1;
    s_last_link = -1;
    ESP_LOGI(TAG, "LCD ready (%dx%d)", LCD_W, LCD_H);
}

void ui_lcd_render(uint8_t state, uint32_t elapsed_ms)
{
    if (!s_ready)
    {
        return;
    }
    if (state > 3)
    {
        state = 0;
    }

    int step = 0;
    if (state == LED_STATUS_PROCESSING)
    {
        step = (int)((elapsed_ms / PROC_STEP_MS) % PROC_STEPS);
    }
    else if (state == LED_STATUS_ATTENTION)
    {
        step = (int)((elapsed_ms / ATTN_STEP_MS) & 1);
    }

    if ((int)state != s_last_state)
    {
        s_last_state = (int)state;
        s_last_step = -1;
        s_last_link = led_status_link_up() ? 1 : 0;  /* draw_full 已画当前角标 */
        draw_full(state);
    }
    else
    {
        int link = led_status_link_up() ? 1 : 0;
        if (link != s_last_link)                     /* 仅重画角标，不整屏刷新 */
        {
            s_last_link = link;
            draw_link_badge(state, link != 0);
        }
    }
    if (step != s_last_step)
    {
        s_last_step = step;
        draw_bar(state, step);
    }
}
