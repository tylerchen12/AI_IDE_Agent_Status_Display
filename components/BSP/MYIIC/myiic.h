#ifndef __MYIIC_H
#define __MYIIC_H

#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"

/* 引脚与相关参数定义（menuconfig 可配） */
#define IIC_NUM_PORT       I2C_NUM_0        /* IIC0 */
#define IIC_SPEED_CLK      400000           /* 速率400K */
#if defined(CONFIG_STATUS_LED_I2C_SDA_GPIO)
#define IIC_SDA_GPIO_PIN   ((gpio_num_t)CONFIG_STATUS_LED_I2C_SDA_GPIO)
#define IIC_SCL_GPIO_PIN   ((gpio_num_t)CONFIG_STATUS_LED_I2C_SCL_GPIO)
#else
#define IIC_SDA_GPIO_PIN   GPIO_NUM_38      /* 默认：hiwonder 板 I2C0_SDA */
#define IIC_SCL_GPIO_PIN   GPIO_NUM_48      /* 默认：hiwonder 板 I2C0_SCL */
#endif

extern i2c_master_bus_handle_t bus_handle;  /* 总线句柄 */

/* 函数声明 */
esp_err_t myiic_init(void);                 /* 初始化MYIIC */

#endif
