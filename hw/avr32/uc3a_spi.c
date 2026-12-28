/*
 * AT32UC3A SPI controller (master mode)
 *
 * Transfers complete immediately. The four NPCS lines are exported as
 * active-low GPIO outputs (sysbus IRQs 1..4); IRQ 0 is the interrupt line.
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
#include "hw/ssi/ssi.h"
#include "hw/avr32/uc3a.h"

#define SPI_CR   0x00
#define SPI_MR   0x04
#define SPI_RDR  0x08
#define SPI_TDR  0x0c
#define SPI_SR   0x10
#define SPI_IER  0x14
#define SPI_IDR  0x18
#define SPI_IMR  0x1c
#define SPI_CSR0 0x30
#define SPI_CSR3 0x3c
#define SPI_VERSION 0xfc

#define CR_SPIEN    (1 << 0)
#define CR_SPIDIS   (1 << 1)
#define CR_SWRST    (1 << 7)
#define CR_LASTXFER (1 << 24)

#define MR_PS       (1 << 1)
#define MR_PCSDEC   (1 << 2)
#define MR_LLB      (1 << 7)
#define MR_PCS(v)   (((v) >> 16) & 0xf)

#define SR_RDRF     (1 << 0)
#define SR_TDRE     (1 << 1)
#define SR_OVRES    (1 << 3)
#define SR_TXEMPTY  (1 << 9)
#define SR_SPIENS   (1 << 16)

#define CSR_CSAAT   (1 << 3)

static void uc3a_spi_update_irq(UC3ASpiState *s)
{
    qemu_set_irq(s->irq, !!(s->sr & s->imr & 0x3ff));
}

/* Map a PCS field to a chip select index (no decoder), -1 for none */
static int uc3a_spi_pcs_to_cs(UC3ASpiState *s, uint32_t pcs)
{
    if (s->mr & MR_PCSDEC) {
        return pcs < UC3A_SPI_NUM_CS ? pcs : -1;
    }
    for (int i = 0; i < UC3A_SPI_NUM_CS; i++) {
        if (!(pcs & (1 << i))) {
            return i;
        }
    }
    return -1;
}

static void uc3a_spi_set_cs(UC3ASpiState *s, int cs)
{
    if (cs == s->active_cs) {
        return;
    }
    if (s->active_cs >= 0) {
        qemu_set_irq(s->cs_lines[s->active_cs], 1);
    }
    s->active_cs = cs;
    if (cs >= 0) {
        qemu_set_irq(s->cs_lines[cs], 0);
    }
}

static void uc3a_spi_transfer(UC3ASpiState *s, uint32_t tdr)
{
    uint32_t pcs = (s->mr & MR_PS) ? ((tdr >> 16) & 0xf) : MR_PCS(s->mr);
    int cs = uc3a_spi_pcs_to_cs(s, pcs);
    /* CSR.BITS: 0 = 8 bits ... 8 = 16 bits */
    uint32_t bits = 8 + MIN((cs >= 0 ? (s->csr[cs] >> 4) & 0xf : 0), 8);
    uint32_t mask = (1u << bits) - 1;
    uint32_t rx;

    uc3a_spi_set_cs(s, cs);
    if (s->mr & MR_LLB) {
        rx = tdr & mask;
    } else {
        rx = ssi_transfer(s->bus, tdr & mask) & mask;
    }
    if (s->sr & SR_RDRF) {
        s->sr |= SR_OVRES;
    }
    s->rdr = (rx & 0xffff) | ((s->mr & MR_PS) ? (pcs << 16) : 0);
    s->sr |= SR_RDRF | SR_TDRE | SR_TXEMPTY;

    /* CSAAT keeps the chip selected until LASTXFER or a PCS change */
    if ((tdr & CR_LASTXFER) || (cs >= 0 && !(s->csr[cs] & CSR_CSAAT))) {
        uc3a_spi_set_cs(s, -1);
    }
    uc3a_spi_update_irq(s);
}

static uint64_t uc3a_spi_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3ASpiState *s = opaque;
    uint32_t val;

    switch (addr) {
    case SPI_MR:
        return s->mr;
    case SPI_RDR:
        val = s->rdr;
        s->sr &= ~SR_RDRF;
        uc3a_spi_update_irq(s);
        return val;
    case SPI_SR:
        val = s->sr;
        s->sr &= ~SR_OVRES;
        uc3a_spi_update_irq(s);
        return val;
    case SPI_IMR:
        return s->imr;
    case SPI_CSR0 ... SPI_CSR3:
        return s->csr[(addr - SPI_CSR0) >> 2];
    case SPI_VERSION:
        return 0x00000200;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: read 0x%" HWADDR_PRIx "\n",
                      __func__, addr);
        return 0;
    }
}

static void uc3a_spi_reset_regs(UC3ASpiState *s)
{
    s->mr = s->imr = s->rdr = 0;
    memset(s->csr, 0, sizeof(s->csr));
    s->sr = SR_TDRE | SR_TXEMPTY;
    uc3a_spi_set_cs(s, -1);
    uc3a_spi_update_irq(s);
}

static void uc3a_spi_write(void *opaque, hwaddr addr, uint64_t val64,
                           unsigned size)
{
    UC3ASpiState *s = opaque;
    uint32_t val = val64;

    switch (addr) {
    case SPI_CR:
        if (val & CR_SWRST) {
            uc3a_spi_reset_regs(s);
        }
        if (val & CR_SPIEN) {
            s->sr |= SR_SPIENS;
        }
        if (val & CR_SPIDIS) {
            s->sr &= ~SR_SPIENS;
        }
        if (val & CR_LASTXFER) {
            uc3a_spi_set_cs(s, -1);
        }
        break;
    case SPI_MR:
        s->mr = val;
        /* In fixed peripheral mode a PCS of all ones releases the bus */
        if (!(s->mr & MR_PS) && uc3a_spi_pcs_to_cs(s, MR_PCS(val)) < 0) {
            uc3a_spi_set_cs(s, -1);
        }
        break;
    case SPI_TDR:
        uc3a_spi_transfer(s, val);
        break;
    case SPI_IER:
        s->imr |= val;
        uc3a_spi_update_irq(s);
        break;
    case SPI_IDR:
        s->imr &= ~val;
        uc3a_spi_update_irq(s);
        break;
    case SPI_CSR0 ... SPI_CSR3:
        s->csr[(addr - SPI_CSR0) >> 2] = val;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: write 0x%" HWADDR_PRIx " <- 0x%x\n",
                      __func__, addr, val);
        break;
    }
}

static const MemoryRegionOps uc3a_spi_ops = {
    .read = uc3a_spi_read,
    .write = uc3a_spi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_spi_reset(DeviceState *dev)
{
    uc3a_spi_reset_regs(UC3A_SPI(dev));
}

static void uc3a_spi_init(Object *obj)
{
    UC3ASpiState *s = UC3A_SPI(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_spi_ops, s,
                          TYPE_UC3A_SPI, 0x400);
    sysbus_init_mmio(sbd, &s->mmio);
    sysbus_init_irq(sbd, &s->irq);
    for (int i = 0; i < UC3A_SPI_NUM_CS; i++) {
        sysbus_init_irq(sbd, &s->cs_lines[i]);
    }
    s->bus = ssi_create_bus(DEVICE(obj), "spi");
    s->active_cs = -1;
}

static void uc3a_spi_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, uc3a_spi_reset);
}

static const TypeInfo uc3a_spi_info = {
    .name          = TYPE_UC3A_SPI,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3ASpiState),
    .instance_init = uc3a_spi_init,
    .class_init    = uc3a_spi_class_init,
};

static void uc3a_spi_register_types(void)
{
    type_register_static(&uc3a_spi_info);
}

type_init(uc3a_spi_register_types)
