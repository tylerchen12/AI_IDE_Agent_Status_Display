set(src_dirs
            LED
            OLED
            MYIIC
            XL9555
            SPILCD)

set(include_dirs
            LED
            OLED
            MYIIC
            XL9555
            SPILCD)

set(requires
            driver
            esp_lcd
            esp_timer
            esp_codec_dev)

# 语音播报（可选）：关闭后不编译 ES8311 播放模块，也不嵌入 PCM 素材
set(embed_files)
if(CONFIG_STATUS_LED_AUDIO_ENABLE)
    list(APPEND src_dirs AUDIO)
    list(APPEND include_dirs AUDIO)
    set(embed_files
            "AUDIO/prompt_attention.pcm"
            "AUDIO/prompt_done.pcm"
            "AUDIO/prompt_processing.pcm")
endif()

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${include_dirs} REQUIRES ${requires}
                       EMBED_FILES ${embed_files})

component_compile_options(-ffast-math -O3 -Wno-error=format -Wno-format)