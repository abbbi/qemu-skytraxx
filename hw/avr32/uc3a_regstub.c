/*
 * AT32UC3A generic peripheral register stub
 *
 * A plain register file for peripherals that are not modelled yet.
 * Writes are stored and read back; configurable bits can be forced to 1
 * on read (e.g. "ready" flags that firmware polls). Every access is
 * logged with -d unimp so the firmware's needs can be discovered.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/avr32/uc3a.h"

static uint64_t uc3a_regstub_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3ARegStubState *s = opaque;
    uint32_t idx = addr >> 2;
    uint32_t val = idx < s->nregs ? s->regs[idx] : 0;

    for (int i = 0; i < UC3A_REGSTUB_MAX_FIXED; i++) {
        if (s->fixed_mask[i] && s->fixed_addr[i] == (addr & ~3)) {
            val |= s->fixed_mask[i];
        }
    }
    qemu_log_mask(LOG_UNIMP, "%s: read  0x%03" HWADDR_PRIx " -> 0x%08x\n",
                  s->name, addr, val);
    return val;
}

static void uc3a_regstub_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    UC3ARegStubState *s = opaque;
    uint32_t idx = addr >> 2;

    qemu_log_mask(LOG_UNIMP, "%s: write 0x%03" HWADDR_PRIx " <- 0x%08x\n",
                  s->name, addr, (uint32_t)val);
    if (idx < s->nregs) {
        s->regs[idx] = val;
    }
}

static const MemoryRegionOps uc3a_regstub_ops = {
    .read = uc3a_regstub_read,
    .write = uc3a_regstub_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_regstub_realize(DeviceState *dev, Error **errp)
{
    UC3ARegStubState *s = UC3A_REGSTUB(dev);

    if (!s->size) {
        error_setg(errp, "uc3a-regstub: size must be set");
        return;
    }
    if (!s->name) {
        s->name = g_strdup("uc3a-regstub");
    }
    s->nregs = s->size / 4;
    s->regs = g_new0(uint32_t, s->nregs);
    memory_region_init_io(&s->mmio, OBJECT(dev), &uc3a_regstub_ops, s,
                          s->name, s->size);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mmio);
}

static void uc3a_regstub_reset(DeviceState *dev)
{
    UC3ARegStubState *s = UC3A_REGSTUB(dev);

    if (s->regs) {
        memset(s->regs, 0, s->nregs * 4);
    }
}

static const Property uc3a_regstub_props[] = {
    DEFINE_PROP_STRING("name", UC3ARegStubState, name),
    DEFINE_PROP_UINT32("size", UC3ARegStubState, size, 0),
    DEFINE_PROP_UINT32("fixed-addr0", UC3ARegStubState, fixed_addr[0], 0),
    DEFINE_PROP_UINT32("fixed-mask0", UC3ARegStubState, fixed_mask[0], 0),
    DEFINE_PROP_UINT32("fixed-addr1", UC3ARegStubState, fixed_addr[1], 0),
    DEFINE_PROP_UINT32("fixed-mask1", UC3ARegStubState, fixed_mask[1], 0),
    DEFINE_PROP_UINT32("fixed-addr2", UC3ARegStubState, fixed_addr[2], 0),
    DEFINE_PROP_UINT32("fixed-mask2", UC3ARegStubState, fixed_mask[2], 0),
    DEFINE_PROP_UINT32("fixed-addr3", UC3ARegStubState, fixed_addr[3], 0),
    DEFINE_PROP_UINT32("fixed-mask3", UC3ARegStubState, fixed_mask[3], 0),
};

static void uc3a_regstub_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = uc3a_regstub_realize;
    device_class_set_legacy_reset(dc, uc3a_regstub_reset);
    device_class_set_props(dc, uc3a_regstub_props);
}

static const TypeInfo uc3a_regstub_info = {
    .name          = TYPE_UC3A_REGSTUB,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3ARegStubState),
    .class_init    = uc3a_regstub_class_init,
};

static void uc3a_regstub_register_types(void)
{
    type_register_static(&uc3a_regstub_info);
}

type_init(uc3a_regstub_register_types)
