/*
 * AT32UC3A Flash Controller with on-chip flash and user page
 *
 * Writes to the flash address space go to the page buffer; the FCMD
 * commands then program or erase pages. Commands complete immediately.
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
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/avr32/uc3a.h"

#define FLASHC_FCR     0x00
#define FLASHC_FCMD    0x04
#define FLASHC_FSR     0x08
#define FLASHC_FGPFRHI 0x0c
#define FLASHC_FGPFRLO 0x10

#define FSR_FRDY  (1 << 0)
#define FSR_LOCKE (1 << 2)
#define FSR_PROGE (1 << 3)

enum {
    CMD_NOP = 0, CMD_WP, CMD_EP, CMD_CPB, CMD_LP, CMD_UP, CMD_EA, CMD_WGPB,
    CMD_EGPB, CMD_SSB, CMD_PGPFB, CMD_EAGPF, CMD_QPR, CMD_WUP, CMD_EUP,
    CMD_QPRUP,
};

static void uc3a_flashc_update_irq(UC3AFlashcState *s)
{
    qemu_set_irq(s->irq,
                 !!(s->fcr & s->fsr & (FSR_FRDY | FSR_LOCKE | FSR_PROGE)));
}

static uint32_t uc3a_flashc_fsz(uint32_t size)
{
    static const uint32_t kib[] = { 32, 64, 128, 256, 384, 512, 768, 1024 };

    for (int i = 0; i < ARRAY_SIZE(kib); i++) {
        if (size <= kib[i] * 1024) {
            return i << 13;
        }
    }
    return 7 << 13;
}

static void flash_write_page(UC3AFlashcState *s, MemoryRegion *mr,
                             uint32_t offset)
{
    uint8_t *p = memory_region_get_ram_ptr(mr) + offset;

    /* Programming can only clear bits */
    for (int i = 0; i < UC3A_FLASH_PAGE; i++) {
        p[i] &= s->pagebuf[i];
    }
    memset(s->pagebuf, 0xff, sizeof(s->pagebuf));
    memory_region_set_dirty(mr, offset, UC3A_FLASH_PAGE);
}

static void flash_erase_page(MemoryRegion *mr, uint32_t offset)
{
    memset(memory_region_get_ram_ptr(mr) + offset, 0xff, UC3A_FLASH_PAGE);
    memory_region_set_dirty(mr, offset, UC3A_FLASH_PAGE);
}

static void uc3a_flashc_command(UC3AFlashcState *s, uint32_t fcmd)
{
    uint32_t cmd = fcmd & 0x3f;
    uint32_t page = (fcmd >> 8) & 0xffff;
    uint32_t npages = s->flash_size / UC3A_FLASH_PAGE;

    if ((fcmd >> 24) != 0xa5) {
        s->fsr |= FSR_PROGE;
        return;
    }
    s->fsr &= ~(FSR_LOCKE | FSR_PROGE);

    switch (cmd) {
    case CMD_NOP:
        break;
    case CMD_WP:
    case CMD_EP:
        if (page >= npages) {
            s->fsr |= FSR_PROGE;
            break;
        }
        if (cmd == CMD_WP) {
            flash_write_page(s, &s->flash, page * UC3A_FLASH_PAGE);
        } else {
            flash_erase_page(&s->flash, page * UC3A_FLASH_PAGE);
        }
        break;
    case CMD_CPB:
        memset(s->pagebuf, 0xff, sizeof(s->pagebuf));
        break;
    case CMD_EA:
        memset(memory_region_get_ram_ptr(&s->flash), 0xff, s->flash_size);
        memory_region_set_dirty(&s->flash, 0, s->flash_size);
        break;
    case CMD_WUP:
        flash_write_page(s, &s->userpage, 0);
        break;
    case CMD_EUP:
        flash_erase_page(&s->userpage, 0);
        break;
    case CMD_LP:
    case CMD_UP:
    case CMD_WGPB:
    case CMD_EGPB:
    case CMD_SSB:
    case CMD_PGPFB:
    case CMD_EAGPF:
    case CMD_QPR:
    case CMD_QPRUP:
        qemu_log_mask(LOG_UNIMP, "uc3a.flashc: command %u ignored\n", cmd);
        break;
    default:
        s->fsr |= FSR_PROGE;
        break;
    }
}

static uint64_t uc3a_flashc_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3AFlashcState *s = opaque;
    uint32_t v;

    switch (addr) {
    case FLASHC_FCR:
        return s->fcr;
    case FLASHC_FSR:
        v = s->fsr | uc3a_flashc_fsz(s->flash_size);
        s->fsr &= ~(FSR_LOCKE | FSR_PROGE);
        uc3a_flashc_update_irq(s);
        return v;
    case FLASHC_FGPFRHI:
        return s->gpfr;
    default:
        return 0;
    }
}

static void uc3a_flashc_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    UC3AFlashcState *s = opaque;

    switch (addr) {
    case FLASHC_FCR:
        s->fcr = val;
        break;
    case FLASHC_FCMD:
        uc3a_flashc_command(s, val);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "uc3a.flashc: write 0x%" HWADDR_PRIx
                      " <- 0x%x\n", addr, (uint32_t)val);
        break;
    }
    uc3a_flashc_update_irq(s);
}

static const MemoryRegionOps uc3a_flashc_ops = {
    .read = uc3a_flashc_read,
    .write = uc3a_flashc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

/* CPU writes to flash or the user page land in the page buffer */
static void uc3a_flash_mem_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size)
{
    UC3AFlashcState *s = opaque;
    uint32_t off = addr % UC3A_FLASH_PAGE;

    for (int i = 0; i < size; i++) {
        s->pagebuf[(off + i) % UC3A_FLASH_PAGE] = val >> (8 * (size - 1 - i));
    }
    s->last_page = addr / UC3A_FLASH_PAGE;
}

static uint64_t uc3a_flash_mem_read(void *opaque, hwaddr addr, unsigned size)
{
    /* Only used outside ROMD mode, which this model never leaves */
    return 0;
}

static const MemoryRegionOps uc3a_flash_mem_ops = {
    .read = uc3a_flash_mem_read,
    .write = uc3a_flash_mem_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

static void uc3a_flashc_realize(DeviceState *dev, Error **errp)
{
    UC3AFlashcState *s = UC3A_FLASHC(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    Error *err = NULL;

    memory_region_init_rom_device(&s->flash, OBJECT(dev), &uc3a_flash_mem_ops,
                                  s, "uc3a.flash", s->flash_size, &err);
    if (err) {
        error_propagate(errp, err);
        return;
    }
    memory_region_init_rom_device(&s->userpage, OBJECT(dev),
                                  &uc3a_flash_mem_ops, s, "uc3a.userpage",
                                  UC3A_USERPAGE_SIZE, &err);
    if (err) {
        error_propagate(errp, err);
        return;
    }
    memset(memory_region_get_ram_ptr(&s->flash), 0xff, s->flash_size);
    memset(memory_region_get_ram_ptr(&s->userpage), 0xff, UC3A_USERPAGE_SIZE);

    memory_region_init_io(&s->mmio, OBJECT(dev), &uc3a_flashc_ops, s,
                          TYPE_UC3A_FLASHC, 0x400);
    sysbus_init_mmio(sbd, &s->mmio);      /* 0: registers */
    sysbus_init_mmio(sbd, &s->flash);     /* 1: flash array */
    sysbus_init_mmio(sbd, &s->userpage);  /* 2: user page */
    sysbus_init_irq(sbd, &s->irq);
}

static void uc3a_flashc_reset(DeviceState *dev)
{
    UC3AFlashcState *s = UC3A_FLASHC(dev);

    s->fcr = 0;
    s->fsr = FSR_FRDY;
    memset(s->pagebuf, 0xff, sizeof(s->pagebuf));
}

static const Property uc3a_flashc_props[] = {
    DEFINE_PROP_UINT32("flash-size", UC3AFlashcState, flash_size, 512 * 1024),
    DEFINE_PROP_UINT32("gpfr", UC3AFlashcState, gpfr, 0xffffffff),
};

static void uc3a_flashc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = uc3a_flashc_realize;
    device_class_set_legacy_reset(dc, uc3a_flashc_reset);
    device_class_set_props(dc, uc3a_flashc_props);
}

static const TypeInfo uc3a_flashc_info = {
    .name          = TYPE_UC3A_FLASHC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3AFlashcState),
    .class_init    = uc3a_flashc_class_init,
};

static void uc3a_flashc_register_types(void)
{
    type_register_static(&uc3a_flashc_info);
}

type_init(uc3a_flashc_register_types)
