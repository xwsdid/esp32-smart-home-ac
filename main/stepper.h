/**
 * @file  stepper.h
 * @brief 4 相步进电机驱动 — 窗帘开合控制
 *
 * 28BYJ-48 减速步进电机, ULN2003 驱动板
 * 8 拍 (half-step) 驱动, 更平滑
 *
 * 接线: IN1→GPIO7  IN2→GPIO8  IN3→GPIO9  IN4→GPIO10
 */
#ifndef STEPPER_H
#define STEPPER_H

#include <stdint.h>

/* ---- 引脚 ---- */
#define STEPPER_IN1_GPIO    7
#define STEPPER_IN2_GPIO    8
#define STEPPER_IN3_GPIO    9
#define STEPPER_IN4_GPIO    10

/* ---- 方向 ---- */
typedef enum {
    STEPPER_DIR_OPEN  = 0,  /* 开窗帘 */
    STEPPER_DIR_CLOSE = 1,  /* 关窗帘 */
} stepper_dir_t;

/* ---- API ---- */
void stepper_init(void);
void stepper_run(stepper_dir_t dir, uint32_t steps);
void stepper_stop(void);

#endif
