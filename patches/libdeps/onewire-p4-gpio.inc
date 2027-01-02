// Host-only staged OneWire 2.3.8 override. Preserve upstream critical
// sections, timing and pin macros. P4 exposes structured GPIO registers.
#include "hal/gpio_ll.h"
#include "driver/gpio.h"

static inline __attribute__((always_inline)) IO_REG_TYPE directRead(IO_REG_TYPE pin) {
    return GPIO_IS_VALID_GPIO(pin) ? gpio_ll_get_level(GPIO_LL_GET_HW(0), pin) : 0;
}
static inline __attribute__((always_inline)) void directWriteLow(IO_REG_TYPE pin) {
    if (GPIO_IS_VALID_OUTPUT_GPIO(pin)) gpio_ll_set_level(GPIO_LL_GET_HW(0), pin, 0);
}
static inline __attribute__((always_inline)) void directWriteHigh(IO_REG_TYPE pin) {
    if (GPIO_IS_VALID_OUTPUT_GPIO(pin)) gpio_ll_set_level(GPIO_LL_GET_HW(0), pin, 1);
}
static inline __attribute__((always_inline)) void directModeInput(IO_REG_TYPE pin) {
    if (GPIO_IS_VALID_OUTPUT_GPIO(pin)) gpio_ll_output_disable(GPIO_LL_GET_HW(0), pin);
}
static inline __attribute__((always_inline)) void directModeOutput(IO_REG_TYPE pin) {
    if (GPIO_IS_VALID_OUTPUT_GPIO(pin)) gpio_ll_output_enable(GPIO_LL_GET_HW(0), pin);
}
