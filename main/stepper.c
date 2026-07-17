/**
 * @file  stepper.c
 * @brief 4 相步进电机驱动 — 8 拍 (half-step) 序列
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

/* 8 拍序列 — LSB=IN1, bit0→IN1 bit1→IN2 bit2→IN3 bit3→IN4 */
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

/* GPIO 引脚数组 (按 IN1~IN4 顺序) */
static const int s_pins[4] = {
    STEPPER_IN1_GPIO, STEPPER_IN2_GPIO,
    STEPPER_IN3_GPIO, STEPPER_IN4_GPIO,
};

/**
 * @brief 输出 4 相电平 (不改变 pin mask 之外的其他 GPIO)
 */
static inline void stepper_write_phases(uint8_t phases)
{
    for (int i = 0; i < 4; i++) {
        gpio_set_level(s_pins[i], (phases >> i) & 0x01);
    }
}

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
    stepper_write_phases(0x00);  /* 初始全部拉低 */

    ESP_LOGI(TAG, "OK IN1=GPIO%d IN2=GPIO%d IN3=GPIO%d IN4=GPIO%d",
             STEPPER_IN1_GPIO, STEPPER_IN2_GPIO,
             STEPPER_IN3_GPIO, STEPPER_IN4_GPIO);
}

/**
 * @brief 步进电机转动
 * @param dir   方向: OPEN / CLOSE
 * @param steps 步数 (8 拍/圈, 减速比 1:64 时 4096 步/输出轴一圈)
 */
void stepper_run(stepper_dir_t dir, uint32_t steps)
{
    int8_t idx = 0;
    int8_t delta = (dir == STEPPER_DIR_OPEN) ? 1 : -1;

    ESP_LOGI(TAG, "%s %lu steps",
             (dir == STEPPER_DIR_OPEN) ? "OPEN" : "CLOSE", steps);

    for (uint32_t i = 0; i < steps; i++) {
        stepper_write_phases(s_step_seq[(uint8_t)idx]);
        vTaskDelay(pdMS_TO_TICKS(3));  /* 3ms/step */
        idx = (idx + delta) & 0x07;    /* 模 8 循环 */
    }
}

/**
 * @brief 停止 — 所有相拉低 (释放电机)
 */
void stepper_stop(void)
{
    stepper_write_phases(0x00);
    ESP_LOGI(TAG, "STOP");
}
