// SPDX-License-Identifier: FSL-1.1-ALv2
// USB description: one serial port called "HumanNeeded Pager".
#include "tusb.h"
#include "version.h"

const char *usbSerial(void);  // hw.cpp

// pid.codes' shared test id. Fine on our own bench, not allowed on units for sale: a real id is the
// PM's call (docs/pager-protocol.md). It must differ from the puck's, so the app doesn't open a pager.
#define USB_VID 0x1209
#define USB_PID 0x0001

enum { ITF_CDC, ITF_CDC_DATA, ITF_COUNT };
enum { STR_LANG, STR_MAKER, STR_PRODUCT, STR_SERIAL };

static const tusb_desc_device_t device = {
  .bLength = sizeof(tusb_desc_device_t),
  .bDescriptorType = TUSB_DESC_DEVICE,
  .bcdUSB = 0x0200,
  .bDeviceClass = TUSB_CLASS_MISC,
  .bDeviceSubClass = MISC_SUBCLASS_COMMON,
  .bDeviceProtocol = MISC_PROTOCOL_IAD,
  .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
  .idVendor = USB_VID,
  .idProduct = USB_PID,
  .bcdDevice = 0x0001,
  .iManufacturer = STR_MAKER,
  .iProduct = STR_PRODUCT,
  .iSerialNumber = STR_SERIAL,
  .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)
static const uint8_t configuration[] = {
  TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_LEN, 0, 100),  // 100 mA: the charger takes 67
  TUD_CDC_DESCRIPTOR(ITF_CDC, 0, 0x81, 8, 0x02, 0x82, 64),
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&device; }
const uint8_t *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return configuration; }

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
  static uint16_t out[32];
  (void)langid;
  const char *s;
  switch (index) {
    case STR_LANG: out[0] = (TUSB_DESC_STRING << 8) | 4; out[1] = 0x0409; return out;
    case STR_MAKER: s = "HumanNeeded"; break;
    case STR_PRODUCT: s = "HumanNeeded Pager"; break;
    case STR_SERIAL: s = usbSerial(); break;
    default: return NULL;
  }
  int n = 0;
  for (; s[n] && n < 31; n++) out[1 + n] = s[n];
  out[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
  return out;
}
