#include "xinput.h"

#include <cstring>

#include "bt.h"
#include "device/usbd_pvt.h"
#include "pico/time.h"
#include "tusb.h"
#include "usb.h"
#include "usb_descriptors.h"
#include "usb_in_pacer.h"
#include "usb_mode.h"
#include "utils.h"

namespace {

constexpr uint16_t XINPUT_DPAD_UP        = 0x0001;
constexpr uint16_t XINPUT_DPAD_DOWN      = 0x0002;
constexpr uint16_t XINPUT_DPAD_LEFT      = 0x0004;
constexpr uint16_t XINPUT_DPAD_RIGHT     = 0x0008;
constexpr uint16_t XINPUT_DPAD_MASK      = 0x000F;
constexpr uint16_t XINPUT_START          = 0x0010;
constexpr uint16_t XINPUT_BACK           = 0x0020;
constexpr uint16_t XINPUT_LEFT_THUMB     = 0x0040;
constexpr uint16_t XINPUT_RIGHT_THUMB    = 0x0080;
constexpr uint16_t XINPUT_LEFT_SHOULDER  = 0x0100;
constexpr uint16_t XINPUT_RIGHT_SHOULDER = 0x0200;
constexpr uint16_t XINPUT_GUIDE          = 0x0400;
constexpr uint16_t XINPUT_A              = 0x1000;
constexpr uint16_t XINPUT_B              = 0x2000;
constexpr uint16_t XINPUT_X              = 0x4000;
constexpr uint16_t XINPUT_Y              = 0x8000;

constexpr uint8_t XUSB_GET_REPORT = 0x01;
constexpr uint8_t XUSB_SET_REPORT = 0x09;
constexpr uint8_t XUSB_REPORT_TYPE_INPUT = 0x01;
constexpr uint8_t XUSB_REPORT_TYPE_OUTPUT = 0x02;

struct __attribute__((packed)) XInputReport {
    uint8_t report_id;
    uint8_t report_size;
    uint16_t buttons;
    uint8_t left_trigger;
    uint8_t right_trigger;
    int16_t left_x;
    int16_t left_y;
    int16_t right_x;
    int16_t right_y;
    uint8_t reserved[6];
};

static_assert(sizeof(XInputReport) == 20);

// Map the asymmetric 0..255 DualSense range onto the full signed XInput range
// while keeping the physical centre (128) exactly at zero.
constexpr int16_t scale_axis(uint8_t value, bool invert) {
    const int32_t centered = static_cast<int32_t>(value) - 128;
    if (!invert) {
        return centered < 0
                   ? static_cast<int16_t>(centered * 256)
                   : static_cast<int16_t>((centered * 32767) / 127);
    }
    return centered < 0
               ? static_cast<int16_t>(((-centered) * 32767) / 128)
               : static_cast<int16_t>(-((centered * 32768) / 127));
}

static_assert(scale_axis(0, false) == -32768);
static_assert(scale_axis(128, false) == 0);
static_assert(scale_axis(255, false) == 32767);
static_assert(scale_axis(0, true) == 32767);
static_assert(scale_axis(128, true) == 0);
static_assert(scale_axis(255, true) == -32768);

// pico_cyw43_arch_poll and tud_task() both dispatch on core 0. The driver
// deliberately has no xfer_isr; only these main-loop callbacks mutate state.
constexpr XInputReport neutral_report{0, sizeof(XInputReport), 0, 0, 0, 0, 0, 0, 0, {}};
XInputReport latest_report = neutral_report;
alignas(4) XInputReport tx_report = neutral_report;
bool report_dirty = false;

// Real-time can receive a press and release within one HCI poll while USB
// still owns the preceding packet. Preserve at most one such reversal, with
// the actual button combination and triggers from the same sample. Never
// queue stick movement. Once an edge is sent, the next IN must catch up.
constexpr uint64_t EDGE_MAX_AGE_US = 2000;
struct ButtonEdge {
    uint16_t buttons;
    uint8_t left_trigger;
    uint8_t right_trigger;
    uint64_t received_us;
    bool valid;
};
ButtonEdge edge{};
uint64_t latest_received_us = 0;
uint16_t last_armed_buttons = 0;
bool catch_up = false;

alignas(4) uint8_t out_buffer[32]{};
alignas(4) uint8_t control_buffer[32]{};
alignas(4) XInputReport control_input_report = neutral_report;
uint8_t endpoint_in = 0;
uint8_t endpoint_out = 0;
uint8_t device_rhport = 0;
bool out_needs_arm = false;
bool out_halted = false;
bool in_halted = false;
bool control_output_pending = false;
SetStateData pending_output{};
uint64_t output_retry_us = 0;

// Each received BT frame is fresh, even if its mapped values are identical.
// Real-time arms on arrival; the fixed rates arm just before the host poll.
UsbInPacer pacer;

void send_pending_report();

bool xinput_ready() {
    return usb_xinput_mode() && !usb_keyboard_only && !usb_reconfiguring &&
           endpoint_in != 0 && endpoint_out != 0 && tud_ready();
}

void discard_output() {
    control_output_pending = false;
    pending_output = {};
    output_retry_us = 0;
}

// A full BT FIFO must not lose a motor stop. Keep just the newest command
// for each actuator and limit retries to one per ms while backpressured.
void flush_output() {
    if (!bt_is_connected()) {
        discard_output();
        return;
    }
    if (update_state(pending_output)) {
        pending_output = {};
        output_retry_us = 0;
    } else {
        output_retry_us = time_us_64() + 1000;
    }
}

uint16_t map_dpad(uint8_t direction) {
    switch (direction) {
        case 0: return XINPUT_DPAD_UP;
        case 1: return XINPUT_DPAD_UP | XINPUT_DPAD_RIGHT;
        case 2: return XINPUT_DPAD_RIGHT;
        case 3: return XINPUT_DPAD_RIGHT | XINPUT_DPAD_DOWN;
        case 4: return XINPUT_DPAD_DOWN;
        case 5: return XINPUT_DPAD_DOWN | XINPUT_DPAD_LEFT;
        case 6: return XINPUT_DPAD_LEFT;
        case 7: return XINPUT_DPAD_LEFT | XINPUT_DPAD_UP;
        default: return 0;
    }
}

void set_player_led(SetStateData &state, uint8_t animation) {
    uint8_t indicators = 0x1F;
    switch (animation) {
        case 0x00: // all off
            indicators = 0x00;
            break;
        case 0x02: // flash player 1, then on
        case 0x06: // player 1 on
            indicators = 0x04;
            break;
        case 0x03: // flash player 2, then on
        case 0x07: // player 2 on
            indicators = 0x0A;
            break;
        case 0x04: // flash player 3, then on
        case 0x08: // player 3 on
            indicators = 0x15;
            break;
        case 0x05: // flash player 4, then on
        case 0x09: // player 4 on
            indicators = 0x1B;
            break;
        default:
            // Blink/rotate patterns have no direct DualSense equivalent.
            // Lighting all five indicators still acknowledges the command.
            break;
    }

    state.AllowPlayerIndicators = 1;
    state.PlayerLight1 = indicators & 0x01;
    state.PlayerLight2 = (indicators >> 1) & 0x01;
    state.PlayerLight3 = (indicators >> 2) & 0x01;
    state.PlayerLight4 = (indicators >> 3) & 0x01;
    state.PlayerLight5 = (indicators >> 4) & 0x01;
}

void handle_output_report(const uint8_t *buffer, uint16_t len) {
    // tud_disconnect() only drops the pull-up. An already queued OUT or EP0
    // completion from the previous identity can still run on the next pass.
    if (!xinput_ready() || !bt_is_connected()) return;

    if (len >= 8 && buffer[0] == 0x00 && buffer[1] == 0x08) {
        // Wired Xbox 360 output: byte 3 = large/left motor,
        // byte 4 = small/right motor.
        pending_output.UseRumbleNotHaptics = 1;
        pending_output.EnableImprovedRumbleEmulation = 1;
        pending_output.RumbleEmulationLeft = buffer[3];
        pending_output.RumbleEmulationRight = buffer[4];
    } else if (len >= 3 && buffer[0] == 0x01 && buffer[1] == 0x03) {
        set_player_led(pending_output, buffer[2]);
    } else {
        return;
    }
    if (!output_retry_us) flush_output();
}

bool endpoint_xfer(uint8_t rhport, uint8_t endpoint, uint8_t *buffer,
                   uint16_t len) {
#if TUSB_VERSION_NUMBER >= 2100
    return usbd_edpt_xfer(rhport, endpoint, buffer, len, false);
#else
    return usbd_edpt_xfer(rhport, endpoint, buffer, len);
#endif
}

void arm_out_endpoint() {
    out_needs_arm = true;
    if (out_halted || usbd_edpt_busy(device_rhport, endpoint_out)) return;
    out_needs_arm = !endpoint_xfer(device_rhport, endpoint_out, out_buffer,
                                   sizeof(out_buffer));
}

void driver_init() {
    endpoint_in = 0;
    endpoint_out = 0;
    out_needs_arm = false;
    out_halted = false;
    in_halted = false;
    discard_output();
    edge = {};
    catch_up = false;
    last_armed_buttons = 0;
    pacer.reset();
}

bool driver_deinit() {
    driver_init();
    return true;
}

void driver_reset(uint8_t rhport) {
    driver_init();
    device_rhport = rhport;
}

uint16_t driver_open(uint8_t rhport, tusb_desc_interface_t const *itf_desc,
                     uint16_t max_len) {
    if (!usb_xinput_mode() || usb_keyboard_only ||
        max_len < sizeof(tusb_desc_interface_t) ||
        itf_desc->bLength != sizeof(tusb_desc_interface_t) ||
        itf_desc->bNumEndpoints != 2 ||
        itf_desc->bInterfaceClass != 0xFF ||
        itf_desc->bInterfaceSubClass != 0x5D ||
        itf_desc->bInterfaceProtocol != 0x01) {
        return 0;
    }

    const uint8_t *desc = reinterpret_cast<const uint8_t *>(itf_desc);
    uint16_t consumed = sizeof(tusb_desc_interface_t);
    uint8_t found_endpoints = 0;
    desc = tu_desc_next(desc);

    uint8_t in = 0, out = 0;
    while (consumed < max_len && found_endpoints < itf_desc->bNumEndpoints) {
        const uint8_t desc_len = tu_desc_len(desc);
        if (desc_len < 2 || consumed + desc_len > max_len) {
            return 0;
        }
        if (tu_desc_type(desc) == TUSB_DESC_ENDPOINT) {
            if (desc_len < sizeof(tusb_desc_endpoint_t)) return 0;
            const auto *ep_desc = reinterpret_cast<const tusb_desc_endpoint_t *>(desc);
            if (!usbd_edpt_open(rhport, ep_desc)) {
                return 0;
            }
            if (tu_edpt_dir(ep_desc->bEndpointAddress) == TUSB_DIR_IN) {
                in = ep_desc->bEndpointAddress;
            } else {
                out = ep_desc->bEndpointAddress;
            }
            found_endpoints++;
        }
        consumed += desc_len;
        desc = tu_desc_next(desc);
    }

    if (!in || !out) return 0;

    device_rhport = rhport;
    endpoint_in = in;
    endpoint_out = out;
    pacer.reset();
    memset(out_buffer, 0, sizeof(out_buffer));
    arm_out_endpoint();
    return consumed;
}

bool driver_control_xfer(uint8_t rhport, uint8_t stage,
                         tusb_control_request_t const *request) {
    if (rhport != device_rhport || !xinput_ready()) {
        control_output_pending = false;
        return false;
    }
    if (stage == CONTROL_STAGE_SETUP) control_output_pending = false;

    // TinyUSB handles the status stage itself. A real HALT aborts the DCD
    // transfer without a completion, whereas a bare CLEAR_FEATURE resets
    // the data toggle and the RP2 DCD reissues the existing transfer.
    if (stage == CONTROL_STAGE_SETUP &&
        request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT &&
        request->wValue == TUSB_REQ_FEATURE_EDPT_HALT &&
        (request->bRequest == TUSB_REQ_SET_FEATURE ||
         request->bRequest == TUSB_REQ_CLEAR_FEATURE)) {
        const bool halt = request->bRequest == TUSB_REQ_SET_FEATURE;
        if (request->wIndex == endpoint_out) {
            const bool resume = out_halted && !halt;
            out_halted = halt;
            if (resume) arm_out_endpoint();
        } else if (request->wIndex == endpoint_in) {
            if (in_halted && !halt) {
                report_dirty = true;
                edge.valid = false;
                catch_up = false;
                pacer.reset();
            }
            in_halted = halt;
        } else {
            return false;
        }
        return true;
    }
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS ||
        request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_INTERFACE ||
        request->wIndex != 0) {
        return false;
    }

    const uint8_t report_type = tu_u16_high(request->wValue);
    const uint8_t report_id = tu_u16_low(request->wValue);

    switch (request->bRequest) {
        case XUSB_GET_REPORT:
            if (request->bmRequestType_bit.direction != TUSB_DIR_IN ||
                report_type != XUSB_REPORT_TYPE_INPUT || report_id != 0x00 ||
                request->wLength == 0) {
                return false;
            }
            if (stage == CONTROL_STAGE_SETUP) {
                // EP0 owns this snapshot until the asynchronous control transfer
                // finishes, so do not expose latest_report directly.
                control_input_report = latest_report;
                return tud_control_xfer(rhport, request, &control_input_report,
                                        sizeof(control_input_report));
            }
            return true;

        case XUSB_SET_REPORT:
            if (request->bmRequestType_bit.direction != TUSB_DIR_OUT ||
                report_type != XUSB_REPORT_TYPE_OUTPUT || report_id > 1 ||
                request->wLength < 3 ||
                request->wLength > sizeof(control_buffer)) {
                return false;
            }
            if (stage == CONTROL_STAGE_SETUP) {
                memset(control_buffer, 0, sizeof(control_buffer));
                control_output_pending = tud_control_xfer(rhport, request, control_buffer,
                                                          request->wLength);
                return control_output_pending;
            }
            if (stage == CONTROL_STAGE_ACK) {
                if (!control_output_pending) return false;
                control_output_pending = false;
                handle_output_report(control_buffer, request->wLength);
            }
            return true;

        default:
            return false;
    }
}

bool driver_xfer(uint8_t rhport, uint8_t ep_addr, xfer_result_t result,
                 uint32_t transferred) {
    if (rhport != device_rhport) return false;
    if (ep_addr == endpoint_out) {
        if (!out_halted && result == XFER_RESULT_SUCCESS) {
            handle_output_report(out_buffer, transferred);
        }
        out_needs_arm = true;
        if (xinput_ready() && !out_halted) arm_out_endpoint();
        return true;
    }
    if (ep_addr != endpoint_in) return false;

    // TinyUSB has already released the endpoint. Send input that arrived
    // while it was busy, and let the completion anchor the poll phase.
    if (result == XFER_RESULT_SUCCESS) {
        pacer.on_complete(time_us_64());
    } else {
        report_dirty = true; // the host never got it
        pacer.reset();
    }
    send_pending_report();
    return true;
}

void send_pending_report() {
    if (!xinput_ready()) {
        edge.valid = false;
        catch_up = false;
        pacer.reset();
        return;
    }
    if (!report_dirty || in_halted || usbd_edpt_busy(device_rhport, endpoint_in)) return;

    const bool real_time = active_polling_mode() == 3;
    pacer.configure(real_time ? UsbInPacer::Policy::Immediate
                              : UsbInPacer::Policy::JustInTime,
                    polling_interval() * 1000u, false);

    const uint64_t now = time_us_64();
    if (!pacer.want_arm(now, report_dirty)) return;

    if (!usbd_edpt_claim(device_rhport, endpoint_in)) return;
    // TinyUSB/DCD owns this buffer until the asynchronous transfer completes.
    // Keep it separate from latest_report, which Bluetooth input may update.
    tx_report = latest_report;
    const bool send_edge = real_time && edge.valid && now - edge.received_us <= EDGE_MAX_AGE_US;
    if (send_edge) {
        tx_report.buttons = edge.buttons;
        tx_report.left_trigger = edge.left_trigger;
        tx_report.right_trigger = edge.right_trigger;
    }
    if (!endpoint_xfer(device_rhport, endpoint_in,
                       reinterpret_cast<uint8_t *>(&tx_report),
                       sizeof(tx_report))) {
        // TinyUSB releases the claim if the DCD rejects the transfer.
        return;
    }
    last_armed_buttons = tx_report.buttons;
    edge.valid = false;
    catch_up = send_edge;
    report_dirty = send_edge; // send the latest state even if BT goes quiet
    pacer.on_armed(now);
}

const usbd_class_driver_t xinput_driver = {
#if CFG_TUSB_DEBUG >= 2
    .name = "XINPUT",
#else
    .name = nullptr,
#endif
    .init = driver_init,
    .deinit = driver_deinit,
    .reset = driver_reset,
    .open = driver_open,
    .control_xfer_cb = driver_control_xfer,
    .xfer_cb = driver_xfer,
    .xfer_isr = nullptr,
    .sof = nullptr,
};

} // namespace

void xinput_init() {
    xinput_reset_input();
}

void xinput_on_dualsense_report(const uint8_t *data, uint16_t len) {
    if (data == nullptr || len < 10) return;
    // The native driver's synthetic disconnect sample is not exactly centred.
    if (!bt_is_connected()) {
        xinput_reset_input();
        send_pending_report();
        return;
    }

    XInputReport report = neutral_report;
    report.buttons = map_dpad(data[7] & 0x0F);

    if (data[7] & 0x10) report.buttons |= XINPUT_X; // Square
    if (data[7] & 0x20) report.buttons |= XINPUT_A; // Cross
    if (data[7] & 0x40) report.buttons |= XINPUT_B; // Circle
    if (data[7] & 0x80) report.buttons |= XINPUT_Y; // Triangle
    if (data[8] & 0x01) report.buttons |= XINPUT_LEFT_SHOULDER;
    if (data[8] & 0x02) report.buttons |= XINPUT_RIGHT_SHOULDER;
    if (data[8] & 0x10) report.buttons |= XINPUT_BACK; // Create
    if (data[8] & 0x20) report.buttons |= XINPUT_START; // Options
    if (data[8] & 0x40) report.buttons |= XINPUT_LEFT_THUMB;
    if (data[8] & 0x80) report.buttons |= XINPUT_RIGHT_THUMB;
    if (data[9] & 0x01) report.buttons |= XINPUT_GUIDE; // PS
    if (data[9] & 0x02) report.buttons |= XINPUT_BACK; // Touchpad click

    report.left_trigger = data[4];
    report.right_trigger = data[5];
    report.left_x = scale_axis(data[0], false);
    report.left_y = scale_axis(data[1], true);
    report.right_x = scale_axis(data[2], false);
    report.right_y = scale_axis(data[3], true);

    if (active_polling_mode() == 3) {
        if (report_dirty && !catch_up && latest_report.buttons != report.buttons) {
            // Preserve a sample only if the same bit changed and then changed
            // back before submission. Never OR samples into a nonexistent chord.
            const uint16_t previous = last_armed_buttons ^ latest_report.buttons;
            const uint16_t current = latest_report.buttons ^ report.buttons;
            // A direction-only intermediate must not crowd out a new action
            // (e.g. down, down-right, right+A in one Bluetooth dispatch).
            const bool action_first = !(previous & ~XINPUT_DPAD_MASK) &&
                                      (current & ~XINPUT_DPAD_MASK);
            edge = {latest_report.buttons, latest_report.left_trigger,
                    latest_report.right_trigger, latest_received_us,
                    (previous & current) != 0 && !action_first};
        }
        latest_received_us = time_us_64();
    }
    latest_report = report;
    report_dirty = true;
    // Arm right away if the pacer allows it, instead of waiting for the rest
    // of this main-loop pass to reach interrupt_loop().
    send_pending_report();
}

void xinput_task() {
    send_pending_report();
    if ((out_needs_arm || output_retry_us) && xinput_ready()) {
        if (out_needs_arm && !out_halted) arm_out_endpoint();
        if (output_retry_us && time_us_64() >= output_retry_us) flush_output();
    }
}

UsbInPacer::Stats xinput_pacer_stats() {
    return pacer.stats();
}

void xinput_reset_input() {
    discard_output();
    edge = {};
    last_armed_buttons = 0;
    catch_up = false;
    latest_report = neutral_report;
    report_dirty = true;
    pacer.reset();
}

void xinput_clear_controller_effects() {
    discard_output();
    if (!bt_is_connected()) return;

    SetStateData state{};
    // Select compatibility rumble so the zero motor values are consumed, and
    // explicitly disable both adaptive-trigger programs. Zero is the trigger
    // effect-off mode; merely changing the USB descriptor does not clear it.
    state.UseRumbleNotHaptics = 1;
    state.EnableImprovedRumbleEmulation = 1;
    state.AllowRightTriggerFFB = 1;
    state.AllowLeftTriggerFFB = 1;
    state.AllowPlayerIndicators = 1;
    update_state(state);
}

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = 1;
    return &xinput_driver;
}
