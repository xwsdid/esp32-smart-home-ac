/**
 * @file  alarm.c
 * @brief 烟雾 + 水浸 ADC 传感器驱动 — 阈值报警 + 蜂鸣器
 */
#include "alarm.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "ALARM";
static adc_oneshot_unit_handle_t s_adc1_handle = NULL;

/* 上一次状态 (用于边缘检测) */
static bool s_last_smoke_alarm = false;
static bool s_last_water_alarm = false;

alarm_data_t      s_alarm_data = {0};
SemaphoreHandle_t s_alarm_mutex = NULL;

void alarm_init(void)
{
    s_alarm_mutex = xSemaphoreCreateMutex();

    /* ADC1 */
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id  = ADC_UNIT_1,
        .clk_src  = ADC_DIGI_CLK_SRC_DEFAULT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    adc_oneshot_new_unit(&unit_cfg, &s_adc1_handle);

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    adc_oneshot_config_channel(s_adc1_handle, SMOKE_ADC_CHANNEL, &chan_cfg);
    adc_oneshot_config_channel(s_adc1_handle, WATER_ADC_CHANNEL, &chan_cfg);

    /* 蜂鸣器 GPIO */
    gpio_config_t buzzer_cfg = {
        .pin_bit_mask = (1ULL << BUZZER_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&buzzer_cfg);
    gpio_set_level(BUZZER_GPIO, 0);  /* 默认关 */

    ESP_LOGI(TAG, "OK smoke=GPIO%d water=GPIO%d buzzer=GPIO%d "
             "smoke_thres=%d water_thres=%d",
             SMOKE_GPIO, WATER_GPIO, BUZZER_GPIO,
             SMOKE_THRESHOLD_RAW, WATER_THRESHOLD_RAW);
}

void alarm_read(void)
{
    int raw;
    float v;

    adc_oneshot_read(s_adc1_handle, SMOKE_ADC_CHANNEL, &raw);
    v = (raw / 4095.0f) * 3.3f;

    if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_alarm_data.smoke_raw     = raw;
        s_alarm_data.smoke_voltage = v;
        s_alarm_data.smoke_alarm   = (raw > SMOKE_THRESHOLD_RAW);
        xSemaphoreGive(s_alarm_mutex);
    }

    adc_oneshot_read(s_adc1_handle, WATER_ADC_CHANNEL, &raw);
    v = (raw / 4095.0f) * 3.3f;

    if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_alarm_data.water_raw     = raw;
        s_alarm_data.water_voltage = v;
        s_alarm_data.water_alarm   = (raw > WATER_THRESHOLD_RAW);
        xSemaphoreGive(s_alarm_mutex);
    }

    ESP_LOGI(TAG, "smoke raw=%d %.2fV %s | water raw=%d %.2fV %s",
             s_alarm_data.smoke_raw, s_alarm_data.smoke_voltage,
             s_alarm_data.smoke_alarm ? "⚠" : "OK",
             s_alarm_data.water_raw, s_alarm_data.water_voltage,
             s_alarm_data.water_alarm ? "⚠" : "OK");
}

/**
 * @brief 检测报警状态变化 (边缘触发)
 * @return true=状态有变化, 需要上报 alarm 事件
 */
bool alarm_check_and_send(void)
{
    bool changed = false;

    if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        bool smoke = s_alarm_data.smoke_alarm;
        bool water = s_alarm_data.water_alarm;

        /* 烟雾: 上升沿触发 */
        if (smoke && !s_last_smoke_alarm) {
            ESP_LOGW(TAG, "!!! 烟雾报警触发 !!!");
            gpio_set_level(BUZZER_GPIO, 1);
            changed = true;
        }
        /* 烟雾: 下降沿恢复 */
        if (!smoke && s_last_smoke_alarm) {
            ESP_LOGI(TAG, "烟雾报警解除");
            changed = true;
        }

        /* 水浸: 上升沿触发 */
        if (water && !s_last_water_alarm) {
            ESP_LOGW(TAG, "!!! 水浸报警触发 !!!");
            gpio_set_level(BUZZER_GPIO, 1);
            changed = true;
        }
        /* 水浸: 下降沿恢复 */
        if (!water && s_last_water_alarm) {
            ESP_LOGI(TAG, "水浸报警解除");
            changed = true;
        }

        /* 所有报警都解除了就关蜂鸣器 */
        if (!smoke && !water) {
            gpio_set_level(BUZZER_GPIO, 0);
        }

        s_last_smoke_alarm = smoke;
        s_last_water_alarm = water;
        xSemaphoreGive(s_alarm_mutex);
    }

    return changed;
}
