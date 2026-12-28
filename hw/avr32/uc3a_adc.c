/*
 * AT32UC3A ADC (10-bit, 8 channels)
 *
 * Conversions finish immediately when started. Each channel returns a
 * fixed value set through the "chN" properties (or later from the monitor
 * with qom-set).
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

#define ADC_CR    0x00
#define ADC_MR    0x04
#define ADC_CHER  0x10
#define ADC_CHDR  0x14
#define ADC_CHSR  0x18
#define ADC_SR    0x1c
#define ADC_LCDR  0x20
#define ADC_IER   0x24
#define ADC_IDR   0x28
#define ADC_IMR   0x2c
#define ADC_CDR0  0x30
#define ADC_CDR7  0x4c
#define ADC_VERSION 0xfc

#define CR_SWRST (1 << 0)
#define CR_START (1 << 1)
#define SR_DRDY  (1 << 16)

static void uc3a_adc_update_irq(UC3AAdcState *s)
{
    qemu_set_irq(s->irq, !!(s->sr & s->imr));
}

static uint64_t uc3a_adc_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3AAdcState *s = opaque;
    uint32_t v;

    switch (addr) {
    case ADC_MR:
        return s->mr;
    case ADC_CHSR:
        return s->chsr;
    case ADC_SR:
        return s->sr;
    case ADC_LCDR:
        s->sr &= ~SR_DRDY;
        uc3a_adc_update_irq(s);
        return s->lcdr;
    case ADC_IMR:
        return s->imr;
    case ADC_CDR0 ... ADC_CDR7:
        v = (addr - ADC_CDR0) / 4;
        s->sr &= ~(1 << v);
        uc3a_adc_update_irq(s);
        return s->cdr[v];
    case ADC_VERSION:
        return 0x00000110;
    default:
        return 0;
    }
}

static void uc3a_adc_write(void *opaque, hwaddr addr, uint64_t val64,
                           unsigned size)
{
    UC3AAdcState *s = opaque;
    uint32_t val = val64;

    switch (addr) {
    case ADC_CR:
        if (val & CR_SWRST) {
            s->mr = s->chsr = s->sr = s->imr = s->lcdr = 0;
        }
        if (val & CR_START) {
            for (int i = 0; i < UC3A_ADC_CHANNELS; i++) {
                if (s->chsr & (1 << i)) {
                    s->cdr[i] = s->value[i] & 0x3ff;
                    s->lcdr = s->cdr[i];
                    s->sr |= (1 << i) | SR_DRDY;
                }
            }
        }
        break;
    case ADC_MR:
        s->mr = val;
        break;
    case ADC_CHER:
        s->chsr |= val & 0xff;
        break;
    case ADC_CHDR:
        s->chsr &= ~val;
        break;
    case ADC_IER:
        s->imr |= val;
        break;
    case ADC_IDR:
        s->imr &= ~val;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "uc3a.adc: write 0x%" HWADDR_PRIx " <- 0x%x\n",
                      addr, val);
        break;
    }
    uc3a_adc_update_irq(s);
}

static const MemoryRegionOps uc3a_adc_ops = {
    .read = uc3a_adc_read,
    .write = uc3a_adc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_adc_reset(DeviceState *dev)
{
    UC3AAdcState *s = UC3A_ADC(dev);

    s->mr = s->chsr = s->sr = s->imr = s->lcdr = 0;
    memset(s->cdr, 0, sizeof(s->cdr));
}

static void uc3a_adc_init(Object *obj)
{
    UC3AAdcState *s = UC3A_ADC(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_adc_ops, s, TYPE_UC3A_ADC,
                          0x400);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
}

static const Property uc3a_adc_props[] = {
    DEFINE_PROP_UINT32("ch0", UC3AAdcState, value[0], 0),
    DEFINE_PROP_UINT32("ch1", UC3AAdcState, value[1], 0),
    DEFINE_PROP_UINT32("ch2", UC3AAdcState, value[2], 0),
    DEFINE_PROP_UINT32("ch3", UC3AAdcState, value[3], 0),
    DEFINE_PROP_UINT32("ch4", UC3AAdcState, value[4], 0),
    DEFINE_PROP_UINT32("ch5", UC3AAdcState, value[5], 0),
    DEFINE_PROP_UINT32("ch6", UC3AAdcState, value[6], 0),
    DEFINE_PROP_UINT32("ch7", UC3AAdcState, value[7], 0),
};

static void uc3a_adc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, uc3a_adc_reset);
    device_class_set_props(dc, uc3a_adc_props);
}

static const TypeInfo uc3a_adc_info = {
    .name          = TYPE_UC3A_ADC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3AAdcState),
    .instance_init = uc3a_adc_init,
    .class_init    = uc3a_adc_class_init,
};

static void uc3a_adc_register_types(void)
{
    type_register_static(&uc3a_adc_info);
}

type_init(uc3a_adc_register_types)
