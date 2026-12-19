#include "tracker.h"
#include "driver/gpio.h"
#include "driver/pinctrl.h"
#include "soc_osal.h"
#include "systick.h"
#include "platform_core.h"

// BearPi-Pico H3863 GPIO numbers as wired by the user.
#define DHT11_PIN GPIO_12
#define OPTO_PIN GPIO_11

#define DHT11_START_US 18000u
#define DHT11_EDGE_TIMEOUT_US 120u
#define DHT11_BIT_THRESHOLD_US 45u

static bool input_pin(pin_t pin, pin_pull_t pull)
{
    return uapi_pin_set_mode(pin, PIN_MODE_0) == ERRCODE_SUCC &&
           uapi_pin_set_pull(pin, pull) == ERRCODE_SUCC &&
           uapi_gpio_set_dir(pin, GPIO_DIRECTION_INPUT) == ERRCODE_SUCC;
}

bool board_inputs_init(void)
{
    uapi_pin_init();
    uapi_gpio_init();
    // DHT DATA uses an internal pull-up as a fallback; retain an external
    // pull-up on bare sensors. The optocoupler module drives its OUT pin.
    if (uapi_pin_set_mode(DHT11_PIN, PIN_MODE_0) != ERRCODE_SUCC ||
        uapi_pin_set_pull(DHT11_PIN, PIN_PULL_TYPE_UP) != ERRCODE_SUCC ||
        uapi_gpio_set_dir(DHT11_PIN, GPIO_DIRECTION_INPUT) != ERRCODE_SUCC ||
        !input_pin(OPTO_PIN, PIN_PULL_TYPE_DISABLE)) {
        return false;
    }
    return true;
}

static bool wait_level(pin_t pin, gpio_level_t expected)
{
    uint64_t deadline = uapi_systick_get_us() + DHT11_EDGE_TIMEOUT_US;
    while (uapi_gpio_get_val(pin) != expected) {
        if (uapi_systick_get_us() >= deadline) return false;
    }
    return true;
}

bool board_read_dht11(void *context, uint8_t frame[5])
{
    (void)context;
    if (!frame) return false;
    for (unsigned i = 0; i < 5; ++i) frame[i] = 0;
    if (uapi_gpio_set_dir(DHT11_PIN, GPIO_DIRECTION_OUTPUT) != ERRCODE_SUCC ||
        uapi_gpio_set_val(DHT11_PIN, GPIO_LEVEL_LOW) != ERRCODE_SUCC) {
        return false;
    }
    uapi_systick_delay_us(DHT11_START_US);
    if (uapi_gpio_set_dir(DHT11_PIN, GPIO_DIRECTION_INPUT) != ERRCODE_SUCC) return false;

    // Keep the short response and 40-bit timing window stable against task/ISR
    // preemption. The bounded critical section lasts only for one DHT11 frame.
    unsigned key = osal_irq_lock();
    bool success = false;
    if (!wait_level(DHT11_PIN, GPIO_LEVEL_LOW) ||
        !wait_level(DHT11_PIN, GPIO_LEVEL_HIGH) ||
        !wait_level(DHT11_PIN, GPIO_LEVEL_LOW)) goto done;
    for (unsigned bit = 0; bit < 40; ++bit) {
        if (!wait_level(DHT11_PIN, GPIO_LEVEL_HIGH)) goto done;
        uint64_t started = uapi_systick_get_us();
        if (!wait_level(DHT11_PIN, GPIO_LEVEL_LOW)) goto done;
        bool one = uapi_systick_get_us() - started >= DHT11_BIT_THRESHOLD_US;
        frame[bit / 8] = (uint8_t)((frame[bit / 8] << 1) | (one ? 1u : 0u));
    }
    success = true;
done:
    osal_irq_restore(key);
    return success;
}

int board_read_opto(void)
{
    return (int)uapi_gpio_get_val(OPTO_PIN);
}
