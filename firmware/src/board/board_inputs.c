/*
 * BearPi-Pico H3863 板级传感器 GPIO 驱动（DHT11 温湿度 + 槽型光耦门磁）。
 *
 * 硬件引脚映射（可通过 firmware/config/board.local.h 覆盖）：
 *   - DHT11 DATA：GPIO_12（开启内部上拉兜底，单总线双向切换）
 *   - 槽型光耦 OUT：GPIO_11（模块自带推挽输出，关闭内部上下拉）
 *
 * 中断屏蔽时长控制：
 *   DHT11 读取分为两段：
 *   1. 18 ms 主机拉低启动信号：在开中断状态下执行，不阻碍 Wi-Fi 与系统时钟中断响应；
 *   2. 40 位数据微秒级脉冲采样（约 3~4 ms）：仅在此短窗口内调用 osal_irq_lock() 关中断，
 *      确保每比特 26~70 us 的高电平脉宽不被抢占打断，且任何超时分支都会经 done 标签立即恢复中断。
 */

#include "tracker.h"
#include "driver/gpio.h"
#include "driver/pinctrl.h"
#include "soc_osal.h"
#include "systick.h"
#include "platform_core.h"

#if defined(__has_include) && __has_include("board.local.h")
#include "board.local.h"
#endif

#ifndef DHT11_PIN
#define DHT11_PIN GPIO_12
#endif
#ifndef OPTO_PIN
#define OPTO_PIN GPIO_11
#endif

#define DHT11_START_LOW_US     18000u // 主机启动信号拉低时长：18 ms
#define DHT11_EDGE_TIMEOUT_US  120u   // 单次电平边沿等待超时上限：120 us（防传感器拔出死等）
#define DHT11_BIT_THRESHOLD_US 45u    // 高电平脉宽判定阈值：~26us 为 0，~70us 为 1，取中值 45us

static bool configure_input_pin(pin_t pin, pin_pull_t pull)
{
    return uapi_pin_set_mode(pin, PIN_MODE_0) == ERRCODE_SUCC &&
           uapi_pin_set_pull(pin, pull) == ERRCODE_SUCC &&
           uapi_gpio_set_dir(pin, GPIO_DIRECTION_INPUT) == ERRCODE_SUCC;
}

bool board_inputs_init(void)
{
    uapi_pin_init();
    uapi_gpio_init();
    // DHT11 DATA 启用内部上拉作为兜底（裸传感器仍建议外接 4.7k~10k 上拉电阻）
    return configure_input_pin(DHT11_PIN, PIN_PULL_TYPE_UP) &&
           configure_input_pin(OPTO_PIN, PIN_PULL_TYPE_DISABLE);
}

// 带微秒超时的电平等待：在规定时间内等到目标电平返回 true，超时返回 false。
static bool wait_pin_level(pin_t pin, gpio_level_t expected)
{
    uint64_t deadline = uapi_systick_get_us() + DHT11_EDGE_TIMEOUT_US;
    while (uapi_gpio_get_val(pin) != expected) {
        if (uapi_systick_get_us() >= deadline) {
            return false;
        }
    }
    return true;
}

bool board_read_dht11(void *context, uint8_t frame[5])
{
    (void)context;

    // 阶段 1（开中断）：主机拉低总线 18~20ms 唤醒 DHT11。
    // LiteOS 100Hz 节拍下 osal_msleep(10) 休眠 1~2 tick（10~20ms，避免 osal_msleep(18) 拉长到 30ms），
    // 让出 CPU 后再用微秒计时补齐至 18000us。
    if (uapi_gpio_set_dir(DHT11_PIN, GPIO_DIRECTION_OUTPUT) != ERRCODE_SUCC ||
        uapi_gpio_set_val(DHT11_PIN, GPIO_LEVEL_LOW) != ERRCODE_SUCC) {
        return false;
    }
    uint64_t low_start_us = uapi_systick_get_us();
    osal_msleep(10);
    uint64_t elapsed_us = uapi_systick_get_us() - low_start_us;
    if (elapsed_us < DHT11_START_LOW_US) {
        uapi_systick_delay_us((uint32_t)(DHT11_START_LOW_US - elapsed_us));
    }
    if (uapi_gpio_set_dir(DHT11_PIN, GPIO_DIRECTION_INPUT) != ERRCODE_SUCC) {
        return false;
    }

    // 阶段 2（关中断临界区）：接收从机应答（80us 低 + 80us 高）与 40 位数据（MSB 在前）
    unsigned irq_key = osal_irq_lock();
    bool success = false;

    if (!wait_pin_level(DHT11_PIN, GPIO_LEVEL_LOW) ||
        !wait_pin_level(DHT11_PIN, GPIO_LEVEL_HIGH) ||
        !wait_pin_level(DHT11_PIN, GPIO_LEVEL_LOW)) {
        goto done;
    }

    for (unsigned bit = 0; bit < 40; ++bit) {
        // 每位数据以约 50us 低电平开头，随后高电平持续时长区分 0 与 1
        if (!wait_pin_level(DHT11_PIN, GPIO_LEVEL_HIGH)) {
            goto done;
        }
        uint64_t high_start_us = uapi_systick_get_us();
        if (!wait_pin_level(DHT11_PIN, GPIO_LEVEL_LOW)) {
            goto done;
        }
        bool is_one = (uapi_systick_get_us() - high_start_us) >= DHT11_BIT_THRESHOLD_US;
        frame[bit / 8] = (uint8_t)((frame[bit / 8] << 1) | (is_one ? 1u : 0u));
    }
    success = true;

done:
    osal_irq_restore(irq_key);
    return success;
}

int board_read_opto(void)
{
    return (int)uapi_gpio_get_val(OPTO_PIN);
}
