/*
 * AT32UC3A Timer/Counter (3 channels)
 *
 * The counter is derived from the virtual clock. Supported: waveform
 * mode WAVSEL 0 (up) and 2 (up, reset on RC), capture mode with or without
 * CPCTRG. Up/down modes count up only. Status flags: COVFS, CPAS, CPBS,
 * CPCS. External clocks and capture inputs are not modelled.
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

#define TC_CCR 0x00
#define TC_CMR 0x04
#define TC_CV  0x10
#define TC_RA  0x14
#define TC_RB  0x18
#define TC_RC  0x1c
#define TC_SR  0x20
#define TC_IER 0x24
#define TC_IDR 0x28
#define TC_IMR 0x2c
#define TC_BCR 0xc0
#define TC_BMR 0xc4
#define TC_VERSION 0xfc

#define CCR_CLKEN  (1 << 0)
#define CCR_CLKDIS (1 << 1)
#define CCR_SWTRG  (1 << 2)

#define SR_COVFS  (1 << 0)
#define SR_CPAS   (1 << 2)
#define SR_CPBS   (1 << 3)
#define SR_CPCS   (1 << 4)
#define SR_CLKSTA (1 << 16)

#define CMR_WAVE   (1 << 15)
#define CMR_CPCTRG (1 << 14)
#define CMR_CPCSTOP (1 << 6)
#define CMR_CPCDIS (1 << 7)

#define TC_MIN_PERIOD_NS 2000

static uint64_t tc_clock_hz(UC3ATcChannel *c)
{
    uint64_t pba = c->tc->pm ? uc3a_pm_get_pba_hz(c->tc->pm) : 12000000;

    switch (c->cmr & 7) {
    case 0:
        return 32768;
    case 1:
        return pba / 2;
    case 2:
        return pba / 8;
    case 3:
        return pba / 32;
    case 4:
        return pba / 128;
    default:
        return 0;  /* external clock: not modelled */
    }
}

static bool tc_rc_resets(UC3ATcChannel *c)
{
    if (c->cmr & CMR_WAVE) {
        return ((c->cmr >> 13) & 3) == 2 || ((c->cmr >> 13) & 3) == 3;
    }
    return c->cmr & CMR_CPCTRG;
}

/* Counter period in ticks: counts 0..top then wraps to 0 */
static uint64_t tc_period(UC3ATcChannel *c)
{
    if (tc_rc_resets(c)) {
        return (uint64_t)c->rc + 1;
    }
    return 0x10000;
}

static uint64_t tc_ticks_since_base(UC3ATcChannel *c, int64_t now)
{
    uint64_t hz = tc_clock_hz(c);

    if (!c->running || !hz) {
        return 0;
    }
    return muldiv64(now - c->base_ns, hz, NANOSECONDS_PER_SECOND);
}

/* Bring base_cnt up to date and set the status flags for passed events */
static void tc_sync(UC3ATcChannel *c, int64_t now)
{
    uint64_t ticks = tc_ticks_since_base(c, now);
    uint64_t period = tc_period(c);
    uint64_t hz = tc_clock_hz(c);
    uint64_t start = c->base_cnt;
    uint64_t end = start + ticks;

    if (!c->running || !hz || !ticks) {
        return;
    }

    /* Compare events crossed in [start+1, end], modulo the period */
    struct { uint32_t val; uint32_t flag; } cmp[] = {
        { c->ra, SR_CPAS }, { c->rb, SR_CPBS }, { c->rc, SR_CPCS },
    };
    for (int i = 0; i < 3; i++) {
        if (cmp[i].val >= period) {
            continue;
        }
        if (ticks >= period) {
            c->sr |= cmp[i].flag;
        } else {
            uint64_t next = cmp[i].val > start ? cmp[i].val : cmp[i].val + period;
            if (next <= end) {
                c->sr |= cmp[i].flag;
            }
        }
    }
    if (end >= period) {
        if (!tc_rc_resets(c)) {
            c->sr |= SR_COVFS;
        }
        if ((c->cmr & CMR_WAVE) && (c->cmr & (CMR_CPCSTOP | CMR_CPCDIS)) &&
            (c->sr & SR_CPCS)) {
            c->running = false;
            if (c->cmr & CMR_CPCDIS) {
                c->sr &= ~SR_CLKSTA;
            }
        }
    }

    /* Advance base by whole ticks so no fractional time is lost */
    c->base_ns += muldiv64(ticks, NANOSECONDS_PER_SECOND, hz);
    c->base_cnt = end % period;
}

static void tc_update_irq(UC3ATcChannel *c)
{
    qemu_set_irq(c->irq, !!(c->sr & c->imr & 0xff));
}

/* Arm the QEMU timer for the next event that has its interrupt enabled */
static void tc_schedule(UC3ATcChannel *c)
{
    uint64_t hz = tc_clock_hz(c);
    uint64_t period = tc_period(c);
    uint64_t next = UINT64_MAX;
    int64_t ns;

    timer_del(c->timer);
    if (!c->running || !hz || !(c->imr & (SR_COVFS | SR_CPAS | SR_CPBS | SR_CPCS))) {
        return;
    }
    struct { uint32_t val; uint32_t flag; } cmp[] = {
        { c->ra, SR_CPAS }, { c->rb, SR_CPBS }, { c->rc, SR_CPCS },
        { (uint32_t)period, SR_COVFS },
    };
    for (int i = 0; i < 4; i++) {
        uint64_t t;
        if (!(c->imr & cmp[i].flag) || cmp[i].val > period) {
            continue;
        }
        t = cmp[i].val > c->base_cnt ? cmp[i].val - c->base_cnt
                                     : cmp[i].val + period - c->base_cnt;
        next = MIN(next, t);
    }
    if (next == UINT64_MAX) {
        return;
    }
    ns = muldiv64(next, NANOSECONDS_PER_SECOND, hz);
    timer_mod(c->timer, c->base_ns + MAX(ns, TC_MIN_PERIOD_NS));
}

static void tc_timer_cb(void *opaque)
{
    UC3ATcChannel *c = opaque;

    tc_sync(c, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    tc_update_irq(c);
    tc_schedule(c);
}

static void tc_restart(UC3ATcChannel *c, int64_t now)
{
    c->base_ns = now;
    c->base_cnt = 0;
}

static uint64_t uc3a_tc_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3ATcState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    UC3ATcChannel *c;
    uint32_t val;

    if (addr >= TC_BCR) {
        return addr == TC_VERSION ? 0x00000223 : 0;
    }
    c = &s->ch[addr / 0x40];
    switch (addr % 0x40) {
    case TC_CMR:
        return c->cmr;
    case TC_CV:
        tc_sync(c, now);
        return c->base_cnt & 0xffff;
    case TC_RA:
        return c->ra;
    case TC_RB:
        return c->rb;
    case TC_RC:
        return c->rc;
    case TC_SR:
        tc_sync(c, now);
        val = c->sr;
        c->sr &= ~0xff;
        tc_update_irq(c);
        tc_schedule(c);
        return val;
    case TC_IMR:
        return c->imr;
    default:
        return 0;
    }
}

static void uc3a_tc_write(void *opaque, hwaddr addr, uint64_t val64,
                          unsigned size)
{
    UC3ATcState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t val = val64;
    UC3ATcChannel *c;

    if (addr >= TC_BCR) {
        if (addr == TC_BCR && (val & 1)) {
            /* SYNC: software trigger on all channels */
            for (int i = 0; i < UC3A_TC_CHANNELS; i++) {
                if (s->ch[i].sr & SR_CLKSTA) {
                    s->ch[i].running = true;
                    tc_restart(&s->ch[i], now);
                    tc_schedule(&s->ch[i]);
                }
            }
        }
        return;
    }
    c = &s->ch[addr / 0x40];
    tc_sync(c, now);
    switch (addr % 0x40) {
    case TC_CCR:
        if ((val & CCR_CLKEN) && !(val & CCR_CLKDIS)) {
            c->sr |= SR_CLKSTA;
        }
        if (val & CCR_CLKDIS) {
            c->sr &= ~SR_CLKSTA;
            c->running = false;
        }
        if ((val & CCR_SWTRG) && (c->sr & SR_CLKSTA)) {
            c->running = true;
            tc_restart(c, now);
        }
        break;
    case TC_CMR:
        c->cmr = val;
        break;
    case TC_RA:
        c->ra = val & 0xffff;
        break;
    case TC_RB:
        c->rb = val & 0xffff;
        break;
    case TC_RC:
        c->rc = val & 0xffff;
        break;
    case TC_IER:
        c->imr |= val & 0xff;
        break;
    case TC_IDR:
        c->imr &= ~val;
        break;
    default:
        break;
    }
    tc_update_irq(c);
    tc_schedule(c);
}

static const MemoryRegionOps uc3a_tc_ops = {
    .read = uc3a_tc_read,
    .write = uc3a_tc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_tc_reset(DeviceState *dev)
{
    UC3ATcState *s = UC3A_TC(dev);

    for (int i = 0; i < UC3A_TC_CHANNELS; i++) {
        UC3ATcChannel *c = &s->ch[i];
        timer_del(c->timer);
        c->cmr = c->ra = c->rb = c->rc = c->sr = c->imr = 0;
        c->running = false;
        c->base_cnt = 0;
        c->base_ns = 0;
        tc_update_irq(c);
    }
}

static void uc3a_tc_init(Object *obj)
{
    UC3ATcState *s = UC3A_TC(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_tc_ops, s, TYPE_UC3A_TC, 0x400);
    sysbus_init_mmio(sbd, &s->mmio);
    for (int i = 0; i < UC3A_TC_CHANNELS; i++) {
        s->ch[i].tc = s;
        s->ch[i].idx = i;
        s->ch[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tc_timer_cb, &s->ch[i]);
        sysbus_init_irq(sbd, &s->ch[i].irq);
    }
}

static void uc3a_tc_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), uc3a_tc_reset);
}

static const TypeInfo uc3a_tc_info = {
    .name          = TYPE_UC3A_TC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3ATcState),
    .instance_init = uc3a_tc_init,
    .class_init    = uc3a_tc_class_init,
};

static void uc3a_tc_register_types(void)
{
    type_register_static(&uc3a_tc_info);
}

type_init(uc3a_tc_register_types)
