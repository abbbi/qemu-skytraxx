/*
 * RAiO RA8806-style two-layer monochrome LCD controller, 8080 parallel bus
 *
 * Only what the Skytraxx 2.0 firmware uses is modelled:
 *  - command cycles (RS=0) come in pairs: register number, then value
 *  - data cycles (RS=1) write display memory at the cursor (CURX 0x60 in
 *    bytes, CURY 0x70 in rows), auto-incrementing inside the active window
 *    (AWLR 0x40 .. AWRR 0x20, AWTR 0x50 .. AWBR 0x30)
 *  - MAMR (0x12) bits 1:0 select the target layer(s)
 * The two layers are shown as a 4-level grey image: layer 1 is the black
 * plane and layer 2 adds a lighter grey.
 *
 * GPIO inputs: 0-7 data D0-D7, 8 WR (latched on rising edge), 9 RS,
 * 10 CS (active high on this board), 11 RD/reset (cycle ignored when high).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "ui/console.h"
#include "ui/pixel_ops.h"
#include "hw/avr32/ra8806.h"

#define RA_MAMR 0x12
#define RA_AWRR 0x20
#define RA_AWBR 0x30
#define RA_AWLR 0x40
#define RA_AWTR 0x50
#define RA_CURX 0x60
#define RA_CURY 0x70

enum { PIN_WR = 8, PIN_RS, PIN_CS, PIN_RD, PIN_COUNT };

static void ra8806_data_write(RA8806State *s, uint8_t val)
{
    uint8_t mamr = s->regs[RA_MAMR];
    unsigned x = s->regs[RA_CURX], y = s->regs[RA_CURY];
    unsigned left = s->regs[RA_AWLR], top = s->regs[RA_AWTR];
    unsigned right = MIN(s->regs[RA_AWRR], RA8806_WIDTH / 8 - 1);
    unsigned bottom = MIN(s->regs[RA_AWBR], RA8806_HEIGHT - 1);

    if (x < RA8806_WIDTH / 8 && y < RA8806_HEIGHT) {
        unsigned off = y * (RA8806_WIDTH / 8) + x;
        if ((mamr & 3) == 0 || (mamr & 1)) {
            s->layer[0][off] = val;
        }
        if (mamr & 2) {
            s->layer[1][off] = val;
        }
        s->dirty = true;
    }

    /* auto increment inside the active window */
    if (++x > right) {
        x = left;
        if (++y > bottom) {
            y = top;
        }
    }
    s->regs[RA_CURX] = x;
    s->regs[RA_CURY] = y;
}

static void ra8806_cycle(RA8806State *s)
{
    if (!s->pin[PIN_CS] || s->pin[PIN_RD]) {
        return;
    }
    if (s->pin[PIN_RS]) {
        ra8806_data_write(s, s->bus);
        return;
    }
    if (!s->have_addr) {
        s->addr = s->bus;
        s->have_addr = true;
    } else {
        s->regs[s->addr] = s->bus;
        s->have_addr = false;
        qemu_log_mask(LOG_UNIMP, "ra8806: reg 0x%02x = 0x%02x\n",
                      s->addr, s->bus);
        s->dirty = true;
    }
}

static void ra8806_set_pin(void *opaque, int n, int level)
{
    RA8806State *s = opaque;

    if (n < 8) {
        s->bus = (s->bus & ~(1 << n)) | ((!!level) << n);
        return;
    }
    if (n == PIN_WR && level && !s->pin[PIN_WR]) {
        ra8806_cycle(s);
    }
    s->pin[n] = !!level;
    if (n == PIN_CS && !level) {
        s->have_addr = false;
    }
}

static bool ra8806_update_display(void *opaque)
{
    RA8806State *s = opaque;
    DisplaySurface *surface = qemu_console_surface(s->con);
    static const uint8_t shade[4] = { 0xc8, 0x90, 0x20, 0x10 };
    int bpp, mag = s->magnify;
    uint8_t *dest;

    if (!s->dirty) {
        return true;
    }
    s->dirty = false;
    bpp = surface_bits_per_pixel(surface);
    if (bpp != 32) {
        return true;
    }
    dest = surface_data(surface);
    for (int y = 0; y < RA8806_HEIGHT; y++) {
        for (int x = 0; x < RA8806_WIDTH; x++) {
            unsigned off = y * (RA8806_WIDTH / 8) + x / 8;
            int bit = 7 - (x & 7);
            int l1 = (s->layer[0][off] >> bit) & 1;
            int l2 = (s->layer[1][off] >> bit) & 1;
            uint8_t g = shade[(l1 << 1) | l2];
            uint32_t col = rgb_to_pixel32(g, g + 8, g - 8 > 0 ? g - 8 : 0);

            for (int dy = 0; dy < mag; dy++) {
                uint32_t *p = (uint32_t *)(dest +
                    ((y * mag + dy) * RA8806_WIDTH * mag + x * mag) * 4);
                for (int dx = 0; dx < mag; dx++) {
                    p[dx] = col;
                }
            }
        }
    }
    qemu_console_update(s->con, 0, 0, RA8806_WIDTH * mag, RA8806_HEIGHT * mag);
    return true;
}

static void ra8806_invalidate_display(void *opaque)
{
    RA8806State *s = opaque;

    s->dirty = true;
}

static const GraphicHwOps ra8806_ops = {
    .invalidate = ra8806_invalidate_display,
    .gfx_update = ra8806_update_display,
};

static void ra8806_realize(DeviceState *dev, Error **errp)
{
    RA8806State *s = RA8806(dev);

    if (s->magnify < 1) {
        s->magnify = 1;
    }
    s->con = qemu_graphic_console_create(dev, 0, &ra8806_ops, s);
    qemu_console_resize(s->con, RA8806_WIDTH * s->magnify,
                        RA8806_HEIGHT * s->magnify);
    qdev_init_gpio_in(dev, ra8806_set_pin, PIN_COUNT);
}

static void ra8806_reset(DeviceState *dev)
{
    RA8806State *s = RA8806(dev);

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[RA_AWRR] = RA8806_WIDTH / 8 - 1;
    s->regs[RA_AWBR] = RA8806_HEIGHT - 1;
    s->have_addr = false;
    s->dirty = true;
}

static const Property ra8806_props[] = {
    DEFINE_PROP_INT32("magnify", RA8806State, magnify, 3),
};

static void ra8806_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ra8806_realize;
    device_class_set_legacy_reset(dc, ra8806_reset);
    device_class_set_props(dc, ra8806_props);
}

static const TypeInfo ra8806_info = {
    .name          = TYPE_RA8806,
    .parent        = TYPE_DEVICE,
    .instance_size = sizeof(RA8806State),
    .class_init    = ra8806_class_init,
};

static void ra8806_register_types(void)
{
    type_register_static(&ra8806_info);
}

type_init(ra8806_register_types)
