#pragma once

#include <stdint.h>
#include "tusb.h"

/* Descriptors of a wired Nintendo Switch Pro Controller. */
extern const tusb_desc_device_t usb_descriptors_device;
extern const uint8_t usb_descriptors_configuration[];
extern const char *usb_descriptors_strings[];
extern const int usb_descriptors_string_count;
