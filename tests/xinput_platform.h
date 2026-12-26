#pragma once

#include <cassert>
#include <cstdint>

#include "bt.h"
#include "usb.h"
#include "usb_descriptors.h"
#include "usb_mode.h"

// Expose the driver through the same class callback table used by TinyUSB.
#ifdef _MSC_VER
#define __attribute__(x)
#endif
#define TUSB_VERSION_NUMBER 2100
#define CFG_TUSB_DEBUG 0
enum {
    TUSB_DESC_DEVICE = 1, TUSB_DESC_CONFIGURATION = 2, TUSB_DESC_STRING = 3,
    TUSB_DESC_INTERFACE = 4, TUSB_DESC_ENDPOINT = 5, CFG_TUD_ENDPOINT0_SIZE = 64,
    TUSB_DIR_OUT = 0, TUSB_DIR_IN = 1, TUSB_REQ_TYPE_STANDARD = 0, TUSB_REQ_TYPE_CLASS = 1,
    TUSB_REQ_RCPT_INTERFACE = 1, TUSB_REQ_RCPT_ENDPOINT = 2,
    TUSB_REQ_FEATURE_EDPT_HALT = 0, TUSB_REQ_SET_FEATURE = 3, TUSB_REQ_CLEAR_FEATURE = 1,
    CONTROL_STAGE_SETUP = 1, CONTROL_STAGE_DATA = 2, CONTROL_STAGE_ACK = 3,
    XFER_RESULT_SUCCESS = 0, XFER_RESULT_FAILED = 1
};
using xfer_result_t = int;

struct tusb_desc_device_t {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
struct tusb_desc_interface_t {
    uint8_t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints;
    uint8_t bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface;
};
struct tusb_desc_endpoint_t {
    uint8_t bLength, bDescriptorType, bEndpointAddress, attributes, packet_size[2], interval;
};
struct tusb_control_request_t {
    struct { uint8_t type, recipient, direction; } bmRequestType_bit;
    uint8_t bRequest;
    uint16_t wValue, wIndex, wLength;
};
struct usbd_class_driver_t {
    const char *name;
    void (*init)();
    bool (*deinit)();
    void (*reset)(uint8_t);
    uint16_t (*open)(uint8_t, const tusb_desc_interface_t *, uint16_t);
    bool (*control_xfer_cb)(uint8_t, uint8_t, const tusb_control_request_t *);
    bool (*xfer_cb)(uint8_t, uint8_t, xfer_result_t, uint32_t);
    void *xfer_isr, *sof;
};
const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *);
inline uint8_t tu_u16_low(uint16_t v) { return v & 255; }
inline uint8_t tu_u16_high(uint16_t v) { return v >> 8; }
inline const uint8_t *tu_desc_next(const uint8_t *d) { return d + d[0]; }
inline int tu_desc_len(const uint8_t *d) { return d[0]; }
inline int tu_desc_type(const uint8_t *d) { return d[1]; }
inline int tu_edpt_dir(uint8_t ep) { return ep >> 7; }

inline uint64_t now;
inline uint64_t time_us_64() { return now; }
struct Settings { bool enable_usb_sn; };
inline Settings settings;
inline Settings &get_config() { return settings; }
inline uint8_t mode = 3;
inline uint8_t active_polling_mode() { return mode; }
inline uint8_t polling_interval() { return mode == 0 ? 4 : mode == 1 ? 2 : 1; }
inline bool usb_reconfiguring, usb_keyboard_only;
inline bool ready = true, xinput = true, connected = true;
inline bool tud_ready() { return ready; }
inline bool usb_xinput_mode() { return xinput; }
inline bool bt_is_connected() { return connected; }

struct Endpoint {
    bool busy, reject;
    uint8_t *buffer;
    unsigned arms;
};
inline Endpoint in, out;
inline Endpoint &endpoint(uint8_t ep) {
    assert(ep == 0x81 || ep == 0x02);
    return ep == 0x81 ? in : out;
}
inline bool usbd_edpt_open(uint8_t, const tusb_desc_endpoint_t *ep) {
    return ep->attributes == 3 && ep->packet_size[0] == 32;
}
inline bool usbd_edpt_claim(uint8_t, uint8_t ep) { return !endpoint(ep).busy; }
inline bool usbd_edpt_busy(uint8_t, uint8_t ep) { return endpoint(ep).busy; }
inline bool usbd_edpt_xfer(uint8_t, uint8_t ep, uint8_t *buf, uint16_t len, bool) {
    auto &e = endpoint(ep);
    assert(!e.busy && len == (ep == 0x81 ? 20 : 32));
    if (e.reject) return false;
    e.busy = true;
    e.buffer = buf;
    ++e.arms;
    return true;
}
inline uint8_t *control;
inline bool tud_control_xfer(uint8_t, const tusb_control_request_t *, void *data, uint16_t) {
    control = static_cast<uint8_t *>(data);
    return true;
}

struct SetStateData {
    uint8_t UseRumbleNotHaptics, EnableImprovedRumbleEmulation;
    uint8_t RumbleEmulationLeft, RumbleEmulationRight;
    uint8_t AllowPlayerIndicators, PlayerLight1, PlayerLight2, PlayerLight3, PlayerLight4, PlayerLight5;
    uint8_t AllowRightTriggerFFB, AllowLeftTriggerFFB;
};
inline bool fifo_full;
inline unsigned writes, attempts;
inline SetStateData last;
inline bool update_state(const SetStateData &state) {
    ++attempts;
    if (!connected || fifo_full) return false;
    ++writes;
    last = state;
    return true;
}
