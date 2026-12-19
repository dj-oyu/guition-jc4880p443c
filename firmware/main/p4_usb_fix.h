#pragma once
/* Put before usb_serial_jtag.c of ESP-IDF (CMakeLists.txt). Its function writes each byte to the USB
 * FIFO by changing a bit field, which first reads the register, and a read takes a received byte out
 * of the other FIFO. So every answer sent while packets came in damaged one of them. ESP-IDF 6.2
 * writes the whole register, as here. */
#include "hal/usb_serial_jtag_ll.h"

static inline int p4_usb_write_txfifo(const uint8_t *buf, uint32_t wr_len)
{
    uint32_t i = 0;
    for (; i < wr_len && USB_SERIAL_JTAG.ep1_conf.serial_in_ep_data_free; ++i) {
        USB_SERIAL_JTAG.ep1.val = buf[i];
    }
    return (int)i;
}
#define usb_serial_jtag_ll_write_txfifo p4_usb_write_txfifo
