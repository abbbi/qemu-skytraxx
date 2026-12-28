/*
 * AT32UC3A GPIO controller
 *
 * GPIO outputs: pin n is unnamed output n (level of the pin when driven by
 * the GPIO module). GPIO inputs: unnamed input n drives pin n from outside.
 * sysbus IRQ k is the interrupt line for pins 8k..8k+7.
 * Undriven input pins read as 1 when the pull-up is enabled, else 0.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/irq.h"
#include "hw/avr32/uc3a.h"

enum {
    GPIO_GPER = 0x00, GPIO_PMR0 = 0x10, GPIO_PMR1 = 0x20, GPIO_ODER = 0x40,
    GPIO_OVR = 0x50, GPIO_PVR = 0x60, GPIO_PUER = 0x70, GPIO_ODMER = 0x80,
    GPIO_IER = 0x90, GPIO_IMR0 = 0xa0, GPIO_IMR1 = 0xb0, GPIO_GFER = 0xc0,
    GPIO_IFR = 0xd0,
};

static uint32_t *gpio_reg(UC3AGpioPort *p, uint32_t reg)
{
    switch (reg) {
    case GPIO_GPER:  return &p->gper;
    case GPIO_PMR0:  return &p->pmr0;
    case GPIO_PMR1:  return &p->pmr1;
    case GPIO_ODER:  return &p->oder;
    case GPIO_OVR:   return &p->ovr;
    case GPIO_PUER:  return &p->puer;
    case GPIO_ODMER: return &p->odmer;
    case GPIO_IER:   return &p->ier;
    case GPIO_IMR0:  return &p->imr0;
    case GPIO_IMR1:  return &p->imr1;
    case GPIO_GFER:  return &p->gfer;
    case GPIO_IFR:   return &p->ifr;
    default:         return NULL;
    }
}

static uint32_t gpio_pvr(UC3AGpioPort *p)
{
    uint32_t out_en = p->gper & p->oder;
    uint32_t in = (p->in & p->in_driven) | (p->puer & ~p->in_driven);

    return (p->ovr & out_en) | (in & ~out_en);
}

static void gpio_update(UC3AGpioState *s, int port)
{
    UC3AGpioPort *p = &s->port[port];
    uint32_t pvr = gpio_pvr(p);
    uint32_t changed = pvr ^ p->last_pvr;
    uint32_t out_en = p->gper & p->oder;

    /* Interrupts on input edges */
    for (int i = 0; i < 32; i++) {
        uint32_t bit = 1u << i;
        int mode;
        bool rising;

        if (!(changed & bit) || !(p->ier & bit)) {
            continue;
        }
        mode = ((p->imr1 & bit) ? 2 : 0) | ((p->imr0 & bit) ? 1 : 0);
        rising = pvr & bit;
        if (mode == 0 || (mode == 1 && rising) || (mode == 2 && !rising)) {
            p->ifr |= bit;
        }
    }

    /* Output pins */
    for (int i = 0; i < 32; i++) {
        uint32_t bit = 1u << i;
        if ((changed & bit) && (out_en & bit)) {
            qemu_set_irq(s->out[port * 32 + i], !!(pvr & bit));
        }
    }
    p->last_pvr = pvr;

    for (int k = 0; k < 4; k++) {
        uint32_t mask = 0xffu << (8 * k);
        qemu_set_irq(s->irq[port * 4 + k], !!(p->ifr & p->ier & mask));
    }
}

static uint64_t uc3a_gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3AGpioState *s = opaque;
    int port = addr / 0x100;
    uint32_t reg = addr & 0xf0;
    uint32_t *r;

    if (port >= UC3A_GPIO_PORTS) {
        return 0;
    }
    if (reg == GPIO_PVR) {
        return gpio_pvr(&s->port[port]);
    }
    r = gpio_reg(&s->port[port], reg);
    return r ? *r : 0;
}

static void uc3a_gpio_write(void *opaque, hwaddr addr, uint64_t val64,
                            unsigned size)
{
    UC3AGpioState *s = opaque;
    int port = addr / 0x100;
    uint32_t reg = addr & 0xf0;
    uint32_t val = val64;
    uint32_t *r;

    if (port >= UC3A_GPIO_PORTS) {
        return;
    }
    r = gpio_reg(&s->port[port], reg);
    if (!r) {
        return;
    }
    switch (addr & 0xc) {
    case 0x0:
        if (reg != GPIO_IFR) {
            *r = val;
        }
        break;
    case 0x4:
        if (reg != GPIO_IFR) {
            *r |= val;
        }
        break;
    case 0x8:
        *r &= ~val;
        break;
    case 0xc:
        if (reg != GPIO_IFR) {
            *r ^= val;
        }
        break;
    }
    gpio_update(s, port);
}

static const MemoryRegionOps uc3a_gpio_ops = {
    .read = uc3a_gpio_read,
    .write = uc3a_gpio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_gpio_set_input(void *opaque, int n, int level)
{
    UC3AGpioState *s = opaque;
    UC3AGpioPort *p = &s->port[n / 32];
    uint32_t bit = 1u << (n % 32);

    p->in_driven |= bit;
    if (level) {
        p->in |= bit;
    } else {
        p->in &= ~bit;
    }
    gpio_update(s, n / 32);
}

static void uc3a_gpio_reset(DeviceState *dev)
{
    UC3AGpioState *s = UC3A_GPIO(dev);

    for (int i = 0; i < UC3A_GPIO_PORTS; i++) {
        UC3AGpioPort *p = &s->port[i];
        uint32_t in = p->in, driven = p->in_driven;

        memset(p, 0, sizeof(*p));
        p->gper = 0xffffffff;   /* GPIO enabled on all pins after reset */
        p->in = in;
        p->in_driven = driven;
        p->last_pvr = gpio_pvr(p);
    }
}

static void uc3a_gpio_init(Object *obj)
{
    UC3AGpioState *s = UC3A_GPIO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_gpio_ops, s, TYPE_UC3A_GPIO,
                          0x400);
    sysbus_init_mmio(sbd, &s->mmio);
    for (int i = 0; i < UC3A_GPIO_IRQS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    qdev_init_gpio_out(DEVICE(obj), s->out, UC3A_GPIO_PINS);
    qdev_init_gpio_in(DEVICE(obj), uc3a_gpio_set_input, UC3A_GPIO_PINS);
}

static void uc3a_gpio_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), uc3a_gpio_reset);
}

static const TypeInfo uc3a_gpio_info = {
    .name          = TYPE_UC3A_GPIO,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3AGpioState),
    .instance_init = uc3a_gpio_init,
    .class_init    = uc3a_gpio_class_init,
};

static void uc3a_gpio_register_types(void)
{
    type_register_static(&uc3a_gpio_info);
}

type_init(uc3a_gpio_register_types)
