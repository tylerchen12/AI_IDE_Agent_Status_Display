#ifndef __ES8311_AUDIO_H
#define __ES8311_AUDIO_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* 语音提示片段（对应 AUDIO 目录下的 *.pcm 素材，16kHz/16bit/单声道） */
typedef enum
{
    AUDIO_PROMPT_ATTENTION = 0,     /* “请注意，需要人工确认” */
    AUDIO_PROMPT_DONE,              /* “任务已完成” */
    AUDIO_PROMPT_PROCESSING,        /* “正在执行中” */
    AUDIO_PROMPT_NUM
} audio_prompt_t;

esp_err_t audio_prompt_init(void);              /* 初始化 ES8311 播放链路，失败时播报自动失效 */
void audio_prompt_play(audio_prompt_t prompt);  /* 非阻塞：把片段投入播放队列 */

#endif
