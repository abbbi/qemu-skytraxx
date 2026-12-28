/*
 * RAiO RA8806-style two-layer monochrome LCD controller
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef HW_AVR32_RA8806_H
#define HW_AVR32_RA8806_H

#include "hw/core/qdev.h"
#include "qom/object.h"

#define TYPE_RA8806 "ra8806"
OBJECT_DECLARE_SIMPLE_TYPE(RA8806State, RA8806)

#define RA8806_WIDTH  240
#define RA8806_HEIGHT 160

struct RA8806State {
    DeviceState parent_obj;

    struct QemuConsole *con;
    int32_t magnify;
    bool dirty;

    uint8_t bus;
    bool pin[12];
    bool have_addr;
    uint8_t addr;
    uint8_t regs[256];
    uint8_t layer[2][RA8806_WIDTH / 8 * RA8806_HEIGHT];
};

#endif /* HW_AVR32_RA8806_H */
