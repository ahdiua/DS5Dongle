#ifndef DS5_BRIDGE_XINPUT_H
#define DS5_BRIDGE_XINPUT_H

#include <cstdint>

#include "usb_in_pacer.h"

// Feed a 63-byte DualSense USB-format input payload (the bytes after the
// Bluetooth 0x31 header) into the Xbox 360 report mapper.
void xinput_on_dualsense_report(const uint8_t *data, uint16_t len);

// Initialize the mapper. Call the mapper, task and USB callbacks on core 0.
void xinput_init();

// Main-loop hook: drives just-in-time deadlines and retries. Fresh input is
// also armed directly from xinput_on_dualsense_report() and on IN completion.
void xinput_task();

// Input-report pacing counters, for debug logging.
UsbInPacer::Stats xinput_pacer_stats();

// Forget input, pending button edges and deferred output on disconnect or
// before changing USB identity.
void xinput_reset_input();

// Clear effects that cannot be represented after changing USB identity.
void xinput_clear_controller_effects();

#endif // DS5_BRIDGE_XINPUT_H
