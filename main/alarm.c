/**
 * @file  alarm.c
 * @brief 烟雾 + 水浸 ADC 传感器驱动
 */
#include "alarm.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"

static const char *TAG = "ALARM";
static adc_oneshot_unit_handle_t s_adc1_handle = NULL;

alarm_data_t      s_alarm_data = {0};
SemaphoreHandle_t s_alarm_mutex = NULL;

void alarm_init(void)
{
    s_alarm_mutex = xSemaphoreCreateMutex();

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

    ESP_LOGI(TAG, "OK smoke=GPIO%d water=GPIO%d", SMOKE_GPIO, WATER_GPIO);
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
        xSemaphoreGive(s_alarm_mutex);
    }

    adc_oneshot_read(s_adc1_handle, WATER_ADC_CHANNEL, &raw);
    v = (raw / 4095.0f) * 3.3f;

    if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_alarm_data.water_raw     = raw;
        s_alarm_data.water_voltage = v;
        xSemaphoreGive(s_alarm_mutex);
    }

    ESP_LOGI(TAG, "上报: smoke raw=%d %.2fV | water raw=%d %.2fV",
             s_alarm_data.smoke_raw, s_alarm_data.smoke_voltage,
             s_alarm_data.water_raw, s_alarm_data.water_voltage);
}
