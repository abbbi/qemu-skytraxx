/*
 * AT32UC3A (UC3A0/UC3A1) SoC and peripheral models
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef HW_AVR32_UC3A_H
#define HW_AVR32_UC3A_H

#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "chardev/char-fe.h"
#include "qemu/timer.h"
#include "target/avr32/cpu.h"
#include "hw/avr32/at32uc3_intc.h"

/* ---- memory map ---- */
#define UC3A_SRAM_BASE      0x00000000
#define UC3A_FLASH_BASE     0x80000000
#define UC3A_USERPAGE_BASE  0x80800000
#define UC3A_USERPAGE_SIZE  0x200
#define UC3A_FLASH_PAGE     0x200

#define UC3A_USBB_BASE      0xfffe0000
#define UC3A_HMATRIX_BASE   0xfffe1000
#define UC3A_FLASHC_BASE    0xfffe1400
#define UC3A_MACB_BASE      0xfffe1800
#define UC3A_SMC_BASE       0xfffe1c00
#define UC3A_SDRAMC_BASE    0xfffe2000
#define UC3A_PDCA_BASE      0xffff0000
#define UC3A_INTC_BASE      0xffff0800
#define UC3A_PM_BASE        0xffff0c00
#define UC3A_RTC_BASE       0xffff0d00
#define UC3A_WDT_BASE       0xffff0d30
#define UC3A_EIC_BASE       0xffff0d80
#define UC3A_GPIO_BASE      0xffff1000
#define UC3A_GPIO_LOCAL_BASE 0x40000000  /* CPU local bus (CPUCR.LOCEN) */
#define UC3A_USART0_BASE    0xffff1400
#define UC3A_SPI0_BASE      0xffff2400
#define UC3A_TWI_BASE       0xffff2c00
#define UC3A_PWM_BASE       0xffff3000
#define UC3A_SSC_BASE       0xffff3400
#define UC3A_TC_BASE        0xffff3800
#define UC3A_ADC_BASE       0xffff3c00
#define UC3A_ABDAC_BASE     0xffff4000

/* ---- interrupt groups (INTC group numbers) ---- */
#define UC3A_IRQGRP_COMPARE 0
#define UC3A_IRQGRP_EIC_RTC_PM 1    /* EIC0-7 = lines 0-7, RTC = 8, PM = 9 */
#define UC3A_IRQGRP_GPIO    2       /* one line per 8 pins */
#define UC3A_IRQGRP_PDCA    3
#define UC3A_IRQGRP_FLASHC  4
#define UC3A_IRQGRP_USART0  5       /* USART n = 5 + n */
#define UC3A_IRQGRP_SPI0    9       /* SPI n = 9 + n */
#define UC3A_IRQGRP_TWI     11
#define UC3A_IRQGRP_PWM     12
#define UC3A_IRQGRP_SSC     13
#define UC3A_IRQGRP_TC      14      /* channel n = line n */
#define UC3A_IRQGRP_ADC     15
#define UC3A_IRQGRP_MACB    16
#define UC3A_IRQGRP_USBB    17
#define UC3A_IRQGRP_SDRAMC  18
#define UC3A_IRQGRP_ABDAC   19

#define UC3A_NUM_USART      4
#define UC3A_NUM_SPI        2
#define UC3A_GPIO_PORTS     4

/* ---- generic register stub ---- */
#define TYPE_UC3A_REGSTUB "uc3a.regstub"
OBJECT_DECLARE_SIMPLE_TYPE(UC3ARegStubState, UC3A_REGSTUB)
#define UC3A_REGSTUB_MAX_FIXED 4

struct UC3ARegStubState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    char *name;
    uint32_t size;
    uint32_t nregs;
    uint32_t *regs;
    uint32_t fixed_addr[UC3A_REGSTUB_MAX_FIXED];
    uint32_t fixed_mask[UC3A_REGSTUB_MAX_FIXED];
};

/* ---- power manager (clock tree only) ---- */
#define TYPE_UC3A_PM "uc3a.pm"
OBJECT_DECLARE_SIMPLE_TYPE(UC3APmState, UC3A_PM)

struct UC3APmState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    uint32_t regs[0x100 / 4];
    uint32_t osc0_hz;
    uint32_t osc1_hz;
};

uint64_t uc3a_pm_get_main_hz(UC3APmState *s);
uint64_t uc3a_pm_get_pba_hz(UC3APmState *s);

/* ---- flash controller + on-chip flash ---- */
#define TYPE_UC3A_FLASHC "uc3a.flashc"
OBJECT_DECLARE_SIMPLE_TYPE(UC3AFlashcState, UC3A_FLASHC)

struct UC3AFlashcState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    MemoryRegion flash;
    MemoryRegion userpage;
    qemu_irq irq;
    uint32_t flash_size;
    uint32_t fcr;
    uint32_t fsr;
    uint32_t gpfr;
    uint8_t pagebuf[UC3A_FLASH_PAGE];
    uint32_t last_page;   /* page of the last page-buffer write */
};

/* ---- USART ---- */
#define TYPE_UC3A_USART "uc3a.usart"
OBJECT_DECLARE_SIMPLE_TYPE(UC3AUsartState, UC3A_USART)

struct UC3AUsartState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    CharFrontend chr;
    uint32_t mr, imr, csr, rhr, brgr, rtor, ttgr;
    bool rx_enabled, tx_enabled;
};

/* ---- SPI ---- */
#define TYPE_UC3A_SPI "uc3a.spi"
OBJECT_DECLARE_SIMPLE_TYPE(UC3ASpiState, UC3A_SPI)
#define UC3A_SPI_NUM_CS 4

struct UC3ASpiState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    qemu_irq cs_lines[UC3A_SPI_NUM_CS];
    struct SSIBus *bus;
    uint32_t mr, sr, imr, rdr;
    uint32_t csr[UC3A_SPI_NUM_CS];
    int active_cs;
};

/* ---- timer/counter ---- */
#define TYPE_UC3A_TC "uc3a.tc"
OBJECT_DECLARE_SIMPLE_TYPE(UC3ATcState, UC3A_TC)
#define UC3A_TC_CHANNELS 3

typedef struct UC3ATcChannel {
    struct UC3ATcState *tc;
    int idx;
    QEMUTimer *timer;
    qemu_irq irq;
    uint32_t cmr, ra, rb, rc, sr, imr;
    bool running;
    int64_t base_ns;      /* virtual time when counter was base_cnt */
    uint32_t base_cnt;
} UC3ATcChannel;

struct UC3ATcState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    UC3ATcChannel ch[UC3A_TC_CHANNELS];
    UC3APmState *pm;
};

/* ---- GPIO ---- */
#define TYPE_UC3A_GPIO "uc3a.gpio"
OBJECT_DECLARE_SIMPLE_TYPE(UC3AGpioState, UC3A_GPIO)
#define UC3A_GPIO_PINS (UC3A_GPIO_PORTS * 32)
#define UC3A_GPIO_IRQS (UC3A_GPIO_PINS / 8)

typedef struct UC3AGpioPort {
    uint32_t gper, pmr0, pmr1, oder, ovr, puer, odmer, ier, imr0, imr1, gfer, ifr;
    uint32_t in;          /* level driven from outside */
    uint32_t in_driven;   /* bits that are driven from outside */
    uint32_t last_pvr;
} UC3AGpioPort;

struct UC3AGpioState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    UC3AGpioPort port[UC3A_GPIO_PORTS];
    qemu_irq out[UC3A_GPIO_PINS];
    qemu_irq irq[UC3A_GPIO_IRQS];
};

/* ---- ADC ---- */
#define TYPE_UC3A_ADC "uc3a.adc"
OBJECT_DECLARE_SIMPLE_TYPE(UC3AAdcState, UC3A_ADC)
#define UC3A_ADC_CHANNELS 8

struct UC3AAdcState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    uint32_t mr, chsr, sr, imr, lcdr;
    uint32_t cdr[UC3A_ADC_CHANNELS];
    uint32_t value[UC3A_ADC_CHANNELS];
};

/* ---- SoC ---- */
#define TYPE_UC3A_SOC "uc3a-soc"
OBJECT_DECLARE_SIMPLE_TYPE(UC3ASocState, UC3A_SOC)

struct UC3ASocState {
    SysBusDevice parent_obj;

    AVR32ACPU cpu;
    AT32UC3INTCState intc;
    UC3APmState pm;
    UC3AFlashcState flashc;
    UC3AGpioState gpio;
    UC3ATcState tc;
    UC3AAdcState adc;
    UC3AUsartState usart[UC3A_NUM_USART];
    UC3ASpiState spi[UC3A_NUM_SPI];
    MemoryRegion sram;
    MemoryRegion gpio_local;

    uint32_t flash_size;
    uint32_t sram_size;
    uint32_t osc0_hz;
};

/* INTC input for a peripheral interrupt */
qemu_irq uc3a_soc_irq(UC3ASocState *s, int grp, int line);

/* Pressure sensor (skytraxx_baro.c): set the 24-bit ADC data code */
void skytraxx_baro_set_code(DeviceState *dev, uint32_t code);

#endif /* HW_AVR32_UC3A_H */
