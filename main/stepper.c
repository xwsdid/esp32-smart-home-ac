/**
 * @file  stepper.c
 * @brief 4 相步进电机驱动 — 8 拍 (half-step) 序列 + 位置跟踪
 */
#include "stepper.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "STEPPER";

/* GPIO mask (低 4 位对应 IN1~IN4) */
#define STEPPER_PIN_MASK \
    ((1ULL << STEPPER_IN1_GPIO) | (1ULL << STEPPER_IN2_GPIO) | \
     (1ULL << STEPPER_IN3_GPIO) | (1ULL << STEPPER_IN4_GPIO))

/* 方向 */
typedef enum {
    DIR_OPEN  = 0,
    DIR_CLOSE = 1,
} stepper_dir_t;

/* 8 拍序列 — LSB=IN1 */
static const uint8_t s_step_seq[8] = {
    0b1001,  /* step 0: IN4=1 IN3=0 IN2=0 IN1=1 */
    0b0001,  /* step 1: IN4=0 IN3=0 IN2=0 IN1=1 */
    0b0011,  /* step 2: IN4=0 IN3=0 IN2=1 IN1=1 */
    0b0010,  /* step 3: IN4=0 IN3=0 IN2=1 IN1=0 */
    0b0110,  /* step 4: IN4=0 IN3=1 IN2=1 IN1=0 */
    0b0100,  /* step 5: IN4=0 IN3=1 IN2=0 IN1=0 */
    0b1100,  /* step 6: IN4=1 IN3=1 IN2=0 IN1=0 */
    0b1000,  /* step 7: IN4=1 IN3=0 IN2=0 IN1=0 */
};

static const int s_pins[4] = {
    STEPPER_IN1_GPIO, STEPPER_IN2_GPIO,
    STEPPER_IN3_GPIO, STEPPER_IN4_GPIO,
};

/* 当前位置: 0=全关, 100=全开 */
static uint8_t s_cur_position = 0;

static inline void stepper_write_phases(uint8_t phases)
{
    for (int i = 0; i < 4; i++) {
        gpio_set_level(s_pins[i], (phases >> i) & 0x01);
    }
}

/**
 * @brief 步进电机转动 (内部使用)
 */
static void stepper_run(stepper_dir_t dir, uint32_t steps)
{
    int8_t idx = 0;
    int8_t delta = (dir == DIR_OPEN) ? 1 : -1;

    for (uint32_t i = 0; i < steps; i++) {
        stepper_write_phases(s_step_seq[(uint8_t)idx]);
        vTaskDelay(pdMS_TO_TICKS(3));
        idx = (idx + delta) & 0x07;
    }
}

/* ======================== Public API ======================== */

void stepper_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = STEPPER_PIN_MASK,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    stepper_write_phases(0x00);

    s_cur_position = 0;  /* 上电默认全关 */

    ESP_LOGI(TAG, "OK IN1=GPIO%d IN2=GPIO%d IN3=GPIO%d IN4=GPIO%d "
             "total_steps=%d pos=%d%%",
             STEPPER_IN1_GPIO, STEPPER_IN2_GPIO,
             STEPPER_IN3_GPIO, STEPPER_IN4_GPIO,
             STEPPER_TOTAL_STEPS, s_cur_position);
}

void stepper_stop(void)
{
    stepper_write_phases(0x00);
    ESP_LOGI(TAG, "STOP (pos=%d%%)", s_cur_position);
}

uint8_t stepper_get_position(void)
{
    return s_cur_position;
}

/**
 * @brief 设置窗帘目标开合度
 * @param val  0=全关, 100=全开
 */
void stepper_set_target(uint8_t val)
{
    if (val > 100) val = 100;

    int8_t delta = (int8_t)val - (int8_t)s_cur_position;
    if (delta == 0) {
        ESP_LOGI(TAG, "already at %d%%, skip", val);
        return;
    }

    stepper_dir_t dir;
    uint32_t steps;
    if (delta > 0) {
        dir = DIR_OPEN;
        steps = (uint32_t)delta * STEPPER_TOTAL_STEPS / 100;
    } else {
        dir = DIR_CLOSE;
        steps = (uint32_t)(-delta) * STEPPER_TOTAL_STEPS / 100;
    }

    if (steps == 0) steps = 1;  /* 至少走一步 */

    ESP_LOGI(TAG, "target=%d%% cur=%d%% delta=%d steps=%lu dir=%s",
             val, s_cur_position, delta, steps,
             (dir == DIR_OPEN) ? "OPEN" : "CLOSE");

    stepper_run(dir, steps);
    stepper_write_phases(0x00);  /* 释放电机 */

    s_cur_position = val;
    ESP_LOGI(TAG, "done pos=%d%%", s_cur_position);
}
