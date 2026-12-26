#include <algorithm>
#include <cstring>
#include <iterator>

#include "xinput_platform.h"
#include "xinput.h"
#include "xinput_descriptors.h"

static const usbd_class_driver_t *driver;
constexpr uint8_t EP_IN = 0x81, EP_OUT = 0x02;
constexpr uint16_t A = 0x1000, B = 0x2000;

static void mount(uint8_t polling = 3, bool reject_out = false) {
    mode = polling;
    ready = xinput = connected = true;
    usb_keyboard_only = usb_reconfiguring = fifo_full = false;
    in = out = {};
    out.reject = reject_out;
    driver->reset(0);
    xinput_reset_input();
    const auto *cfg = xinput_configuration_descriptor(polling_interval());
    const auto *itf = reinterpret_cast<const tusb_desc_interface_t *>(cfg + cfg[0]);
    assert(cfg[2] == 48 && cfg[4] == 1 && cfg[7] == 0x80);
    assert(cfg[36] == EP_IN && cfg[40] == polling_interval());
    assert(cfg[43] == EP_OUT && cfg[47] == 8);
    assert(driver->open(0, itf, cfg[2] - cfg[0]) == 39);
    assert(out.busy == !reject_out);
}

static void sample(uint8_t face = 0, uint8_t stick = 128,
                   uint8_t lt = 0, uint8_t rt = 0) {
    uint8_t raw[63] = {stick, 128, 128, 128, lt, rt, 0, uint8_t(8 | face)};
    xinput_on_dualsense_report(raw, sizeof(raw));
}

static uint16_t word(const uint8_t *buf, uint8_t offset = 2) {
    assert(buf);
    return buf[offset] | (buf[offset+1] << 8);
}

static void complete_in(int result = XFER_RESULT_SUCCESS) {
    assert(in.busy);
    in.busy = false;
    assert(driver->xfer_cb(0, EP_IN, result, 20));
}

static void output(std::initializer_list<uint8_t> data) {
    assert(out.busy && data.size() <= 32);
    std::copy(data.begin(), data.end(), out.buffer);
    out.busy = false;
    assert(driver->xfer_cb(0, EP_OUT, XFER_RESULT_SUCCESS, static_cast<uint32_t>(data.size())));
}

static void descriptors_and_mapping() {
    for (bool enabled : {false, true, false}) {
        settings.enable_usb_sn = enabled;
        const auto *d = xinput_device_descriptor();
        assert(d[0] == 18 && word(d, 8) == 0x045e && word(d, 10) == 0x028e);
        assert(d[16] == (enabled ? 3 : 0));
    }
    mount();
    uint8_t raw[63] = {0, 0, 255, 255, 12, 250, 0, 8};
    xinput_on_dualsense_report(raw, 9);
    assert(!in.busy);
    for (int i = 0; i < 16; ++i) {
        const uint8_t dpad[16] = {1, 9, 8, 10, 2, 6, 4, 5};
        raw[7] = i;
        xinput_on_dualsense_report(raw, sizeof(raw));
        assert(in.busy && in.buffer[0] == 0 && in.buffer[1] == 20);
        assert(word(in.buffer) == dpad[i]);
        assert(in.buffer[4] == 12 && in.buffer[5] == 250);
        assert(word(in.buffer, 6) == 0x8000 && word(in.buffer, 8) == 0x7fff);
        assert(word(in.buffer, 10) == 0x7fff && word(in.buffer, 12) == 0x8000);
        complete_in();
    }
    const uint16_t expected[] = {
        0x4000, A, B, 0x8000, 0x100, 0x200, 0, 0, 0x20, 0x10, 0x40, 0x80,
        0x400, 0x20, 0, 0, 0, 0, 0, 0
    };
    for (unsigned i = 0; i < std::size(expected); ++i) {
        const uint32_t buttons = 8u | (16u << i);
        raw[7] = buttons;
        raw[8] = buttons >> 8;
        raw[9] = buttons >> 16;
        xinput_on_dualsense_report(raw, sizeof(raw));
        assert(word(in.buffer) == expected[i]);
        complete_in();
    }
    connected = false;
    xinput_on_dualsense_report(raw, sizeof(raw));
    assert(in.busy && std::all_of(in.buffer + 2, in.buffer + 20, [](uint8_t x) { return x == 0; }));
    complete_in();
}

static void realtime_input() {
    mount();
    sample();
    assert(in.busy && in.arms == 1); // armed before the next loop pass
    sample(0x20, 0, 11, 19);
    sample(0, 255, 0, 0);
    assert(word(in.buffer) == 0 && word(in.buffer, 6) == 0); // still USB-owned
    now += 1000;
    complete_in();
    assert(in.busy && word(in.buffer) == A && word(in.buffer, 6) == 32767);
    assert(in.buffer[4] == 11 && in.buffer[5] == 19);
    now += 1000;
    complete_in(); // no further BT samples needed for the release
    assert(in.busy && word(in.buffer) == 0 && !in.buffer[4] && !in.buffer[5]);
    complete_in();
    assert(!in.busy);
    sample(0, 255);
    assert(in.busy); // identical BT samples remain fresh
    sample(0, 0);
    sample(0, 128);
    complete_in();
    assert(in.busy && word(in.buffer, 6) == 0);
    complete_in();
    assert(!in.busy); // sticks alone never build a backlog

    sample();
    sample(0x20);
    sample(0x40);
    complete_in();
    assert(word(in.buffer) == A); // never create A+B
    sample();
    sample(0x40);
    complete_in();
    assert(word(in.buffer) == B); // catch up even under continuing bursts
    complete_in();
    assert(!in.busy);

    sample();
    sample(0x20);
    sample();
    now += 2001;
    complete_in();
    assert(word(in.buffer) == 0); // expire an old edge after a stalled poll
    complete_in();
    assert(!in.busy);

    in.reject = true;
    sample(0x20);
    assert(!in.busy);
    in.reject = false;
    xinput_task();
    assert(in.busy && word(in.buffer) == A);
    complete_in(XFER_RESULT_FAILED);
    assert(in.busy && word(in.buffer) == A);
    complete_in();

    // One HCI dispatch, then a release during the following USB interval.
    // A direction-only snapshot cannot displace right+A or create down+A.
    sample();
    uint8_t raw[63] = {128, 128, 128, 128};
    for (uint8_t buttons : {4, 3, 0x22}) {
        raw[7] = buttons;
        xinput_on_dualsense_report(raw, sizeof(raw));
    }
    complete_in();
    assert(word(in.buffer) == (8 | A));
    sample();
    complete_in();
    assert(word(in.buffer) == 0);
    complete_in();
    assert(!in.busy);
}

static void fixed_input() {
    for (uint8_t rate : {0, 1, 2}) {
        mount(rate);
        sample();
        complete_in();
        sample(0x20);
        sample(0x40);
        assert(!in.busy);
        now += 1000 * polling_interval() - 1;
        xinput_task();
        assert(in.busy && word(in.buffer) == B);
        complete_in();
        now += 10000;
        xinput_task();
        assert(!in.busy);
    }
}

static void control_reports() {
    mount();
    sample(0x20);
    tusb_control_request_t get{{1, 1, 1}, 1, 0x100, 0, 20};
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &get));
    sample(0x40);
    assert(word(control) == A); // EP0 snapshot isolated from new samples
    get.bmRequestType_bit.direction = 0;
    assert(!driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &get));
    tusb_control_request_t set{{1, 1, 0}, 9, 0x200, 0, 8};
    const uint8_t payload[] = {0, 8, 0, 99, 77, 0, 0, 0};
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &set));
    memcpy(control, payload, sizeof(payload));
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_DATA, &set));
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_ACK, &set));
    assert(last.RumbleEmulationLeft == 99 && last.RumbleEmulationRight == 77);
    const unsigned before = writes;
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &set));
    memcpy(control, payload, sizeof(payload));
    usb_reconfiguring = true;
    assert(!driver->control_xfer_cb(0, CONTROL_STAGE_ACK, &set));
    output({0, 8, 0, 77, 77, 0, 0, 0});
    assert(writes == before && !out.busy);
    usb_reconfiguring = false;
    assert(!driver->control_xfer_cb(0, CONTROL_STAGE_ACK, &set));
    mount();
    xinput = false;
    output({1, 3, 7});
    assert(!driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &set));
    assert(writes == before && !out.busy);
}

static void endpoint_and_effect_recovery() {
    mount(3, true);
    out.reject = false;
    xinput_task();
    assert(out.busy && out.arms == 1);
    tusb_control_request_t halt{{0, 2, 0}, TUSB_REQ_SET_FEATURE, 0, EP_OUT, 0};
    out.busy = false; // real HALT aborts the DCD transfer without completion
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &halt));
    xinput_task();
    assert(!out.busy);
    halt.bRequest = TUSB_REQ_CLEAR_FEATURE;
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &halt));
    assert(out.busy && out.arms == 2);
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &halt));
    assert(out.arms == 2); // toggle reset, no second transfer

    sample(0x20);
    in.busy = false;
    halt.wIndex = EP_IN;
    halt.bRequest = TUSB_REQ_SET_FEATURE;
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &halt));
    sample(0x40);
    sample();
    assert(!in.busy);
    halt.bRequest = TUSB_REQ_CLEAR_FEATURE;
    assert(driver->control_xfer_cb(0, CONTROL_STAGE_SETUP, &halt));
    xinput_task();
    assert(in.busy && word(in.buffer) == 0);
    complete_in();
    assert(!in.busy);

    out.reject = true;
    output({0, 8, 0, 250, 128, 0, 0, 0});
    assert(!out.busy && last.RumbleEmulationLeft == 250 && last.RumbleEmulationRight == 128);
    out.reject = false;
    xinput_task();
    assert(out.busy);
    fifo_full = true;
    const unsigned before = writes;
    output({0, 8, 0, 50, 30, 0, 0, 0});
    output({1, 3, 7});
    output({0, 8, 0, 0, 0, 0, 0, 0});
    const unsigned previous_attempts = attempts;
    fifo_full = false;
    xinput_task();
    assert(writes == before && attempts == previous_attempts);
    now += 1000;
    xinput_task();
    assert(writes == before + 1 && last.UseRumbleNotHaptics);
    assert(!last.RumbleEmulationLeft && !last.RumbleEmulationRight);
    assert(last.AllowPlayerIndicators && !last.PlayerLight1 && last.PlayerLight2 &&
           !last.PlayerLight3 && last.PlayerLight4 && !last.PlayerLight5);
    fifo_full = true;
    output({0, 8, 0, 12, 34, 0, 0, 0});
    fifo_full = false;
    xinput_reset_input();
    xinput_clear_controller_effects();
    now += 1000;
    xinput_task();
    assert(writes == before + 2 && last.AllowLeftTriggerFFB && last.AllowRightTriggerFFB);
    assert(!last.RumbleEmulationLeft && !last.RumbleEmulationRight);
    assert(last.AllowPlayerIndicators && !last.PlayerLight2 && !last.PlayerLight4);
}

int main() {
    uint8_t count = 0;
    driver = usbd_app_driver_get_cb(&count);
    assert(count == 1 && driver && !driver->xfer_isr);
    driver->init();
    xinput_init();
    descriptors_and_mapping();
    realtime_input();
    fixed_input();
    control_reports();
    endpoint_and_effect_recovery();
    assert(driver->deinit());
}
