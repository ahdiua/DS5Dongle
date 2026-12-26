#ifndef DS5_BRIDGE_USB_MODE_H
#define DS5_BRIDGE_USB_MODE_H

#include <cstdint>

enum class UsbGamepadMode : uint8_t {
    DualSense,
    XInput,
};

// Callbacks and descriptors use the identity selected at USB enumeration.
// BOOTSEL feedback reflects the user's choice for the next full device.
bool usb_xinput_mode();
bool usb_xinput_selected();

// Toggle the runtime-only USB gamepad identity. The selected mode is not
// written to flash and only lasts for one controller connection. Returns
// false in CDC builds where the XUSB-only descriptor would drop the console.
bool usb_gamepad_toggle_mode();

// Called with the pull-up disabled and old endpoint callbacks gated.
void usb_gamepad_prepare_enumeration(bool keyboard_only);

// Forget the selection on Bluetooth disconnect. The suspended device keeps
// its existing USB identity until it can safely re-enumerate.
void usb_gamepad_on_controller_disconnect();

#endif // DS5_BRIDGE_USB_MODE_H
