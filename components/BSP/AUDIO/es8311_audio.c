#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "xl9555.h"
#include "es8311_audio.h"

static const char *TAG = "audio";

/*
 * 语音素材：由 BSP/CMakeLists.txt 的 EMBED_FILES 嵌入固件，
 * 符号名取文件名（IDF data_file_embed_asm.cmake 规则）。
 */
extern const uint8_t _binary_prompt_attention_pcm_start[];
extern const uint8_t _binary_prompt_attention_pcm_end[];
extern const uint8_t _binary_prompt_done_pcm_start[];
extern const uint8_t _binary_prompt_done_pcm_end[];
extern const uint8_t _binary_prompt_processing_pcm_start[];
extern const uint8_t _binary_prompt_processing_pcm_end[];

/* XL9555 句柄定义在 xl9555.c，头文件未导出，这里补声明用于判断是否已初始化 */
extern i2c_master_dev_handle_t xl9555_handle;

#define AUDIO_I2C_PORT      I2C_NUM_1       /* ES8311 走独立 I2C1，板载 I2C0(38/48) 留给 XL9555 */
#define AUDIO_CODEC_ADDR    ES8311_CODEC_DEFAULT_ADDR   /* 0x30（0x18 << 1） */
#define AUDIO_SAMPLE_RATE   16000           /* 素材统一 16kHz/16bit/单声道 */

#define AUDIO_CHUNK_BYTES   512             /* 每包 16ms，兼顾播放连续性与任务开销 */
#define AUDIO_QUEUE_DEPTH   4
#define AUDIO_TASK_STACK    4096
#define AUDIO_TASK_PRIO     4

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2s_chan_handle_t s_i2s_tx = NULL;
static esp_codec_dev_handle_t s_codec = NULL;
static QueueHandle_t s_queue = NULL;

/* 按片段取 PCM 首地址与长度 */
static const uint8_t *prompt_data(audio_prompt_t prompt, size_t *len)
{
    switch (prompt)
    {
        case AUDIO_PROMPT_ATTENTION:
            *len = (size_t)(_binary_prompt_attention_pcm_end -
                            _binary_prompt_attention_pcm_start);
            return _binary_prompt_attention_pcm_start;

        case AUDIO_PROMPT_DONE:
            *len = (size_t)(_binary_prompt_done_pcm_end -
                            _binary_prompt_done_pcm_start);
            return _binary_prompt_done_pcm_start;

        case AUDIO_PROMPT_PROCESSING:
            *len = (size_t)(_binary_prompt_processing_pcm_end -
                            _binary_prompt_processing_pcm_start);
            return _binary_prompt_processing_pcm_start;

        default:
            *len = 0;
            return NULL;
    }
}

static esp_err_t audio_i2c_init(void)
{
    if (s_i2c_bus != NULL)      /* 重入保护：初始化失败后重试不重复建总线 */
    {
        return ESP_OK;
    }

    i2c_master_bus_config_t cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = AUDIO_I2C_PORT,
        .scl_io_num = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_I2C_SCL_GPIO,
        .sda_io_num = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_I2C_SDA_GPIO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t ret = i2c_new_master_bus(&cfg, &s_i2c_bus);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "i2c1 init failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t audio_i2s_init(void)
{
    if (s_i2s_tx != NULL)
    {
        return ESP_OK;
    }

    /* 只开 TX；参数与课程音频实验一致（MCLK=256fs） */
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };

    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_i2s_tx, NULL);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "i2s channel create failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                       I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_MCLK_GPIO,
            .bclk = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_BCLK_GPIO,
            .ws   = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_WS_GPIO,
            .dout = (gpio_num_t)CONFIG_STATUS_LED_AUDIO_DOUT_GPIO,
            .din  = GPIO_NUM_NC,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    ret = i2s_channel_init_std_mode(s_i2s_tx, &std_cfg);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "i2s std init failed: %s", esp_err_to_name(ret));
        /* 释放半初始化的通道，避免重试时被 s_i2s_tx != NULL 误判为已就绪 */
        i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
    }
    return ret;
}

static esp_err_t audio_codec_init(void)
{
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = NULL,
        .tx_handle = s_i2s_tx,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (data_if == NULL)
    {
        ESP_LOGE(TAG, "create i2s data interface failed");
        return ESP_FAIL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = AUDIO_I2C_PORT,
        .addr = AUDIO_CODEC_ADDR,
        .bus_handle = s_i2c_bus,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (ctrl_if == NULL)
    {
        ESP_LOGE(TAG, "create i2c ctrl interface failed");
        return ESP_FAIL;
    }

    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (gpio_if == NULL)
    {
        ESP_LOGE(TAG, "create gpio interface failed");
        return ESP_FAIL;
    }

    es8311_codec_cfg_t codec_cfg = {0};
    codec_cfg.ctrl_if = ctrl_if;
    codec_cfg.gpio_if = gpio_if;
    codec_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;   /* 只做播放 */
    codec_cfg.pa_pin = GPIO_NUM_NC;                       /* 功放静音由 XL9555 控制 */
    codec_cfg.use_mclk = true;
    codec_cfg.hw_gain.pa_voltage = 5.0;
    codec_cfg.hw_gain.codec_dac_voltage = 3.3;
    codec_cfg.pa_reverted = false;

    const audio_codec_if_t *codec_if = es8311_codec_new(&codec_cfg);
    if (codec_if == NULL)
    {
        ESP_LOGE(TAG, "create es8311 interface failed");
        return ESP_FAIL;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    if (s_codec == NULL)
    {
        ESP_LOGE(TAG, "create codec device failed");
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 1,                                       /* 单声道素材 */
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = AUDIO_SAMPLE_RATE,
        .mclk_multiple = 0,
    };
    int ret = esp_codec_dev_open(s_codec, &fs);
    if (ret != ESP_CODEC_DEV_OK)
    {
        ESP_LOGE(TAG, "codec open failed: %d", ret);
        s_codec = NULL;
        return ESP_FAIL;
    }

    ret = esp_codec_dev_set_out_vol(s_codec, CONFIG_STATUS_LED_AUDIO_VOLUME);
    if (ret != ESP_CODEC_DEV_OK)
    {
        ESP_LOGW(TAG, "set out vol failed: %d", ret);
    }
    return ESP_OK;
}

/* 打开扬声器功放：MUTE(P1.7)=1 使能 */
static void audio_speaker_enable(void)
{
    /* ui_lcd_init() 可能已初始化 XL9555，重复 init 会重复添加 I2C 设备 */
    if (xl9555_handle == NULL && xl9555_init() != ESP_OK)
    {
        ESP_LOGW(TAG, "XL9555 unavailable, speaker may stay muted");
        return;
    }
    xl9555_pin_write(MUTE, 1);
    vTaskDelay(pdMS_TO_TICKS(50));      /* 等功放上电稳定，避免吞掉首帧 */
}

/* 初始化失败时关闭功放，避免无 codec 的板子持续底噪 */
static void audio_speaker_mute(void)
{
    if (xl9555_handle != NULL)
    {
        xl9555_pin_write(MUTE, 0);
    }
}

/* 播放任务：串行消费队列，一次只播一段，避免叠音 */
static void audio_task(void *arg)
{
    audio_prompt_t prompt;

    for (;;)
    {
        if (xQueueReceive(s_queue, &prompt, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        /* 合并积压：播报期间可能又来了几条（attention 连发、或先 attention
         * 后 done），只播最新一条，否则会排队播上十几秒、甚至播已经过期的提示 */
        audio_prompt_t newer;
        while (xQueueReceive(s_queue, &newer, 0) == pdTRUE)
        {
            prompt = newer;
        }

        size_t len = 0;
        const uint8_t *pcm = prompt_data(prompt, &len);
        if (pcm == NULL)
        {
            continue;
        }

        bool played = true;
        for (size_t off = 0; off < len; )
        {
            size_t chunk = len - off;
            if (chunk > AUDIO_CHUNK_BYTES)
            {
                chunk = AUDIO_CHUNK_BYTES;
            }

            int ret = esp_codec_dev_write(s_codec, (void *)(pcm + off), (int)chunk);
            if (ret != ESP_CODEC_DEV_OK)
            {
                ESP_LOGW(TAG, "write failed: %d", ret);
                played = false;
                break;
            }
            off += chunk;
        }
        if (played)
        {
            ESP_LOGI(TAG, "prompt %d played (%u bytes)", (int)prompt, (unsigned)len);
        }
    }
}

void audio_prompt_play(audio_prompt_t prompt)
{
    if (s_queue == NULL || prompt >= AUDIO_PROMPT_NUM)
    {
        return;
    }
    if (xQueueSend(s_queue, &prompt, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "queue full, drop prompt %d", (int)prompt);
    }
}

esp_err_t audio_prompt_init(void)
{
    if (s_codec != NULL)
    {
        return ESP_OK;
    }

    audio_speaker_enable();

    esp_err_t ret = audio_i2c_init();
    if (ret != ESP_OK)
    {
        audio_speaker_mute();
        return ret;
    }
    vTaskDelay(pdMS_TO_TICKS(50));      /* 等 I2C 总线稳定后再访问 ES8311 */

    /* 先探测器件：接线/供电问题直接给出明确日志，而不是笼统的 open 失败 */
    ret = i2c_master_probe(s_i2c_bus, AUDIO_CODEC_ADDR >> 1, 50);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "ES8311 not found @0x%02X on I2C1 (SDA=%d SCL=%d): %s",
                 AUDIO_CODEC_ADDR >> 1,
                 CONFIG_STATUS_LED_AUDIO_I2C_SDA_GPIO,
                 CONFIG_STATUS_LED_AUDIO_I2C_SCL_GPIO,
                 esp_err_to_name(ret));
        audio_speaker_mute();
        return ret;
    }

    ret = audio_i2s_init();
    if (ret != ESP_OK)
    {
        audio_speaker_mute();
        return ret;
    }

    ret = audio_codec_init();
    if (ret != ESP_OK)
    {
        audio_speaker_mute();
        return ret;
    }

    s_queue = xQueueCreate(AUDIO_QUEUE_DEPTH, sizeof(audio_prompt_t));
    if (s_queue == NULL)
    {
        audio_speaker_mute();
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(audio_task, "audio_prompt", AUDIO_TASK_STACK, NULL,
                    AUDIO_TASK_PRIO, NULL) != pdPASS)
    {
        vQueueDelete(s_queue);
        s_queue = NULL;
        audio_speaker_mute();
        return ESP_ERR_NO_MEM;
    }

    size_t attn_len = 0, done_len = 0, proc_len = 0;
    prompt_data(AUDIO_PROMPT_ATTENTION, &attn_len);
    prompt_data(AUDIO_PROMPT_DONE, &done_len);
    prompt_data(AUDIO_PROMPT_PROCESSING, &proc_len);
    ESP_LOGI(TAG, "voice prompt ready (attention %uB, done %uB, processing %uB, vol %d)",
             (unsigned)attn_len, (unsigned)done_len, (unsigned)proc_len,
             CONFIG_STATUS_LED_AUDIO_VOLUME);
    return ESP_OK;
}
