#ifndef __LED_STATUS_H
#define __LED_STATUS_H

#include <stdint.h>
#include <stdbool.h>

/* 状态码定义（与PC桥接协议一致） */
#define LED_STATUS_IDLE        0    /* 空闲：两灯全灭 */
#define LED_STATUS_PROCESSING  1    /* 处理中：两灯交替闪300ms */
#define LED_STATUS_ATTENTION   2    /* 需介入：两灯同步快闪150ms */
#define LED_STATUS_DONE        3    /* 已完成：LED0慢闪1000ms，LED1灭 */

void led_status_start(void);            /* 启动状态机任务 */
void led_status_set(uint8_t state);     /* 设置当前状态 */
uint8_t led_status_get(void);           /* 读取当前状态 */

void led_status_set_link(bool up);      /* 设置BLE中心连接状态（屏幕角标） */
bool led_status_link_up(void);          /* 读取BLE中心连接状态 */

#endif  /* __LED_STATUS_H */