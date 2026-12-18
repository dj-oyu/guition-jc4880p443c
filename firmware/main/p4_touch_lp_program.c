#include <stdbool.h>
#include <stdint.h>

#include "ulp_lp_core_gpio.h"
#include "ulp_lp_core_utils.h"

enum { GT911_STATUS_HIGH = 0x81, GT911_STATUS_LOW = 0x4e, GT911_CONTACT = 0x80 };
static const lp_io_num_t sda = LP_IO_NUM_7, scl = LP_IO_NUM_8;
volatile uint32_t touch_address, touch_ready, touch_armed, touch_result;
static unsigned failures;

static bool clock_high(void)
{
    ulp_lp_core_gpio_set_level(scl, 1);
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        ulp_lp_core_delay_us(5);
        if (ulp_lp_core_gpio_get_level(scl)) {
            return true;
        }
    }
    return false;
}

static bool bit(bool value, bool *input)
{
    ulp_lp_core_gpio_set_level(sda, value);
    ulp_lp_core_delay_us(5);
    const bool clock = clock_high();
    *input = ulp_lp_core_gpio_get_level(sda);
    ulp_lp_core_gpio_set_level(scl, 0);
    return clock;
}

static bool start(void)
{
    ulp_lp_core_gpio_set_level(sda, 1);
    if (!clock_high() || !ulp_lp_core_gpio_get_level(sda)) {
        return false;
    }
    ulp_lp_core_gpio_set_level(sda, 0);
    ulp_lp_core_delay_us(5);
    ulp_lp_core_gpio_set_level(scl, 0);
    return true;
}

static void stop(void)
{
    ulp_lp_core_gpio_set_level(sda, 0);
    ulp_lp_core_delay_us(5);
    clock_high();
    ulp_lp_core_gpio_set_level(sda, 1);
    ulp_lp_core_delay_us(5);
}

static bool write_byte(uint8_t value)
{
    bool input;
    for (unsigned i = 0; i < 8; ++i, value <<= 1) {
        if (!bit((value & 0x80) != 0, &input)) {
            return false;
        }
    }
    return bit(true, &input) && !input;
}

static bool read_status(uint8_t *value)
{
    bool ok = start() && write_byte(touch_address << 1) &&
              write_byte(GT911_STATUS_HIGH) && write_byte(GT911_STATUS_LOW) &&
              start() && write_byte((touch_address << 1) | 1);
    *value = 0;
    for (unsigned i = 0; ok && i < 8; ++i) {
        bool input;
        ok = bit(true, &input);
        *value = (*value << 1) | input;
    }
    bool unused;
    ok = ok && bit(true, &unused);
    stop();
    return ok;
}

int main(void)
{
    uint8_t value;
    if (!read_status(&value)) {
        if (touch_armed && ++failures >= 5) {
            touch_result = 2;
            ulp_lp_core_wakeup_main_processor();
        }
        return 0;
    }
    failures = 0;
    touch_ready = 1;
    if (touch_armed && (value & GT911_CONTACT)) {
        const bool acknowledged = start() && write_byte(touch_address << 1) &&
                                  write_byte(GT911_STATUS_HIGH) && write_byte(GT911_STATUS_LOW) &&
                                  write_byte(0);
        stop();
        if (acknowledged && (value & 0x0f)) {
            touch_result = 1;
            ulp_lp_core_wakeup_main_processor();
        }
    }
    return 0;
}
