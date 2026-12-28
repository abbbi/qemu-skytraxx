/*
 * AT32UC3A USART (asynchronous mode only), backed by a QEMU chardev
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
#include "hw/core/qdev-properties-system.h"
#include "hw/avr32/uc3a.h"

#define USART_CR      0x00
#define USART_MR      0x04
#define USART_IER     0x08
#define USART_IDR     0x0c
#define USART_IMR     0x10
#define USART_CSR     0x14
#define USART_RHR     0x18
#define USART_THR     0x1c
#define USART_BRGR    0x20
#define USART_RTOR    0x24
#define USART_TTGR    0x28
#define USART_VERSION 0xfc

#define CR_RSTRX   (1 << 2)
#define CR_RSTTX   (1 << 3)
#define CR_RXEN    (1 << 4)
#define CR_RXDIS   (1 << 5)
#define CR_TXEN    (1 << 6)
#define CR_TXDIS   (1 << 7)
#define CR_RSTSTA  (1 << 8)

#define CSR_RXRDY   (1 << 0)
#define CSR_TXRDY   (1 << 1)
#define CSR_OVRE    (1 << 5)
#define CSR_TXEMPTY (1 << 9)

static void uc3a_usart_update_irq(UC3AUsartState *s)
{
    qemu_set_irq(s->irq, !!(s->csr & s->imr));
}

static int uc3a_usart_can_receive(void *opaque)
{
    UC3AUsartState *s = opaque;

    return s->rx_enabled && !(s->csr & CSR_RXRDY);
}

static void uc3a_usart_receive(void *opaque, const uint8_t *buf, int size)
{
    UC3AUsartState *s = opaque;

    if (s->csr & CSR_RXRDY) {
        s->csr |= CSR_OVRE;
    }
    s->rhr = buf[0];
    s->csr |= CSR_RXRDY;
    uc3a_usart_update_irq(s);
}

static uint64_t uc3a_usart_read(void *opaque, hwaddr addr, unsigned size)
{
    UC3AUsartState *s = opaque;
    uint32_t val;

    switch (addr) {
    case USART_MR:
        return s->mr;
    case USART_IMR:
        return s->imr;
    case USART_CSR:
        return s->csr;
    case USART_RHR:
        val = s->rhr;
        s->csr &= ~CSR_RXRDY;
        uc3a_usart_update_irq(s);
        qemu_chr_fe_accept_input(&s->chr);
        return val;
    case USART_BRGR:
        return s->brgr;
    case USART_RTOR:
        return s->rtor;
    case USART_TTGR:
        return s->ttgr;
    case USART_VERSION:
        return 0x00000400;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: read 0x%" HWADDR_PRIx "\n",
                      __func__, addr);
        return 0;
    }
}

static void uc3a_usart_write(void *opaque, hwaddr addr, uint64_t val64,
                             unsigned size)
{
    UC3AUsartState *s = opaque;
    uint32_t val = val64;
    uint8_t ch;

    switch (addr) {
    case USART_CR:
        if (val & CR_RSTRX) {
            s->csr &= ~(CSR_RXRDY | CSR_OVRE);
        }
        if (val & CR_RXEN) {
            s->rx_enabled = true;
        }
        if (val & CR_RXDIS) {
            s->rx_enabled = false;
        }
        if (val & CR_TXEN) {
            s->tx_enabled = true;
        }
        if (val & CR_TXDIS) {
            s->tx_enabled = false;
        }
        if (val & CR_RSTSTA) {
            s->csr &= ~CSR_OVRE;
        }
        uc3a_usart_update_irq(s);
        if (s->rx_enabled) {
            qemu_chr_fe_accept_input(&s->chr);
        }
        break;
    case USART_MR:
        s->mr = val;
        break;
    case USART_IER:
        s->imr |= val;
        uc3a_usart_update_irq(s);
        break;
    case USART_IDR:
        s->imr &= ~val;
        uc3a_usart_update_irq(s);
        break;
    case USART_THR:
        ch = val;
        /* Transmission is instantaneous: TXRDY/TXEMPTY stay set */
        qemu_chr_fe_write_all(&s->chr, &ch, 1);
        break;
    case USART_BRGR:
        s->brgr = val;
        break;
    case USART_RTOR:
        s->rtor = val;
        break;
    case USART_TTGR:
        s->ttgr = val;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "%s: write 0x%" HWADDR_PRIx " <- 0x%x\n",
                      __func__, addr, val);
        break;
    }
}

static const MemoryRegionOps uc3a_usart_ops = {
    .read = uc3a_usart_read,
    .write = uc3a_usart_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uc3a_usart_reset(DeviceState *dev)
{
    UC3AUsartState *s = UC3A_USART(dev);

    s->mr = s->imr = s->brgr = s->rtor = s->ttgr = s->rhr = 0;
    s->csr = CSR_TXRDY | CSR_TXEMPTY;
    s->rx_enabled = s->tx_enabled = false;
    uc3a_usart_update_irq(s);
}

static void uc3a_usart_realize(DeviceState *dev, Error **errp)
{
    UC3AUsartState *s = UC3A_USART(dev);

    qemu_chr_fe_set_handlers(&s->chr, uc3a_usart_can_receive,
                             uc3a_usart_receive, NULL, NULL, s, NULL, true);
}

static void uc3a_usart_init(Object *obj)
{
    UC3AUsartState *s = UC3A_USART(obj);

    memory_region_init_io(&s->mmio, obj, &uc3a_usart_ops, s,
                          TYPE_UC3A_USART, 0x400);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
}

static const Property uc3a_usart_props[] = {
    DEFINE_PROP_CHR("chardev", UC3AUsartState, chr),
};

static void uc3a_usart_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = uc3a_usart_realize;
    device_class_set_legacy_reset(dc, uc3a_usart_reset);
    device_class_set_props(dc, uc3a_usart_props);
}

static const TypeInfo uc3a_usart_info = {
    .name          = TYPE_UC3A_USART,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3AUsartState),
    .instance_init = uc3a_usart_init,
    .class_init    = uc3a_usart_class_init,
};

static void uc3a_usart_register_types(void)
{
    type_register_static(&uc3a_usart_info);
}

type_init(uc3a_usart_register_types)
