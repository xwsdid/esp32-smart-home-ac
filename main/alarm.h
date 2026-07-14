/**
 * @file  alarm.h
 * @brief 烟雾传感器 + 水浸传感器 — ADC 读取 + 状态
 */
#ifndef ALARM_H
#define ALARM_H

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* ---- 引脚 ---- */
#define SMOKE_GPIO              4
#define WATER_GPIO              5
#define SMOKE_ADC_CHANNEL       ADC_CHANNEL_3   /* GPIO4, ADC1_CH3 */
#define WATER_ADC_CHANNEL       ADC_CHANNEL_4   /* GPIO5, ADC1_CH4 */

/* ---- 报警数据 ---- */
typedef struct {
    int     smoke_raw;
    float   smoke_voltage;
    int     water_raw;
    float   water_voltage;
} alarm_data_t;

extern alarm_data_t         s_alarm_data;
extern SemaphoreHandle_t    s_alarm_mutex;

/* ---- API ---- */
void alarm_init(void);
void alarm_read(void);    /* 读传感器, 更新 s_alarm_data */

#endif
