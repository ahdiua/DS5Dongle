#include "usb_mode.h"

#include <cstdio>

#include "bt.h"
#include "button_shortcut.h"
#include "config.h"
#include "tusb.h"
#include "usb.h"
#include "wake.h"
#include "xinput.h"

#ifndef ENABLE_SERIAL
#define ENABLE_SERIAL 0
#endif

namespace {

UsbGamepadMode selected_mode = UsbGamepadMode::DualSense;
UsbGamepadMode usb_mode = UsbGamepadMode::DualSense;

} // namespace

bool usb_xinput_selected() {
    return selected_mode == UsbGamepadMode::XInput;
}

bool usb_xinput_mode() {
    return usb_mode == UsbGamepadMode::XInput;
}

bool usb_gamepad_toggle_mode() {
#if ENABLE_SERIAL
    printf("[USB] XInput unavailable with USB CDC enabled\n");
    return false;
#else
    selected_mode = usb_xinput_selected() ? UsbGamepadMode::DualSense : UsbGamepadMode::XInput;
    cancel_host_sleep();
    // While waiting for a controller keep the wake keyboard on the bus. If
    // detached in standby it could never see the resume needed to reconnect.
    if (!bt_is_connected()) {
        if (usb_sleep_mode && !get_config().enable_wake && !tud_suspended()) {
            tud_disconnect();
        }
    } else if (!wake_defer_gamepad_switch()) {
        usb_reconnect(false);
    }
    return true;
#endif
}

void usb_gamepad_prepare_enumeration(bool keyboard_only) {
    const auto next = keyboard_only ? UsbGamepadMode::DualSense : selected_mode;
    if (next != usb_mode && bt_is_connected()) {
        // Discard packets from the old USB identity before enqueueing the
        // final actuator state. The BT link stays up across a USB switch.
        bt_discard_pending_output();
        xinput_clear_controller_effects();
    }
    usb_mode = next;
    xinput_reset_input();
    button_shortcut_reset();
}

void usb_gamepad_on_controller_disconnect() {
    selected_mode = UsbGamepadMode::DualSense;
    if (usb_xinput_mode()) {
        // The host may still poll XUSB until the wake task can re-enumerate.
        // Leave IN available for the neutral report, including busy retries.
        xinput_reset_input();
    }
}
