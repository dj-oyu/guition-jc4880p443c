#include "p4_device_catalog.h"

#include <string.h>

// Connector references and net names are from JC4880P443 V1.0. The drawing
// identifies connectors even on assemblies that may not populate them.
#define CONNECTOR(ref, id, use) \
    {.name = ref, .path = P4_DEVICE_ROOT "/" id, .role = "connector", .function = use, \
     .gpio = -1, .millivolts = -1}

static const probe_device_t connectors[] = {
    CONNECTOR("JP1", "jp1", "26-pin expansion header"),
    CONNECTOR("USB2", "usb2", "USB-C full-speed USB and USB5V_IN"),
    CONNECTOR("USB3", "usb3", "USB-C high-speed USB and USB5V_IN"),
    CONNECTOR("CN1", "cn1", "Speaker output from NS4150"),
    CONNECTOR("CN2", "cn2", "Power input and P4 UART0"),
    CONNECTOR("CN3", "cn3", "3.3 V and shared ES_I2C bus"),
    CONNECTOR("CN4", "cn4", "Battery BAT+ / BAT-"),
    CONNECTOR("FPC1", "fpc1", "DSI display, backlight and touch"),
    CONNECTOR("FPC2", "fpc2", "CSI camera and shared ES_I2C bus"),
    CONNECTOR("J1", "j1", "TF/microSD slot"),
    CONNECTOR("J4", "j4", "RS-485 Ao / Bo, USB5V_IN and ground"),
    CONNECTOR("J5", "j5", "UART signals RX1 / TX1 on the logic side of the RS-485 circuit"),
};

#define JP1(num, label, net, kind, use, p4, mv, value, alias) \
    {.pin = num, .path = P4_JP1_PATH "/" label, .signal = net, .role = kind, .function = use, \
     .gpio = p4, .millivolts = mv, .value_path = value, .probe = alias}
#define RAIL(num, label, net, kind, mv) JP1(num, label, net, kind, NULL, -1, mv, NULL, NULL)
#define GPIO(num, label, line, use) JP1(num, label, "GPIO" #line, "p4_gpio", use, line, -1, NULL, NULL)
#define INPUT(num, label, line, use, alias) \
    JP1(num, label, "GPIO" #line, "p4_gpio", use, line, -1, P4_JP1_PATH "/" label "/value", alias)
#define SIGNAL(num, label, net, kind, use) JP1(num, label, net, kind, use, -1, -1, NULL, NULL)

static const probe_device_t jp1[] = {
    RAIL(1, "01", "VCC3V3", "power", 3300),
    RAIL(2, "02", "VCC5V", "power", 5000),
    RAIL(3, "03", "VCC3V3", "power", 3300),
    RAIL(4, "04", "VCC5V", "power", 5000),
    RAIL(5, "05", "GND", "ground", 0),
    RAIL(6, "06", "GND", "ground", 0),
    INPUT(7, "07", 52, "MDIO on schematic", "probe0"),
    GPIO(8, "08", 33, NULL),
    INPUT(9, "09", 51, "PHY_RSTN on schematic", "probe1"),
    GPIO(10, "10", 31, "MDC on schematic"),
    GPIO(11, "11", 50, "RMII_CLK on schematic"),
    GPIO(12, "12", 30, "RMII_RXD1 on schematic"),
    GPIO(13, "13", 49, "RMII_TXEN on schematic"),
    GPIO(14, "14", 29, "RMII_RXD0 on schematic"),
    GPIO(15, "15", 35, "BOOTMODE / RMII_TXD1 on schematic"),
    RAIL(16, "16", "GND", "ground", 0),
    GPIO(17, "17", 34, "RMII_TXD0 on schematic"),
    RAIL(18, "18", "VCC3V3", "power", 3300),
    GPIO(19, "19", 32, NULL),
    SIGNAL(20, "20", "C6_U0RXD", "c6_uart", "ESP32-C6 UART0 RX"),
    GPIO(21, "21", 28, "RMII_RXDV on schematic"),
    SIGNAL(22, "22", "C6_U0TXD", "c6_uart", "ESP32-C6 UART0 TX"),
    JP1(23, "23", "ES_I2C_SDA", "shared_i2c", "Codec / touch / camera / CN3 bus", 7, -1, NULL, NULL),
    SIGNAL(24, "24", "C6_IO9", "c6_gpio", "ESP32-C6 GPIO9"),
    JP1(25, "25", "ES_I2C_SCL", "shared_i2c", "Codec / touch / camera / CN3 bus", 8, -1, NULL, NULL),
    SIGNAL(26, "26", "C6_CHIP_PU", "c6_control", "ESP32-C6 chip enable"),
};

const probe_device_t *p4_device_list(const char *path, size_t *count)
{
    if (!path || !strcmp(path, P4_DEVICE_ROOT)) {
        *count = sizeof(connectors) / sizeof(connectors[0]);
        return connectors;
    }
    if (!strcmp(path, P4_JP1_PATH)) {
        *count = sizeof(jp1) / sizeof(jp1[0]);
        return jp1;
    }
    // Other connector directories present their schematic metadata.
    for (size_t i = 0; i < sizeof(connectors) / sizeof(connectors[0]); ++i) {
        if (!strcmp(path, connectors[i].path)) {
            *count = 1;
            return &connectors[i];
        }
    }
    *count = 0;
    return NULL;
}
