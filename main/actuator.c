#include "actuator.h"

/* ======================== LED 执行器 ======================== */

void led_gpio_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(LED_GPIO, LED_ON_LEVEL ? 0 : 1);
}

/**
 * @brief 执行器控制任务: 有人且照度<阈值时点亮LED
 */
void actuator_task(void *pvParameters)
{
    ESP_LOGI(TAG_ACTUATOR, "执行器启动 GPIO=%d", LED_GPIO);

    bool led_on = false;

    while (1) {
        uint8_t pir;
        float   lux;

        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            pir = s_sys_data.pir_detected;
            lux = s_sys_data.light_lux;
            xSemaphoreGive(s_sys_mutex);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 检查控制锁: 大禹锁有效时, 本地不覆盖 */
        bool locked = false;
        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_sys_data.led_lock.owner[0] != '\0') {
                int32_t remaining = (int32_t)(s_sys_data.led_lock.lock_until_ms
                    - xTaskGetTickCount());
                if (remaining > 0 && s_sys_data.led_lock.priority >= 10) {
                    locked = true;
                }
            }
            xSemaphoreGive(s_sys_mutex);
        }

        /* 判断: 有人 且 照度 < 阈值 → 点亮LED (控锁跳过) */
        if (locked) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        bool should_on = (pir == 1) && (lux < LIGHT_THRESHOLD_LUX);

        if (should_on != led_on) {
            led_on = should_on;
            gpio_set_level(LED_GPIO, led_on ? LED_ON_LEVEL : (1 - LED_ON_LEVEL));

            /* 更新系统数据中的 LED 状态 */
            if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                s_sys_data.led_cmd = should_on ? 1 : 0;
                s_sys_data.led_on  = led_on ? 1 : 0;
                xSemaphoreGive(s_sys_mutex);
            }

            ESP_LOGI(TAG_ACTUATOR, "LED %s (PIR=%s, 光照=%.1f lux)",
                     led_on ? "点亮 ✓" : "熄灭",
                     pir ? "有人" : "无人", lux);
        }

        vTaskDelay(pdMS_TO_TICKS(200));
    }
}