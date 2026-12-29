/*
 * Skytraxx 2.0 variometer (AT32UC3A0512 based)
 *
 * Firmware: -bios <file>, either
 *  - an update file (.skt): "AVR32", 16 byte UUID, CRC32 (big endian) of
 *    the payload, then the application image linked at 0x80008000, or
 *  - a raw application image (linked at 0x80008000), or
 *  - a full 512 KiB flash dump (bootloader included).
 * Without a bootloader in flash, a two-instruction stub at 0x80000000
 * jumps to the application, as the original bootloader would.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/datadir.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "system/system.h"
#include "system/reset.h"
#include "hw/avr32/uc3a.h"
#include "hw/avr32/ra8806.h"
#include "hw/core/irq.h"
#include "qemu/timer.h"
#include "ui/input.h"
#include "standard-headers/linux/input-event-codes.h"
#include "hw/ssi/ssi.h"
#include "hw/sd/sd.h"
#include "system/blockdev.h"
#include "system/block-backend.h"
#include <zlib.h>

#define SKT_MAGIC       "AVR32"
#define SKT_HEADER_SIZE 25
#define SKT_APP_OFFSET  0x8000      /* 0x80008000: after the bootloader */

struct Skytraxx2MachineState {
    MachineState parent_obj;
    UC3ASocState soc;
    DeviceState *lcd;
    DeviceState *baro;
    QEMUTimer *power_key_timer;
    uint32_t power_hold_ms;
    bool power_key_down;
};
typedef struct Skytraxx2MachineState Skytraxx2MachineState;

#define TYPE_SKYTRAXX2_MACHINE MACHINE_TYPE_NAME("skytraxx2")
OBJECT_DECLARE_SIMPLE_TYPE(Skytraxx2MachineState, SKYTRAXX2_MACHINE)

/*
 * LCD on GPIO port B (8080 bus, bit-banged through the CPU local bus):
 * PB24-PB31 = D0-D7, PB22 = WR, PB21 = RS, PB23 = CS, PB20 = RD
 */
#define LCD_PORT_PIN(n) (32 + (n))

/* microSD card in SPI mode on SPI1, chip select NPCS1 */
#define SKY_SD_SPI 1
#define SKY_SD_CS  1

/* pressure sensor (AD7799) on SPI0, chip select NPCS0 */
#define SKY_BARO_SPI 0
#define SKY_BARO_CS  0

#define SKY_PIN_CHARGER 2       /* PA02: low while a charger is connected */

/* Front keys, active low with external pull-ups, and their key codes */
#define SKY_PIN_KEY_ENTER 26    /* code 0x1a, power on / OK */
#define SKY_PIN_KEY_UP    25    /* code 0x19 */
#define SKY_PIN_KEY_DOWN  27    /* code 0x1b */
#define SKY_PIN_KEY_ESC   20    /* code 0x14 */
#define SKY_PIN_KEY_POWER (32 + 7)  /* PB7, held to switch off */

/*
 * The firmware switches off again unless OK is still held when the boot
 * splash ends; hold it this long after reset (machine property power-hold-ms)
 */
#define SKY_POWER_ON_HOLD_MS 6000
/*
 * The firmware only notices the key if it is pressed while it already
 * runs (it waits for the edge), so press it a moment after reset.
 */
#define SKY_POWER_ON_DELAY_MS 500

static void sky_set_pin(Skytraxx2MachineState *sms, int pin, int level)
{
    qemu_set_irq(qdev_get_gpio_in(DEVICE(&sms->soc.gpio), pin), level);
}

static void sky_power_key_timer(void *opaque)
{
    Skytraxx2MachineState *sms = opaque;

    if (!sms->power_key_down) {
        sms->power_key_down = true;
        sky_set_pin(sms, SKY_PIN_KEY_ENTER, 0);
        timer_mod(sms->power_key_timer,
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + sms->power_hold_ms);
    } else {
        sms->power_key_down = false;
        sky_set_pin(sms, SKY_PIN_KEY_ENTER, 1);
    }
}

/* machines are not devices, so the input handler finds the board here */
static Skytraxx2MachineState *sky_machine;

static void sky_key_event(DeviceState *dev, QemuConsole *src,
                          QemuInputEvent *evt)
{
    Skytraxx2MachineState *sms = sky_machine;
    int pin;

    /* evt->key.key is a Linux input key code */
    switch (evt->key.key) {
    case KEY_ENTER:
    case KEY_KPENTER:
    case KEY_SPACE:
        pin = SKY_PIN_KEY_ENTER;
        break;
    case KEY_UP:
    case KEY_LEFT:
        pin = SKY_PIN_KEY_UP;
        break;
    case KEY_DOWN:
    case KEY_RIGHT:
        pin = SKY_PIN_KEY_DOWN;
        break;
    case KEY_ESC:
    case KEY_BACKSPACE:
        pin = SKY_PIN_KEY_ESC;
        break;
    case KEY_P:
        pin = SKY_PIN_KEY_POWER;
        break;
    default:
        return;
    }
    sky_set_pin(sms, pin, !evt->key.down);
}

static const QemuInputHandler sky_keys_handler = {
    .name  = "Skytraxx keys",
    .mask  = INPUT_EVENT_MASK_KEY,
    .event = sky_key_event,
};

static void skytraxx2_reset(MachineState *machine, ResetType type)
{
    Skytraxx2MachineState *sms = SKYTRAXX2_MACHINE(machine);

    qemu_devices_reset(type);
    /* press and hold OK like a user switching the device on */
    sms->power_key_down = false;
    sky_set_pin(sms, SKY_PIN_KEY_ENTER, 1);
    if (sms->power_hold_ms) {
        timer_mod(sms->power_key_timer,
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + SKY_POWER_ON_DELAY_MS);
    } else {
        timer_del(sms->power_key_timer);
    }
}


static void skytraxx2_load_firmware(Skytraxx2MachineState *sms,
                                    const char *name)
{
    UC3AFlashcState *fc = &sms->soc.flashc;
    uint8_t *flash = memory_region_get_ram_ptr(&fc->flash);
    g_autofree char *path = qemu_find_file(QEMU_FILE_TYPE_BIOS, name);
    g_autofree uint8_t *data = NULL;
    g_autoptr(GError) gerr = NULL;
    const uint8_t *img;
    gsize len, img_len;
    uint32_t offset = SKT_APP_OFFSET;

    if (!path || !g_file_get_contents(path, (gchar **)&data, &len, &gerr)) {
        error_report("skytraxx2: cannot read firmware '%s'%s%s", name,
                     gerr ? ": " : "", gerr ? gerr->message : "");
        exit(1);
    }

    img = data;
    img_len = len;
    if (len > SKT_HEADER_SIZE && !memcmp(data, SKT_MAGIC, 5)) {
        uint32_t want = ldl_be_p(data + 21);
        uint32_t crc;

        img = data + SKT_HEADER_SIZE;
        img_len = len - SKT_HEADER_SIZE;
        crc = crc32(0, img, img_len);
        if (crc != want) {
            warn_report("skytraxx2: firmware CRC mismatch "
                        "(file 0x%08x, computed 0x%08x)", want, crc);
        }
    } else if (len == fc->flash_size) {
        offset = 0;     /* full flash dump with bootloader */
    }

    if (offset + img_len > fc->flash_size) {
        error_report("skytraxx2: firmware too large (%zu bytes)", img_len);
        exit(1);
    }
    memcpy(flash + offset, img, img_len);

    if (offset) {
        /* lddpc pc, [pc + 4]; .word 0x80000000 + offset */
        static const uint8_t stub[4] = { 0x48, 0x1f, 0x00, 0x00 };
        memcpy(flash, stub, sizeof(stub));
        stl_be_p(flash + 4, UC3A_FLASH_BASE + offset);
    }
    memory_region_set_dirty(&fc->flash, 0, fc->flash_size);
}

static void skytraxx2_init(MachineState *machine)
{
    Skytraxx2MachineState *sms = SKYTRAXX2_MACHINE(machine);

    object_initialize_child(OBJECT(machine), "soc", &sms->soc, TYPE_UC3A_SOC);
    qdev_prop_set_uint32(DEVICE(&sms->soc), "osc0-hz", 12000000);
    for (int i = 0; i < UC3A_NUM_USART; i++) {
        qdev_prop_set_chr(DEVICE(&sms->soc.usart[i]), "chardev", serial_hd(i));
    }
    /* ADC0: battery voltage divider; > 699 counts means battery OK */
    qdev_prop_set_uint32(DEVICE(&sms->soc.adc), "ch0", 820);
    sysbus_realize(SYS_BUS_DEVICE(&sms->soc), &error_fatal);

    sms->lcd = qdev_new(TYPE_RA8806);
    qdev_realize_and_unref(sms->lcd, NULL, &error_fatal);
    for (int i = 0; i < 8; i++) {
        qdev_connect_gpio_out(DEVICE(&sms->soc.gpio), LCD_PORT_PIN(24 + i),
                              qdev_get_gpio_in(sms->lcd, i));
    }
    qdev_connect_gpio_out(DEVICE(&sms->soc.gpio), LCD_PORT_PIN(22),
                          qdev_get_gpio_in(sms->lcd, 8));
    qdev_connect_gpio_out(DEVICE(&sms->soc.gpio), LCD_PORT_PIN(21),
                          qdev_get_gpio_in(sms->lcd, 9));
    qdev_connect_gpio_out(DEVICE(&sms->soc.gpio), LCD_PORT_PIN(23),
                          qdev_get_gpio_in(sms->lcd, 10));
    qdev_connect_gpio_out(DEVICE(&sms->soc.gpio), LCD_PORT_PIN(20),
                          qdev_get_gpio_in(sms->lcd, 11));

    /* SD card: -drive if=sd,format=raw,file=sdcard.img */
    {
        SSIBus *bus = (SSIBus *)qdev_get_child_bus(
                          DEVICE(&sms->soc.spi[SKY_SD_SPI]), "spi");
        DeviceState *sddev = ssi_create_peripheral(bus, "ssi-sd");
        DriveInfo *dinfo = drive_get(IF_SD, 0, 0);
        DeviceState *card = qdev_new(TYPE_SD_CARD_SPI);

        qdev_prop_set_drive_err(card, "drive",
                                dinfo ? blk_by_legacy_dinfo(dinfo) : NULL,
                                &error_fatal);
        qdev_realize_and_unref(card, qdev_get_child_bus(sddev, "sd-bus"),
                               &error_fatal);
        /* sysbus IRQ 0 is the SPI interrupt, 1..4 are NPCS0..3 */
        sysbus_connect_irq(SYS_BUS_DEVICE(&sms->soc.spi[SKY_SD_SPI]),
                           1 + SKY_SD_CS,
                           qdev_get_gpio_in_named(sddev, SSI_GPIO_CS, 0));
    }

    /* pressure sensor: AD7799 on SPI0, chip select NPCS0 */
    {
        SSIBus *bus = (SSIBus *)qdev_get_child_bus(
                          DEVICE(&sms->soc.spi[SKY_BARO_SPI]), "spi");
        DeviceState *baro = qdev_new("skytraxx-baro");
        const char *e;

        sms->baro = baro;
        /* stable QOM path /machine/baro for runtime control (qom-set code) */
        object_property_add_child(OBJECT(machine), "baro", OBJECT(baro));
        if ((e = getenv("SKY_BARO_CODE"))) {
            qdev_prop_set_uint32(baro, "code", strtoul(e, NULL, 0));
        }
        if ((e = getenv("SKY_BARO_CENTER"))) {
            qdev_prop_set_uint32(baro, "center", strtoul(e, NULL, 0));
        }
        if ((e = getenv("SKY_BARO_AMP"))) {
            qdev_prop_set_uint32(baro, "amplitude", strtoul(e, NULL, 0));
        }
        if ((e = getenv("SKY_BARO_PERIOD"))) {
            qdev_prop_set_uint32(baro, "period-ms", strtoul(e, NULL, 0));
        }
        qdev_realize_and_unref(baro, BUS(bus), &error_fatal);
        sysbus_connect_irq(SYS_BUS_DEVICE(&sms->soc.spi[SKY_BARO_SPI]),
                           1 + SKY_BARO_CS,
                           qdev_get_gpio_in_named(baro, SSI_GPIO_CS, 0));
    }

    /* PA02 high: no charger connected, boot normally instead of charge mode */
    sky_set_pin(sms, SKY_PIN_CHARGER, 1);
    /* keys released */
    sky_set_pin(sms, SKY_PIN_KEY_ENTER, 1);
    sky_set_pin(sms, SKY_PIN_KEY_UP, 1);
    sky_set_pin(sms, SKY_PIN_KEY_DOWN, 1);
    sky_set_pin(sms, SKY_PIN_KEY_ESC, 1);
    sky_set_pin(sms, SKY_PIN_KEY_POWER, 1);
    sms->power_key_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL,
                                        sky_power_key_timer, sms);
    sky_machine = sms;
    qemu_input_handler_activate(
        qemu_input_handler_register(NULL, &sky_keys_handler));

    if (!machine->firmware) {
        error_report("skytraxx2: no firmware given, use -bios <file.skt>");
        exit(1);
    }
    skytraxx2_load_firmware(sms, machine->firmware);
}

static void skytraxx2_instance_init(Object *obj)
{
    SKYTRAXX2_MACHINE(obj)->power_hold_ms = SKY_POWER_ON_HOLD_MS;
}

static void skytraxx2_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Skytraxx 2.0 variometer (AT32UC3A0512)";
    mc->init = skytraxx2_init;
    mc->reset = skytraxx2_reset;
    object_class_property_add_uint32_ptr(oc, "power-hold-ms",
                              offsetof(Skytraxx2MachineState, power_hold_ms),
                              OBJ_PROP_FLAG_READWRITE);
    object_class_property_set_description(oc, "power-hold-ms",
        "How long OK/power is held after reset (ms), 0 = not at all");
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
    mc->no_parallel = 1;
}

static const TypeInfo skytraxx2_machine_info = {
    .name          = TYPE_SKYTRAXX2_MACHINE,
    .parent        = TYPE_MACHINE,
    .instance_size = sizeof(Skytraxx2MachineState),
    .instance_init = skytraxx2_instance_init,
    .class_init    = skytraxx2_class_init,
};

static void skytraxx2_register_types(void)
{
    type_register_static(&skytraxx2_machine_info);
}

type_init(skytraxx2_register_types)
