#include "spilcd.h"
#include "spilcdfont.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"

#define LCD_FLUSH_TIMEOUT_MS   200      /* 单次刷屏等待上限，避免回调丢失时死等 */

DRAM_ATTR volatile uint8_t refresh_done_flag = 0;   /* 由刷屏完成回调(ISR)置位，主任务轮询判断 */
esp_lcd_panel_handle_t panel_handle = NULL;
_spilcd_dev spilcddev;

static uint16_t s_text_bg = 0xFFFF;     /* 字符背景色（已转好字节序），默认白 */

/* 复用的 DMA 绘制缓冲。LCD 只在状态渲染任务里串行绘制，用一块 40 行宽的
 * 常驻缓冲替代每次绘制都 heap_caps_malloc/free：进度条 150ms 一帧，一帧
 * 有几十次分配，7×24 长时间运行容易把 DMA 内存池打碎，也省掉分配失败时
 * 整帧跳过导致的闪烁。
 * 前提：所有 spilcd_* 绘制调用来自同一任务（led_status 渲染），不可并发。 */
#define SPILCD_DMA_ROWS 40
static uint16_t *s_dma_buf = NULL;
static size_t s_dma_pixels = 0;

/* 取共享缓冲：容量不足返回 NULL（调用方跳过本次绘制，不崩溃） */
static uint16_t *lcd_dma_get(size_t pixels)
{
    if (s_dma_buf == NULL || s_dma_pixels < pixels)
    {
        return NULL;
    }
    return s_dma_buf;
}

/* 设置字符背景色：需与屏背景一致，否则每个字符会带一个色块 */
void spilcd_set_text_bg(uint16_t color)
{
    s_text_bg = (uint16_t)(((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8));
}
/* LCD 的宽和高（menuconfig 可配，默认 320x240 横屏） */
#if defined(CONFIG_STATUS_LED_LCD_H_RES)
uint16_t spilcd_width  = CONFIG_STATUS_LED_LCD_H_RES;
uint16_t spilcd_height = CONFIG_STATUS_LED_LCD_V_RES;
#else
uint16_t spilcd_width  = 320;
uint16_t spilcd_height = 240;
#endif

static bool notify_lcd_flush_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    refresh_done_flag = 1;
    return false;
}

/**
 * @brief       等待当前刷屏事务完成
 * @note        微秒级轮询：vTaskDelay(1) 在 100Hz tick 下要白等 10ms，逐字符
 *              绘制一屏会拖到几百毫秒；DMA 传输本身只有几十微秒到几毫秒。
 *              超时按真实时间计算（原实现按 tick 计数，实际是 2s）。
 * @retval      true=完成 false=超时
 */
static bool lcd_wait_flush(void)
{
    int64_t t0 = esp_timer_get_time();

    while (refresh_done_flag == 0)
    {
        if (esp_timer_get_time() - t0 > (int64_t)LCD_FLUSH_TIMEOUT_MS * 1000)
        {
            return false;       /* 回调丢失：继续渲染，避免任务永久卡住 */
        }
        esp_rom_delay_us(50);
    }
    return true;
}

/**
 * @brief       spilcd初始化
 * @param       无
 * @retval      ESP_OK:初始化成功
 */
esp_err_t spilcd_init(void)
{
    // LCD_RST(0);
    // vTaskDelay(pdMS_TO_TICKS(100));
    // LCD_RST(1);
    // vTaskDelay(pdMS_TO_TICKS(100));

    /* SPI 总线：本工程不用 SD 卡，LCD 独占总线，MISO 不接 */
    spi_bus_config_t buscfg = {
        .sclk_io_num     = LCD_SCLK_PIN,
        .mosi_io_num     = LCD_MOSI_PIN,
        .miso_io_num     = -1,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = spilcd_width * spilcd_height * sizeof(uint16_t),
    };
    esp_err_t bus_ret = spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (bus_ret != ESP_OK && bus_ret != ESP_ERR_INVALID_STATE)
    {
        ESP_LOGE("spilcd", "SPI bus init failed: %s", esp_err_to_name(bus_ret));
        return bus_ret;
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;     /* LCD IO设备句柄 */
    /* spi配置 */
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num         = LCD_DC_PIN,          /* DC IO */
        .cs_gpio_num         = LCD_CS_PIN,          /* CS IO */
        .pclk_hz             = 60 * 1000 * 1000,    /* PCLK为60MHz */
        .lcd_cmd_bits        = 8,                   /* 命令位宽 */
        .lcd_param_bits      = 8,                   /* LCD参数位宽 */
        .spi_mode            = 0,                   /* SPI模式 */
        .trans_queue_depth   = 7,                   /* 传输队列 */
    };
    /* 将LCD设备挂载至SPI总线上
     * 注意：这里不能用 ESP_ERROR_CHECK —— 屏未接/接线错误时应只禁用屏幕，
     * 而不是 abort 掉整个固件（那样 LED 与 BLE 也一起不可用）。 */
    esp_err_t ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle);
    if (ret != ESP_OK)
    {
        ESP_LOGE("spilcd", "panel io init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    spilcddev.pheight = spilcd_height;  /* 高度 */
    spilcddev.pwidth  = spilcd_width;   /* 宽度 */

    /* LCD设备配置 */
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST_PIN,                  /* RTS IO */
        .rgb_ele_order  = COLOR_RGB_ELEMENT_ORDER_RGB,  /* RGB颜色格式 */
        .bits_per_pixel = 16,                           /* 颜色深度 */
        .data_endian    = LCD_RGB_DATA_ENDIAN_BIG,      /* 大端顺序 */
    };
    /* 为ST7789创建LCD面板句柄，并指定SPI IO设备句柄 */
    ret = esp_lcd_new_panel_st7789(io_handle, &panel_config, &panel_handle);
    /* 复位LCD */
    if (ret == ESP_OK) ret = esp_lcd_panel_reset(panel_handle);
    /* 反显（部分屏需要） */
    if (ret == ESP_OK) ret = esp_lcd_panel_invert_color(panel_handle, LCD_INVERT_COLOR);
    /* 初始化LCD句柄 */
    if (ret == ESP_OK) ret = esp_lcd_panel_init(panel_handle);
    /* 打开屏幕 */
    if (ret == ESP_OK) ret = esp_lcd_panel_disp_on_off(panel_handle, true);

    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = notify_lcd_flush_ready,
    };
    /* 注册屏幕刷新完成回调函数 */
    if (ret == ESP_OK) ret = esp_lcd_panel_io_register_event_callbacks(io_handle, &cbs, NULL);
    if (ret != ESP_OK)
    {
        ESP_LOGE("spilcd", "panel init failed: %s（检查 DC/CS/SCLK/MOSI 与供电）", esp_err_to_name(ret));
        return ret;
    }

    spilcd_display_dir(1);      /* 横屏显示 */

    /* 一次性申请绘制缓冲（宽度 × 40 行），之后所有绘制复用，不再动态分配 */
    s_dma_pixels = (size_t)spilcddev.width * SPILCD_DMA_ROWS;
    s_dma_buf = heap_caps_malloc(s_dma_pixels * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (s_dma_buf == NULL)
    {
        ESP_LOGE("spilcd", "draw buffer alloc failed (%u bytes), screen output disabled",
                 (unsigned)(s_dma_pixels * sizeof(uint16_t)));
    }

    /* 背光：XL9555 / 直连 GPIO / 不控制（常亮） */
#if defined(CONFIG_STATUS_LED_LCD_BL_EXPANDER)
    if (xl9555_init() == ESP_OK)
    {
        LCD_PWR(1);
    }
    else
    {
        ESP_LOGW("spilcd", "背光不可用：XL9555 未就绪");
    }
#elif defined(CONFIG_STATUS_LED_LCD_BL_GPIO)
    esp_err_t bl_ret = gpio_set_direction(LCD_BL_GPIO_NUM, GPIO_MODE_OUTPUT);
    if (bl_ret == ESP_OK)
    {
        LCD_PWR(1);
    }
    else
    {
        ESP_LOGW("spilcd", "背光 GPIO 初始化失败: %s", esp_err_to_name(bl_ret));
    }
#endif

    spilcd_clear(BLACK);        /* 清屏 */
    return ESP_OK;
}

/**
 * @brief       设置屏幕方向
 * @param       dir: 0为竖屏，1为横屏
 * @retval      无
 */
void spilcd_display_dir(uint8_t dir)
{
    spilcddev.dir = dir;

    if (spilcddev.dir == 0)         /* 竖屏 */
    {
        spilcddev.width = spilcddev.pheight;
        spilcddev.height = spilcddev.pwidth;
        esp_lcd_panel_swap_xy(panel_handle, false);
        esp_lcd_panel_mirror(panel_handle, false, false);
        esp_lcd_panel_set_gap(panel_handle, 0, LCD_GAP_Y);
    }
    else if (spilcddev.dir == 1)    /* 横屏 */
    {
        spilcddev.width = spilcddev.pwidth;
        spilcddev.height = spilcddev.pheight;
        esp_lcd_panel_swap_xy(panel_handle, LCD_SWAP_XY ? true : false);
        esp_lcd_panel_mirror(panel_handle, LCD_MIRROR_X ? true : false, false);
        esp_lcd_panel_set_gap(panel_handle, LCD_GAP_X, 0);
    }
}

/**
 * @brief       清屏
 * @param       color: 颜色值
 * @retval      无
 */
void spilcd_clear(uint16_t color)
{
    if (panel_handle == NULL)
    {
        return;     /* 屏未初始化成功：静默跳过，不影响 LED/BLE */
    }

    /* 以40行作为缓冲,提高速率 */
    uint16_t *buffer = lcd_dma_get((size_t)spilcddev.width * SPILCD_DMA_ROWS);
    uint16_t color_tmp = ((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8);   /* 需要转换一下颜色值 */
    if (NULL == buffer)
    {
        return;
    }

    for (uint32_t i = 0; i < spilcddev.width * SPILCD_DMA_ROWS; i++)
    {
        buffer[i] = color_tmp;
    }

    /* 每块传输前清零、传输完成后才进入下一块：
     * 多块共用同一个 buffer，必须等 DMA 读完才能复用/释放。
     * 原来只在循环前清一次、只等第一块回调，后几块还在读已释放的内存。 */
    for (uint16_t y = 0; y < spilcddev.height; y += SPILCD_DMA_ROWS)
    {
        uint16_t y2 = (uint16_t)((y + SPILCD_DMA_ROWS > spilcddev.height) ? spilcddev.height : y + SPILCD_DMA_ROWS);
        refresh_done_flag = 0;
        esp_lcd_panel_draw_bitmap(panel_handle, 0, y, spilcddev.width, y2, buffer);
        lcd_wait_flush();
    }
}

/**
 * @brief       在指定区域内填充单个颜色
 * @param       (sx,sy),(ex,ey):填充矩形对角坐标,区域大小为:(ex - sx + 1) * (ey - sy + 1)
 * @param       color:要填充的颜色
 * @retval      无
 */
void spilcd_fill(uint16_t sx, uint16_t sy, uint16_t ex, uint16_t ey, uint16_t color)
{
    if (panel_handle == NULL || sx >= ex || sy >= ey)
    {
        return;
    }
    /* 裁剪到屏幕范围，避免越界坐标下发到控制器 */
    if (ex > spilcddev.width)  ex = spilcddev.width;
    if (ey > spilcddev.height) ey = spilcddev.height;
    if (sx >= ex || sy >= ey)
    {
        return;     /* 裁剪后完全在屏外：不判会 uint16 下溢成超大区域 */
    }

    /* 计算填充区域宽度 */
    uint16_t width = ex - sx;
    uint16_t height = ey - sy;

    /* 多行一块下发：原来是每行一次 DMA 事务（进度条 14 行 = 14 次），
     * 改成最多 16 行一块后通常一次就能画完；16 行 × 640B 上限约 10KB */
    uint16_t rows = (height > 16) ? 16 : height;
    uint16_t *buffer = lcd_dma_get((size_t)width * rows);
    uint16_t color_tmp = ((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8);   /* 需要转换一下颜色值 */

    if (NULL == buffer)
    {
        return;
    }

    for (uint32_t i = 0; i < (uint32_t)width * rows; i++)
    {
        buffer[i] = color_tmp;
    }

    for (uint16_t y = 0; y < height; y += rows)
    {
        uint16_t y2 = (uint16_t)((y + rows > height) ? height : y + rows);
        refresh_done_flag = 0;      /* 每块独立等待，buffer 复用前 DMA 必须已读完 */
        esp_lcd_panel_draw_bitmap(panel_handle, sx, sy + y, ex, sy + y2, buffer);
        lcd_wait_flush();
    }
}

/**
 * @brief       绘画一个像素点
 * @param       x    : x轴坐标
 * @param       y    : y轴坐标
 * @param       color: 颜色值
 * @retval      无
 */
void spilcd_draw_point(uint16_t x, uint16_t y, uint16_t color)
{
    if (panel_handle == NULL || x >= spilcddev.width || y >= spilcddev.height)
    {
        return;
    }
    /* DMA 会在函数返回后继续读源数据，不能指向栈变量；渲染是单任务调用，
     * 用静态缓冲是安全的 */
    static uint16_t s_pixel;
    s_pixel = (uint16_t)(((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8));
    refresh_done_flag = 0;
    esp_lcd_panel_draw_bitmap(panel_handle, x, y, x + 1, y + 1, &s_pixel);
    lcd_wait_flush();
}

/**
 * @brief       画线函数(直线、斜线)
 * @param       x1,y1   起点坐标
 * @param       x2,y2   终点坐标
 * @param       color 填充颜色
 * @retval      无
 */
void spilcd_draw_line(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    uint16_t t;
    int xerr = 0, yerr = 0, delta_x, delta_y, distance;
    int incx, incy, row, col;
    delta_x = x2 - x1;
    delta_y = y2 - y1;
    row = x1;
    col = y1;

    if (delta_x > 0)
    {
        incx = 1;
    }
    else if (delta_x == 0)
    {
        incx = 0;
    }
    else
    {
        incx = -1;
        delta_x = -delta_x;
    }

    if (delta_y > 0)
    {
        incy = 1;
    }
    else if (delta_y == 0)
    {
        incy = 0;
    }
    else
    {
        incy = -1;
        delta_y = -delta_y;
    }

    if ( delta_x > delta_y)
    {
        distance = delta_x;
    }
    else
    {
        distance = delta_y;
    }

    for (t = 0; t <= distance + 1; t++)
    {
        spilcd_draw_point(row, col, color);
        xerr += delta_x;
        yerr += delta_y;

        if (xerr > distance)
        {
            xerr -= distance;
            row += incx;
        }

        if (yerr > distance)
        {
            yerr -= distance;
            col += incy;
        }
    }
}

/**
 * @brief       画水平线
 * @param       x0,y0: 起点坐标
 * @param       len  : 线长度
 * @param       color: 矩形的颜色
 * @retval      无
 */
void spilcd_draw_hline(uint16_t x, uint16_t y, uint16_t len, uint16_t color)
{
    /* 确保坐标在LCD范围内 */
    if (len == 0 || x >= spilcddev.width || y >= spilcddev.height || panel_handle == NULL) return;

    uint16_t ex = fmin(spilcddev.width - 1, x + len - 1);
    uint16_t ey = y;

    /* 填充颜色区域 */
    uint32_t width = ex - x + 1;
    uint32_t h = ey - y + 1;
    /* 必须 DMA 能力内存（esp_lcd 直接把指针交给 SPI DMA）；用共享缓冲，
     * 传输完成前不可被其他绘制覆盖——本函数内已 wait 完再返回 */
    uint16_t *color_buffer = lcd_dma_get((size_t)width * h);

    if (color_buffer == NULL) 
    {
        return; /* 缓冲不足：跳过 */
    }

    uint16_t color_tmp = (uint16_t)(((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8));
    for (uint32_t i = 0; i < width * h; i++)
    {
        color_buffer[i] = color_tmp;
    }

    refresh_done_flag = 0;
    esp_lcd_panel_draw_bitmap(panel_handle, x, y, ex + 1, ey + 1, color_buffer);
    lcd_wait_flush();
}

/**
 * @brief       画一个矩形
 * @param       x1,y1   起点坐标
 * @param       x2,y2   终点坐标
 * @param       color 填充颜色
 * @retval      无
 */
void spilcd_draw_rectangle(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,uint16_t color)
{
    spilcd_draw_line(x0, y0, x1, y0,color);
    spilcd_draw_line(x0, y0, x0, y1,color);
    spilcd_draw_line(x0, y1, x1, y1,color);
    spilcd_draw_line(x1, y0, x1, y1,color);
}

/**
 * @brief       画一个圆
 * @param       x0,y0   圆心坐标
 * @param       r   圆半径
 * @param       color 填充颜色
 * @retval      无
 */
void spilcd_draw_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color)
{
    int a = 0;
    int b = (int)r;
    int di = 3 - (b << 1);

    /* 8 向对称画圆：原来有一条重复点和一条重复绘制的尾点，
     * 每个点都是一次 DMA 事务，白白多打两次 */
    while (a <= b)
    {
        spilcd_draw_point((uint16_t)(x0 + b), (uint16_t)(y0 + a), color);
        spilcd_draw_point((uint16_t)(x0 + b), (uint16_t)(y0 - a), color);
        spilcd_draw_point((uint16_t)(x0 - b), (uint16_t)(y0 + a), color);
        spilcd_draw_point((uint16_t)(x0 - b), (uint16_t)(y0 - a), color);
        spilcd_draw_point((uint16_t)(x0 + a), (uint16_t)(y0 + b), color);
        spilcd_draw_point((uint16_t)(x0 + a), (uint16_t)(y0 - b), color);
        spilcd_draw_point((uint16_t)(x0 - a), (uint16_t)(y0 + b), color);
        spilcd_draw_point((uint16_t)(x0 - a), (uint16_t)(y0 - b), color);

        a++;
        if (di < 0)
        {
            di += 4 * a + 6;
        }
        else
        {
            di += 10 + 4 * (a - b);
            b--;
        }
    }
}

/**
 * @brief       画一个实心圆
 * @param       x0,y0: 圆心坐标
 * @param       r    : 圆半径
 * @param       color: 填充颜色
 * @note        逐行扫描下发（半径 6 只需 13 次 DMA），比“多层描边圆”
 *              快一个量级，且圆心真正填满、边缘无重叠痕迹
 */
void spilcd_fill_circle(uint16_t x0, uint16_t y0, uint16_t r, uint16_t color)
{
    if (panel_handle == NULL || r == 0)
    {
        return;
    }

    int cx = (int)x0;
    int cy = (int)y0;
    int rr = (int)r;

    for (int dy = -rr; dy <= rr; dy++)
    {
        int y = cy + dy;
        if (y < 0 || y >= (int)spilcddev.height)
        {
            continue;
        }

        /* 半宽 = floor(sqrt(r^2 - dy^2))，整数开方避免浮点与 -ffast-math 误差 */
        int rem = rr * rr - dy * dy;
        int span = 0;
        while ((span + 1) * (span + 1) <= rem)
        {
            span++;
        }

        int xa = cx - span;
        int xb = cx + span + 1;     /* spilcd_fill 的右/下边界为开区间 */
        if (xa < 0) xa = 0;
        if (xb > (int)spilcddev.width) xb = (int)spilcddev.width;
        if (xa < xb)
        {
            spilcd_fill((uint16_t)xa, (uint16_t)y, (uint16_t)xb, (uint16_t)(y + 1), color);
        }
    }
}

/**
 * @brief       在指定位置显示一个字符
 * @param       x,y  : 坐标
 * @param       chr  : 要显示的字符:" "--->"~"
 * @param       size : 字体大小 12/16/24/32
 * @param       mode : 保留参数（位图整块下发，两种取值都是不透明绘制，
 *                     背景色由 spilcd_set_text_bg 决定）
 * @param       color : 字符的颜色;
 * @retval      无
 */
void spilcd_show_char(uint16_t x, uint16_t y, uint8_t chr, uint8_t size, uint8_t mode, uint16_t color)
{
    const uint8_t *ch_code;     /* 存放chr字符对应数组的首地址 */
    uint8_t ch_width;           /* 字符的宽度 */
    uint8_t ch_height;          /* 字符的高度 */
    uint8_t ch_size;            /* 字符的大小(字节) */
    uint8_t ch_offset;          /* 字符在字库的相对位置 */
    uint8_t byte_index;         /* 字符对应数据的索引值 */
    uint8_t byte_code;          /* 字符对应数据 */
    uint8_t bit_index;          /* 字符对应字节数据的位索引 */
    uint16_t colortemp = s_text_bg;  /* 初值取背景色：叠加模式首个像素位为 0 时不能读未初始化值 */
    uint16_t pix_index = 0;
    uint16_t *pcolor = NULL;

    if (chr < ' ' || chr > '~')
    {
        return;     /* 字库只覆盖可打印 ASCII，越界会读穿数组 */
    }

    (void)mode;     /* 整块位图下发无法只写前景像素，0 位一律填背景色 */

    /* 字体大小(字节) =       字体宽度占用字体大小              * 字体高度 */
    ch_size = ((size / 2) / 8 +  (((size / 2) % 8) ? 1 : 0)) * size;         /* 得到字体一个字符对应点阵集所占的字节数 */

    /* 按实际点数取用：每个字节最多展开 8 个像素（最大 32 号字约 1KB，
     * 共享缓冲足够）。原实现按 size*size/2 分配，12/24 号字会越界写堆 */
    pcolor = lcd_dma_get((size_t)ch_size * 8);
    uint16_t color_tmp = ((color & 0x00FF) << 8) | ((color & 0xFF00) >> 8);  /* 需要转换一下颜色值 */

    if (NULL == pcolor)
    {
        ESP_LOGE("TAG", "Memory for bitmap is not enough");
        return;
    }

    ch_offset = chr - ' ';    /* 得到偏移后的值（ASCII字库是从空格开始取模，所以-' '就是对应字符的字库） */

    switch (size)
    {
        case 12:
            ch_code = (uint8_t *)asc2_1206[ch_offset];  /* 调用1206字体 */
            ch_width = 6;
            ch_height = 12;
            break;

        case 16:
            ch_code = (uint8_t *)asc2_1608[ch_offset];  /* 调用1608字体 */
            ch_width = 8;
            ch_height = 16;
            break;

        case 24:
            ch_code = (uint8_t *)asc2_2412[ch_offset];  /* 调用2412字体 */
            ch_width = 12;
            ch_height = 24;
            break;

        case 32:
            ch_code = (uint8_t *)asc2_3216[ch_offset];  /* 调用3216字体 */
            ch_width = 16;
            ch_height = 32;
            break;

        default:
            return ;
    }

    for (byte_index = 0; byte_index < ch_size; byte_index++)
    {
        byte_code = ch_code[byte_index];    /* 获取字符的点阵数据 */

        for (bit_index = 0; bit_index < 8; bit_index++)   /* 一个字节8个点 */
        {
            if ((byte_code & 0x80) != 0)        /* 有效点,需要显示 */
            {
                colortemp = color_tmp;
            }
            else
            {
                /* 无效点填充背景色。原来仅在 mode==0 时重置，mode=1 会沿用
                 * 上一个像素的颜色，把字糊成实心色块 */
                colortemp = s_text_bg;
            }

            pcolor[pix_index] = colortemp;
            pix_index++;

            if ((size == 24) && (byte_index % 2))   /* 24号字体比较特殊,奇数字节只有四位有效 */
            {
                if (bit_index == 3)
                {
                    break;
                }
            }
            /* 12号字体每行1字节但只有高6位有效（1206的行宽6px），
             * 不跳过低2位会把行尾填充当成像素，造成逐行右移的错位 */
            if ((size == 12) && (bit_index == 6))
            {
                break;
            }

            byte_code <<= 1; /* 移位, 以便获取下一个位的状态 */
        }
    }

    /* 必须在发起传输前清零：字符只要几十微秒，回调很可能先于下一行执行，
     * 清零会把刚置好的完成标志抹掉，导致每次白等满超时 */
    refresh_done_flag = 0;
    esp_lcd_panel_draw_bitmap(panel_handle, x, y, x + ch_width, y + ch_height, (uint16_t *)pcolor);
    lcd_wait_flush();
}

/**
 * @brief       m^n函数
 * @param       m,n: 输入参数
 * @retval      m^n次方
 */
uint32_t lcd_pow(uint8_t m, uint8_t n)
{
    uint32_t result = 1;

    while(n--) result *= m;

    return result;
}

/**
 * @brief       显示len个数字
 * @param       x,y : 起始坐标
 * @param       num : 数值(0 ~ 2^32)
 * @param       len : 显示数字的位数
 * @param       size: 选择字体 12/16/24/32
 * @retval      无
 */
void spilcd_show_num(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint16_t color)
{
    uint8_t t, temp;
    uint8_t enshow = 0;

    for (t = 0; t < len; t++)                                               /* 按总显示位数循环 */
    {
        temp = (num / lcd_pow(10, len - t - 1)) % 10;                       /* 获取对应位的数字 */

        if (enshow == 0 && t < (len - 1))                                   /* 没有使能显示,且还有位要显示 */
        {
            if (temp == 0)
            {
                spilcd_show_char(x + (size / 2)*t, y, ' ', size, 0, color);    /* 显示空格,占位 */
                continue;                                                   /* 继续下个一位 */
            }
            else
            {
                enshow = 1;                                                 /* 使能显示 */
            }

        }

        spilcd_show_char(x + (size / 2)*t, y, temp + '0', size, 0, color);     /* 显示字符 */
    }
}

/**
 * @brief       扩展显示len个数字(高位是0也显示)
 * @param       x,y : 起始坐标
 * @param       num : 数值(0 ~ 2^32)
 * @param       len : 显示数字的位数
 * @param       size: 选择字体 12/16/24/32
 * @param       mode: 显示模式
 *              [7]:0,不填充;1,填充0.
 *              [6:1]:保留
 *              [0]:0,非叠加显示;1,叠加显示.
 * @param       color : 数字的颜色;
 * @retval      无
 */
void spilcd_show_xnum(uint16_t x, uint16_t y, uint32_t num, uint8_t len, uint8_t size, uint8_t mode, uint16_t color)
{
    uint8_t t, temp;
    uint8_t enshow = 0;

    for (t = 0; t < len; t++)                                                           /* 按总显示位数循环 */
    {
        temp = (num / lcd_pow(10, len - t - 1)) % 10;                                   /* 获取对应位的数字 */

        if (enshow == 0 && t < (len - 1))                                               /* 没有使能显示,且还有位要显示 */
        {
            if (temp == 0)
            {
                if (mode & 0X80)                                                        /* 高位需要填充0 */
                {
                    spilcd_show_char(x + (size / 2)*t, y, '0', size, mode & 0X01, color);  /* 用0占位 */
                }
                else
                {
                    spilcd_show_char(x + (size / 2)*t, y, ' ', size, mode & 0X01, color);  /* 用空格占位 */
                }
                continue;
            }
            else
            {
                enshow = 1;                                                             /* 使能显示 */
            }
        }
        spilcd_show_char(x + (size / 2)*t, y, temp + '0', size, mode & 0X01, color);
    }
}

/**
 * @brief       显示字符串
 * @param       x,y         : 起始坐标
 * @param       width,height: 区域大小
 * @param       size        : 选择字体 12/16/24/32
 * @param       p           : 字符串首地址
 * @retval      无
 */
void spilcd_show_string(uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint8_t size, char *p, uint16_t color)
{
    uint16_t x0 = x;            /* 原来用 uint8_t，x>255 时换行起点会被截断 */
    width += x;
    height += y;

    while ((*p <= '~') && (*p >= ' '))   /* 判断是不是非法字符! */
    {
        if (x >= width)
        {
            x = x0;
            y += size;
        }

        if (y >= height) break;  /* 退出 */

        spilcd_show_char(x, y, *p, size, 0, color);

        x += size / 2;
        p++;
    }
}

