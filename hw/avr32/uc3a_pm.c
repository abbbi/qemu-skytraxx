/*
 * AT32UC3A Power Manager (clock generation part)
 *
 * Oscillators and PLLs lock instantly. The resulting main and PBA clock
 * frequencies are computed so that timers run at the right speed.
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
#include "hw/core/qdev-properties.h"
#include "hw/avr32/uc3a.h"

#define PM_MCCTRL  0x00
#define PM_CKSEL   0x04
#define PM_PLL0    0x20
#define PM_PLL1    0x24
#define PM_IER     0x40
#define PM_IDR     0x44
#define PM_IMR     0x48
#define PM_ISR     0x4c
#define PM_ICR     0x50
#define PM_POSCSR  0x54

/* LOCK0 LOCK1 CKRDY MSKRDY OSC0RDY OSC1RDY OSC32RDY */
#define PM_POSCSR_ALL_READY 0x000003e3

#define UC3A_SLOW_RC_HZ 115000

static uint64_t uc3a_pm_pll_hz(UC3APmState *s, uint32_t pll)
{
    uint32_t mul = (pll >> 16) & 0xf;
    uint32_t div = (pll >> 8) & 0xf;
    uint64_t fosc = (pll & (1 << 1)) ? s->osc1_hz : s->osc0_hz;
    uint64_t fvco;

    if (!(pll & 1)) {
        return 0;
    }
    fvco = div ? fosc * (mul + 1) / div : 2 * fosc * (mul + 1);
    /* PLLOPT[1]: divide output by two */
    return (pll & (1 << 3)) ? fvco / 2 : fvco;   /* PLLOPT[1] */
}

uint64_t uc3a_pm_get_main_hz(UC3APmState *s)
{
    switch (s->regs[PM_MCCTRL >> 2] & 3) {
    case 1:
        return s->osc0_hz;
    case 2: {
        uint64_t hz = uc3a_pm_pll_hz(s, s->regs[PM_PLL0 >> 2]);
        return hz ? hz : UC3A_SLOW_RC_HZ;
    }
    default:
        return UC3A_SLOW_RC_HZ;
    }
}

uint64_t uc3a_pm_get_pba_hz(UC3APmState *s)
{
    uint32_t cksel = s->regs[PM_CKSEL >> 2];
    uint64_t hz = uc3a_pm_get_main_hz(s);

    if (cksel & (1 << 23)) {
        hz >>= ((cksel >> 16) & 7) + 1;
    }
    return hz ? hz : UC3A_SLOW_RC_HZ;
}

static void uc3a_pm_update_irq(UC3APmState *s)
{
    qemu_set_irq(s->irq, !!(s->regs[PM_IMR >> 2] & PM_POSCSR_ALL_READY));
}

static uint64_t uc3a_pm_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3APmState *s = opaque;

    switch (addr) {
    case PM_ISR:
    case PM_POSCSR:
        return PM_POSCSR_ALL_READY;
    default:
        return s->regs[addr >> 2];
    }
}

static void uc3a_pm_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    UC3APmState *s = opaque;

    switch (addr) {
    case PM_IER:
        s->regs[PM_IMR >> 2] |= val;
        break;
    case PM_IDR:
        s->regs[PM_IMR >> 2] &= ~val;
        break;
    case PM_ICR:
    case PM_ISR:
    case PM_POSCSR:
        break;
    default:
        s->regs[addr >> 2] = val;
        break;
    }
    if (addr == PM_MCCTRL || addr == PM_CKSEL || addr == PM_PLL0) {
        qemu_log_mask(LOG_UNIMP, "uc3a.pm: main clock %" PRIu64
                      " Hz, PBA %" PRIu64 " Hz\n",
                      uc3a_pm_get_main_hz(s), uc3a_pm_get_pba_hz(s));
    }
    uc3a_pm_update_irq(s);
}

static const MemoryRegionOps uc3a_pm_ops = {
    .read = uc3a_pm_read,
    .write = uc3a_pm_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_pm_reset(DeviceState *dev)
{
    UC3APmState *s = UC3A_PM(dev);

    memset(s->regs, 0, sizeof(s->regs));
    /* All module clocks enabled after reset */
    s->regs[0x08 >> 2] = 0x00000003;
    s->regs[0x0c >> 2] = 0x0000ffff;
    s->regs[0x10 >> 2] = 0x0000ffff;
    s->regs[0x14 >> 2] = 0x0000ffff;
}

static void uc3a_pm_init(Object *obj)
{
    UC3APmState *s = UC3A_PM(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_pm_ops, s, TYPE_UC3A_PM, 0x100);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
}

static const Property uc3a_pm_props[] = {
    DEFINE_PROP_UINT32("osc0-hz", UC3APmState, osc0_hz, 12000000),
    DEFINE_PROP_UINT32("osc1-hz", UC3APmState, osc1_hz, 0),
};

static void uc3a_pm_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, uc3a_pm_reset);
    device_class_set_props(dc, uc3a_pm_props);
}

static const TypeInfo uc3a_pm_info = {
    .name          = TYPE_UC3A_PM,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3APmState),
    .instance_init = uc3a_pm_init,
    .class_init    = uc3a_pm_class_init,
};

static void uc3a_pm_register_types(void)
{
    type_register_static(&uc3a_pm_info);
}

type_init(uc3a_pm_register_types)
