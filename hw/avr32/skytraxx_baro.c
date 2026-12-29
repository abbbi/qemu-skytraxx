/*
 * Skytraxx 2.0 pressure sensor: AD7799 24-bit sigma-delta ADC on SPI.
 *
 * Only the parts the firmware uses are modelled: the firmware resets the
 * chip (32 clocks high), writes the mode and configuration registers,
 * reads the ID once, then polls the status register (waiting for /RDY)
 * and reads the 24-bit data register in a loop.
 *
 * The data register returns a 24-bit code that the board drives from a
 * simulated pressure (see skytraxx_baro_set_pressure); with no movement
 * the code drifts slightly so the vario is not frozen.  The code<->value
 * mapping is a plain property pair, calibrated against the firmware's own
 * altitude readout.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/ssi/ssi.h"
#include "hw/avr32/uc3a.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "qapi/visitor.h"
#include <math.h>

/* AD7799 register map (RS field of the communications register) */
#define AD7799_REG_STATUS   0
#define AD7799_REG_MODE     1
#define AD7799_REG_CONF     2
#define AD7799_REG_DATA     3
#define AD7799_REG_ID       4
#define AD7799_REG_IO       5
#define AD7799_REG_OFFSET   6
#define AD7799_REG_FULL     7

#define AD7799_ID           0x09    /* lower nibble 9 = AD7799 */
#define AD7799_STATUS_RDY   0x80    /* /RDY, 0 = data ready */

static const uint8_t ad7799_reg_bytes[8] = { 1, 2, 2, 3, 1, 1, 3, 3 };

struct SkytraxxBaroState {
    SSIPeripheral ssidev;

    uint8_t  phase;         /* bytes left in the current register access */
    uint8_t  reg;           /* register being accessed */
    bool     reading;       /* true: read, false: write */
    uint8_t  ff_run;        /* consecutive 0xff bytes seen (reset = 4) */

    uint32_t code;          /* 24-bit value returned for the data register */
    uint8_t  shift_out;     /* bytes already shifted out of the data read */

    uint16_t mode;
    uint16_t conf;

    /* gentle drift so the vario is not frozen: code = center + amp*sin() */
    uint32_t center;
    uint32_t amplitude;
    uint32_t period_ms;
    QEMUTimer *drift;
    int64_t   t0;

    /*
     * Runtime control (alt-m / data): the firmware samples the barometer
     * fast, so a code set once a second looks like a huge vario spike.
     * Instead the set functions store a target, and the timer slews the
     * live code towards it smoothly, giving a realistic vario.
     */
    uint32_t target;
    bool     have_target;
};

#define TYPE_SKYTRAXX_BARO "skytraxx-baro"
OBJECT_DECLARE_SIMPLE_TYPE(SkytraxxBaroState, SKYTRAXX_BARO)

void skytraxx_baro_set_code(DeviceState *dev, uint32_t code)
{
    SKYTRAXX_BARO(dev)->code = code & 0xffffff;
}

/*
 * Calibration (measured against the firmware's altitude readout, QNH 1013):
 * the data code is linear in pressure.  Two reference points:
 *   code 0x800000 -> 661.11 hPa, code 0x900000 -> 730.68 hPa
 * giving 0x100000 counts per 69.57 hPa.
 */
#define BARO_CODE_REF   0x800000
#define BARO_HPA_REF    661.11
#define BARO_COUNTS_PER_HPA (0x100000 / 69.57)

static uint32_t baro_code_for_hpa(double hpa)
{
    double c = BARO_CODE_REF + (hpa - BARO_HPA_REF) * BARO_COUNTS_PER_HPA;

    if (c < 0) {
        c = 0;
    } else if (c > 0xffffff) {
        c = 0xffffff;
    }
    return (uint32_t)(c + 0.5);
}

/* ISA barometric formula, QNH 1013.25 hPa */
static double baro_hpa_for_alt(double metres)
{
    return 1013.25 * pow(1.0 - metres / 44330.0, 5.25588);
}

/* runtime object property "data": the raw 24-bit code, settable after realize */
static void baro_get_data(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    uint32_t val = SKYTRAXX_BARO(obj)->code;
    visit_type_uint32(v, name, &val, errp);
}

static void baro_arm_target(SkytraxxBaroState *s, uint32_t target)
{
    s->target = target & 0xffffff;
    s->have_target = true;
    if (s->drift && !timer_pending(s->drift)) {
        timer_mod(s->drift, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 20);
    }
}

static void baro_set_data(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    uint32_t val;

    if (visit_type_uint32(v, name, &val, errp)) {
        baro_arm_target(SKYTRAXX_BARO(obj), val);
    }
}

/* runtime object property "alt-m": pressure altitude in metres (QNH 1013) */
static void baro_set_alt(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    double m;

    if (visit_type_number(v, name, &m, errp)) {
        baro_arm_target(SKYTRAXX_BARO(obj),
                        baro_code_for_hpa(baro_hpa_for_alt(m)));
    }
}

static void skytraxx_baro_reset_proto(SkytraxxBaroState *s)
{
    s->phase = 0;
    s->reading = false;
    s->reg = AD7799_REG_STATUS;
    s->shift_out = 0;
}

static int skytraxx_baro_set_cs(SSIPeripheral *dev, bool select)
{
    SkytraxxBaroState *s = SKYTRAXX_BARO(dev);

    /* a chip-select edge frames a new transfer */
    skytraxx_baro_reset_proto(s);
    return 0;
}

static uint32_t skytraxx_baro_transfer(SSIPeripheral *dev, uint32_t val)
{
    SkytraxxBaroState *s = SKYTRAXX_BARO(dev);
    uint8_t in = val & 0xff;
    uint8_t out = 0;

    /* 32 clocks high (4 x 0xff) reset the chip */
    if (in == 0xff) {
        if (++s->ff_run >= 4) {
            s->mode = 0;
            s->conf = 0;
            skytraxx_baro_reset_proto(s);
        }
        return 0xff;
    }
    s->ff_run = 0;

    if (s->phase == 0) {
        /* communications register write: start a register access */
        s->reading = (in >> 6) & 1;
        s->reg = (in >> 3) & 7;
        s->phase = ad7799_reg_bytes[s->reg];
        s->shift_out = 0;
        return 0;
    }

    if (s->reading) {
        switch (s->reg) {
        case AD7799_REG_STATUS:
            out = 0;                       /* /RDY low: data ready, no error */
            break;
        case AD7799_REG_ID:
            out = AD7799_ID;
            break;
        case AD7799_REG_DATA:
            out = (s->code >> (8 * (2 - s->shift_out))) & 0xff;
            break;
        case AD7799_REG_MODE:
            out = (s->mode >> (8 * (s->phase - 1))) & 0xff;
            break;
        case AD7799_REG_CONF:
            out = (s->conf >> (8 * (s->phase - 1))) & 0xff;
            break;
        default:
            out = 0;
            break;
        }
        s->shift_out++;
    } else {
        switch (s->reg) {
        case AD7799_REG_MODE:
            s->mode = (s->mode << 8) | in;
            break;
        case AD7799_REG_CONF:
            s->conf = (s->conf << 8) | in;
            break;
        default:
            break;
        }
    }

    if (--s->phase == 0) {
        s->reading = false;
        s->reg = AD7799_REG_STATUS;
    }
    return out;
}

#define BARO_SLEW_MS  20

static void skytraxx_baro_drift(void *opaque)
{
    SkytraxxBaroState *s = opaque;
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);

    if (s->have_target) {
        /* exponential slew towards the target, smoothing 1 Hz set-points */
        int32_t diff = (int32_t)s->target - (int32_t)s->code;

        if (diff > -4 && diff < 4) {
            s->code = s->target;
        } else {
            s->code = (s->code + diff / 4) & 0xffffff;
        }
    } else if (s->amplitude && s->period_ms) {
        double t = (now - s->t0) / 1000.0;
        double w = 2.0 * M_PI / (s->period_ms / 1000.0);

        s->code = (s->center + (int32_t)(s->amplitude * sin(w * t))) & 0xffffff;
    }
    timer_mod(s->drift, now + BARO_SLEW_MS);
}

static void skytraxx_baro_realize(SSIPeripheral *dev, Error **errp)
{
    SkytraxxBaroState *s = SKYTRAXX_BARO(dev);

    skytraxx_baro_reset_proto(s);
    s->ff_run = 0;
    if (!s->code) {
        s->code = s->center;
    }
    /* timer always runs: it does the sine drift and/or the runtime slew */
    s->t0 = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    s->drift = timer_new_ms(QEMU_CLOCK_VIRTUAL, skytraxx_baro_drift, s);
    timer_mod(s->drift, s->t0 + BARO_SLEW_MS);
}

static void skytraxx_baro_instance_init(Object *obj)
{
    /* runtime-settable (unlike the qdev properties, which lock after realize) */
    object_property_add(obj, "data", "uint32", NULL,
                        baro_get_data, baro_set_data, NULL, NULL);
    object_property_add(obj, "alt-m", "number", NULL,
                        NULL, baro_set_alt, NULL, NULL);
}

static const VMStateDescription vmstate_skytraxx_baro = {
    .name = "skytraxx-baro",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_SSI_PERIPHERAL(ssidev, SkytraxxBaroState),
        VMSTATE_UINT8(phase, SkytraxxBaroState),
        VMSTATE_UINT8(reg, SkytraxxBaroState),
        VMSTATE_BOOL(reading, SkytraxxBaroState),
        VMSTATE_UINT8(ff_run, SkytraxxBaroState),
        VMSTATE_UINT32(code, SkytraxxBaroState),
        VMSTATE_UINT8(shift_out, SkytraxxBaroState),
        VMSTATE_UINT16(mode, SkytraxxBaroState),
        VMSTATE_UINT16(conf, SkytraxxBaroState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property skytraxx_baro_props[] = {
    /*
     * Calibrated against the firmware's own altitude readout (QNH 1013):
     * the data code maps linearly to pressure at ~6.634e-5 hPa/count, so
     * 1013.25 hPa (0 m) is code 0xD0FD00.  center defaults to sea level;
     * a small amplitude keeps the vario alive instead of frozen at 0.0.
     */
    DEFINE_PROP_UINT32("code", SkytraxxBaroState, code, 0),
    DEFINE_PROP_UINT32("center", SkytraxxBaroState, center, 0xD0FD00),
    DEFINE_PROP_UINT32("amplitude", SkytraxxBaroState, amplitude, 0x1000),
    DEFINE_PROP_UINT32("period-ms", SkytraxxBaroState, period_ms, 12000),
};

static void skytraxx_baro_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    SSIPeripheralClass *k = SSI_PERIPHERAL_CLASS(klass);

    k->realize = skytraxx_baro_realize;
    k->transfer = skytraxx_baro_transfer;
    k->set_cs = skytraxx_baro_set_cs;
    k->cs_polarity = SSI_CS_LOW;
    dc->vmsd = &vmstate_skytraxx_baro;
    device_class_set_props(dc, skytraxx_baro_props);
}

static const TypeInfo skytraxx_baro_info = {
    .name          = TYPE_SKYTRAXX_BARO,
    .parent        = TYPE_SSI_PERIPHERAL,
    .instance_size = sizeof(SkytraxxBaroState),
    .instance_init = skytraxx_baro_instance_init,
    .class_init    = skytraxx_baro_class_init,
};

static void skytraxx_baro_register_types(void)
{
    type_register_static(&skytraxx_baro_info);
}

type_init(skytraxx_baro_register_types)
