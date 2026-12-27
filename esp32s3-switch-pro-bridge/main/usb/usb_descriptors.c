#include "usb_descriptors.h"

#include "hid_report.h"

#define EPNUM_HID_OUT 0x01
#define EPNUM_HID_IN 0x81
#define HID_POLL_INTERVAL_MS 1
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_INOUT_DESC_LEN)

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
};

#define REPORT_63_BYTES(id, direction) 0x85, id, 0x95, 0x3f, 0x09, 0x01, direction, 0x02
#define HID_INPUT_ITEM 0x81
#define HID_OUTPUT_ITEM 0x91

static const uint8_t s_hid_report_descriptor[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08,
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_SUBCOMMAND_REPLY, HID_INPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_FULL_STATE, HID_INPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_FULL_STATE_MCU, HID_INPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_SIMPLE_STATE, HID_INPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_COMMAND_ACK, HID_INPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_RUMBLE_SUBCOMMAND, HID_OUTPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_RUMBLE, HID_OUTPUT_ITEM),
    REPORT_63_BYTES(SWITCH_LEGACY_REPORT_ID_PROPRIETARY, HID_OUTPUT_ITEM),
    0xc0,
};

const tusb_desc_device_t usb_descriptors_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x057e,
    .idProduct = 0x2009,
    .bcdDevice = 0x0209,
    .iManufacturer = STRID_MANUFACTURER,
    .iProduct = STRID_PRODUCT,
    .iSerialNumber = STRID_SERIAL,
    .bNumConfigurations = 0x01,
};

const uint8_t usb_descriptors_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CONFIG_TOTAL_LEN, 0, 500),
    TUD_HID_INOUT_DESCRIPTOR(0, 0, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report_descriptor),
                             EPNUM_HID_OUT, EPNUM_HID_IN, SWITCH_LEGACY_REPORT_SIZE,
                             HID_POLL_INTERVAL_MS),
};

const char *usb_descriptors_strings[] = {
    [STRID_LANGID] = "",
    [STRID_MANUFACTURER] = "Nintendo Co., Ltd.",
    [STRID_PRODUCT] = "Nintendo Switch Pro Controller",
    [STRID_SERIAL] = "HA2F83JF",
};
const int usb_descriptors_string_count =
    sizeof(usb_descriptors_strings) / sizeof(usb_descriptors_strings[0]);

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_hid_report_descriptor;
}
