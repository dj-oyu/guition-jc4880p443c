#include "p4_touch.h"

#include "driver/i2c_master.h"

enum {
    TOUCH_SDA = 7,
    TOUCH_SCL = 8,
    GT911_STATUS = 0x814e,
    GT911_READY = 0x80,
    GT911_TOUCH_COUNT = 0x0f,
    TOUCH_I2C_TIMEOUT_MS = 20,
};

static i2c_master_dev_handle_t device;
static uint8_t address;

uint8_t p4_touch_address(void)
{
    return address;
}

esp_err_t p4_touch_init(void)
{
    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = TOUCH_SDA,
        .scl_io_num = TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_new_master_bus(&config, &bus);
    if (err != ESP_OK) {
        return err;
    }

    i2c_device_config_t touch = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x5d,
        .scl_speed_hz = 100000,
    };
    err = i2c_master_probe(bus, touch.device_address, TOUCH_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        touch.device_address = 0x14;
        err = i2c_master_probe(bus, touch.device_address, TOUCH_I2C_TIMEOUT_MS);
    }
    if (err == ESP_OK) {
        err = i2c_master_bus_add_device(bus, &touch, &device);
        if (err == ESP_OK) {
            address = touch.device_address;
        }
    }
    if (err != ESP_OK) {
        i2c_del_master_bus(bus);
    }
    return err;
}

esp_err_t p4_touch_read(p4_touch_sample_t *sample)
{
    const uint8_t reg[] = { GT911_STATUS >> 8, GT911_STATUS & 0xff };
    /* Status, first contact ID, X low/high, Y low/high. */
    uint8_t point[6];
    esp_err_t err = i2c_master_transmit_receive(device, reg, sizeof(reg), point, sizeof(point),
                                                TOUCH_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    if (!(point[0] & GT911_READY)) {
        return ESP_ERR_NOT_FINISHED;
    }

    const uint8_t ack[] = { reg[0], reg[1], 0 };
    err = i2c_master_transmit(device, ack, sizeof(ack), TOUCH_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    *sample = (p4_touch_sample_t){
        .pressed = (point[0] & GT911_TOUCH_COUNT) != 0,
        .x = point[2] | (point[3] << 8),
        .y = point[4] | (point[5] << 8),
    };
    return ESP_OK;
}

esp_err_t p4_touch_wake_level(bool *high)
{
    if (!device) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t reg[] = { 0x80, 0x4d };
    uint8_t mode;
    const esp_err_t error = i2c_master_transmit_receive(device, reg, sizeof(reg), &mode, 1,
                                                        TOUCH_I2C_TIMEOUT_MS);
    if (error == ESP_OK) {
        /* Module_Switch1 trigger modes: rising, falling, low, high. */
        mode &= 3;
        *high = mode == 0 || mode == 3;
    }
    return error;
}
