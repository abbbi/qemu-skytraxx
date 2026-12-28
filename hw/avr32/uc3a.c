/*
 * AT32UC3A0512 / AT32UC3A1512 SoC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "system/address-spaces.h"
#include "hw/core/qdev-properties.h"
#include "hw/avr32/uc3a.h"

static const hwaddr usart_base[UC3A_NUM_USART] = {
    0xffff1400, 0xffff1800, 0xffff1c00, 0xffff2000,
};
static const hwaddr spi_base[UC3A_NUM_SPI] = { 0xffff2400, 0xffff2800 };

static uint64_t uc3a_cpu_clock_hz(void *opaque)
{
    return uc3a_pm_get_main_hz(opaque);
}

qemu_irq uc3a_soc_irq(UC3ASocState *s, int grp, int line)
{
    return qdev_get_gpio_in_named(DEVICE(&s->intc), AT32UC3_INTC_GRPLINE,
                                  AT32UC3_INTC_IRQ(grp, line));
}

/* A logged register file for a peripheral that is not modelled */
static DeviceState *uc3a_stub(const char *name, hwaddr base, uint32_t size,
                              uint32_t fixed_addr, uint32_t fixed_mask)
{
    DeviceState *dev = qdev_new(TYPE_UC3A_REGSTUB);

    qdev_prop_set_string(dev, "name", name);
    qdev_prop_set_uint32(dev, "size", size);
    qdev_prop_set_uint32(dev, "fixed-addr0", fixed_addr);
    qdev_prop_set_uint32(dev, "fixed-mask0", fixed_mask);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, base, -1);
    return dev;
}

static void uc3a_soc_init(Object *obj)
{
    UC3ASocState *s = UC3A_SOC(obj);

    object_initialize_child(obj, "cpu", &s->cpu, AVR32A_CPU_TYPE_NAME("uc3"));
    object_initialize_child(obj, "intc", &s->intc, TYPE_AT32UC3_INTC);
    object_initialize_child(obj, "pm", &s->pm, TYPE_UC3A_PM);
    object_initialize_child(obj, "flashc", &s->flashc, TYPE_UC3A_FLASHC);
    object_initialize_child(obj, "gpio", &s->gpio, TYPE_UC3A_GPIO);
    object_initialize_child(obj, "tc", &s->tc, TYPE_UC3A_TC);
    object_initialize_child(obj, "adc", &s->adc, TYPE_UC3A_ADC);
    for (int i = 0; i < UC3A_NUM_USART; i++) {
        object_initialize_child(obj, "usart[*]", &s->usart[i], TYPE_UC3A_USART);
    }
    for (int i = 0; i < UC3A_NUM_SPI; i++) {
        object_initialize_child(obj, "spi[*]", &s->spi[i], TYPE_UC3A_SPI);
    }
}

static void uc3a_soc_realize(DeviceState *dev, Error **errp)
{
    UC3ASocState *s = UC3A_SOC(dev);
    MemoryRegion *sysmem = get_system_memory();
    SysBusDevice *sbd;

    /* CPU and interrupt controller */
    if (!qdev_realize(DEVICE(&s->cpu), NULL, errp)) {
        return;
    }
    s->cpu.env.intc_pending = avr32_intc_get_pending_intr;
    s->cpu.env.intc_opaque = &s->intc;
    s->cpu.env.cpu_clock_hz = uc3a_cpu_clock_hz;
    s->cpu.env.cpu_clock_opaque = &s->pm;
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->intc), errp)) {
        return;
    }
    s->intc.cpu = &s->cpu;
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->intc), 0, UC3A_INTC_BASE);

    /* Memories */
    memory_region_init_ram(&s->sram, OBJECT(dev), "uc3a.sram", s->sram_size,
                           errp);
    memory_region_add_subregion(sysmem, UC3A_SRAM_BASE, &s->sram);

    qdev_prop_set_uint32(DEVICE(&s->flashc), "flash-size", s->flash_size);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->flashc), errp)) {
        return;
    }
    sbd = SYS_BUS_DEVICE(&s->flashc);
    sysbus_mmio_map(sbd, 0, UC3A_FLASHC_BASE);
    sysbus_mmio_map(sbd, 1, UC3A_FLASH_BASE);
    sysbus_mmio_map(sbd, 2, UC3A_USERPAGE_BASE);
    sysbus_connect_irq(sbd, 0, uc3a_soc_irq(s, UC3A_IRQGRP_FLASHC, 0));

    /* Power manager */
    qdev_prop_set_uint32(DEVICE(&s->pm), "osc0-hz", s->osc0_hz);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->pm), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->pm), 0, UC3A_PM_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->pm), 0,
                       uc3a_soc_irq(s, UC3A_IRQGRP_EIC_RTC_PM, 9));

    /* GPIO */
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->gpio), errp)) {
        return;
    }
    sbd = SYS_BUS_DEVICE(&s->gpio);
    sysbus_mmio_map(sbd, 0, UC3A_GPIO_BASE);
    /* Single-cycle GPIO access through the CPU local bus */
    memory_region_init_alias(&s->gpio_local, OBJECT(dev), "uc3a.gpio-local",
                             &s->gpio.mmio, 0, 0x400);
    memory_region_add_subregion(sysmem, UC3A_GPIO_LOCAL_BASE, &s->gpio_local);
    for (int i = 0; i < UC3A_GPIO_IRQS; i++) {
        sysbus_connect_irq(sbd, i, uc3a_soc_irq(s, UC3A_IRQGRP_GPIO, i));
    }

    /* Timer/counter */
    s->tc.pm = &s->pm;
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->tc), errp)) {
        return;
    }
    sbd = SYS_BUS_DEVICE(&s->tc);
    sysbus_mmio_map(sbd, 0, UC3A_TC_BASE);
    for (int i = 0; i < UC3A_TC_CHANNELS; i++) {
        sysbus_connect_irq(sbd, i, uc3a_soc_irq(s, UC3A_IRQGRP_TC, i));
    }

    /* ADC */
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->adc), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->adc), 0, UC3A_ADC_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->adc), 0,
                       uc3a_soc_irq(s, UC3A_IRQGRP_ADC, 0));

    /* USARTs */
    for (int i = 0; i < UC3A_NUM_USART; i++) {
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->usart[i]), errp)) {
            return;
        }
        sbd = SYS_BUS_DEVICE(&s->usart[i]);
        sysbus_mmio_map(sbd, 0, usart_base[i]);
        sysbus_connect_irq(sbd, 0, uc3a_soc_irq(s, UC3A_IRQGRP_USART0 + i, 0));
    }

    /* SPIs */
    for (int i = 0; i < UC3A_NUM_SPI; i++) {
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->spi[i]), errp)) {
            return;
        }
        sbd = SYS_BUS_DEVICE(&s->spi[i]);
        sysbus_mmio_map(sbd, 0, spi_base[i]);
        sysbus_connect_irq(sbd, 0, uc3a_soc_irq(s, UC3A_IRQGRP_SPI0 + i, 0));
    }

    /* Peripherals that are only register files for now */
    uc3a_stub("uc3a.usbb", UC3A_USBB_BASE, 0x1000, 0, 0);
    uc3a_stub("uc3a.hmatrix", UC3A_HMATRIX_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.macb", UC3A_MACB_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.smc", UC3A_SMC_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.sdramc", UC3A_SDRAMC_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.pdca", UC3A_PDCA_BASE, 0x800, 0, 0);
    uc3a_stub("uc3a.rtc", UC3A_RTC_BASE, 0x30, 0, 0);
    uc3a_stub("uc3a.wdt", UC3A_WDT_BASE, 0x50, 0, 0);
    uc3a_stub("uc3a.eic", UC3A_EIC_BASE, 0x80, 0, 0);
    /* TWI: TXCOMP | RXRDY | TXRDY always set */
    uc3a_stub("uc3a.twi", UC3A_TWI_BASE, 0x400, 0x20, 0x7);
    uc3a_stub("uc3a.pwm", UC3A_PWM_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.ssc", UC3A_SSC_BASE, 0x400, 0, 0);
    uc3a_stub("uc3a.abdac", UC3A_ABDAC_BASE, 0x400, 0, 0);
}

static const Property uc3a_soc_props[] = {
    DEFINE_PROP_UINT32("flash-size", UC3ASocState, flash_size, 512 * KiB),
    DEFINE_PROP_UINT32("sram-size", UC3ASocState, sram_size, 64 * KiB),
    DEFINE_PROP_UINT32("osc0-hz", UC3ASocState, osc0_hz, 12000000),
};

static void uc3a_soc_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = uc3a_soc_realize;
    dc->user_creatable = false;
    device_class_set_props(dc, uc3a_soc_props);
}

static const TypeInfo uc3a_soc_info = {
    .name          = TYPE_UC3A_SOC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(UC3ASocState),
    .instance_init = uc3a_soc_init,
    .class_init    = uc3a_soc_class_init,
};

static void uc3a_soc_register_types(void)
{
    type_register_static(&uc3a_soc_info);
}

type_init(uc3a_soc_register_types)
