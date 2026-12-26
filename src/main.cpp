//
// Created by awalol on 2026/3/4.
//

#include <cstdio>
#include "bsp/board_api.h"
#include "bt.h"
#include "button_functions.h"
#include "usb_mode.h"
#include "xinput.h"
#include "utils.h"
#include "resample.h"
#include "audio.h"
#include "btstack_util.h"
#include "button_remap.h"
#if ENABLE_DEBUG
#include "debug.h"
#endif
#include "wake.h"
#include "usb.h"
#include "usb_descriptors.h"
#include "usb_in_pacer.h"
#include "tusb.h"
#include "button_shortcut.h"
#include "touchpad_mouse.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#if ENABLE_SERIAL
#include "pico/stdio_usb.h"
#endif
#include "config.h"
#include "lightbar.h"
#include "player_lights.h"
#include "cmd.h"
#include "status_gpio.h"
#include "pico/time.h"
#if ENABLE_BATT_LED
#include "battery_led.h"
#endif

uint8_t reportSeqCounter = 0;
uint8_t packetCounter = 0;
bool spk_active = false;

USBGetStateData interrupt_in_data{
    .LeftStickX = 128,
    .LeftStickY = 128,
    .RightStickX = 128,
    .RightStickY = 128,
    .DPad = None,
    .Touch = {.Finger = {{.NotTouching = 1}, {.NotTouching = 1}}},
};

// Fresh Bluetooth input not yet armed on the gamepad IN endpoint.
bool report_dirty = false;
static PlayerLights player_lights;

// Real-time (mode 3) arms fresh input the moment it arrives. The fixed rates
// arm just before the predicted host poll with the newest state, re-sending
// the last one if nothing new arrived so the report rate stays constant.
static UsbInPacer native_in_pacer;

void native_input_reset() {
    report_dirty = false;
    player_lights = {};
    native_in_pacer.reset();
}

static void __not_in_flash_func(native_input_service)() {
    if (usb_xinput_mode() || usb_keyboard_only || usb_reconfiguring || !tud_ready()) {
        native_in_pacer.reset();
        return;
    }
    if (!tud_hid_ready()) return;

    const bool real_time = active_polling_mode() == 3;
    native_in_pacer.configure(real_time ? UsbInPacer::Policy::Immediate
                                        : UsbInPacer::Policy::JustInTime,
                              polling_interval() * 1000u, !real_time);
    const uint64_t now = time_us_64();
    if (!native_in_pacer.want_arm(now, report_dirty)) return;

    USBGetStateData report = interrupt_in_data;
    touchpad_mouse_filter_report(report);
    button_remap_apply(report, to_ms_since_boot(get_absolute_time()));
    if (!tud_hid_report(0x01, &report, sizeof(report))) {
        // report_dirty stays set; retried on the next service call.
        printf("[USBHID] tud_hid_report error\n");
        return;
    }
    report_dirty = false;
    native_in_pacer.on_armed(now);
}

// TinyUSB calls this from tud_task() after the host took an IN report; the
// endpoint is already idle again. Input that arrived meanwhile goes out now,
// and the completion time anchors the host poll phase.
void __not_in_flash_func(tud_hid_report_complete_cb)(uint8_t instance, uint8_t const *report,
                                                     uint16_t len) {
    (void) report;
    (void) len;
    // The gamepad is instance 0 of the full composite device; keyboard-only
    // mode reuses instance 0 for the wake keyboard.
    if (usb_xinput_mode() || usb_keyboard_only || usb_reconfiguring || instance != 0) return;
    native_in_pacer.on_complete(time_us_64());
    native_input_service();
}

#if ENABLE_VERBOSE
static void log_input_pacer_stats() {
    static uint64_t next_log_us = 0;
    const uint64_t now = time_us_64();
    if (now < next_log_us) return;
    next_log_us = now + 5000000;
    const UsbInPacer::Stats s = usb_xinput_mode() ? xinput_pacer_stats()
                                                  : native_in_pacer.stats();
    printf("[USBHID] pacer arms=%lu scheduled=%lu misses=%lu margin=%luus\n",
           (unsigned long) s.arms, (unsigned long) s.scheduled,
           (unsigned long) s.misses, (unsigned long) s.margin_us);
}
#endif

// Once per main-loop pass: drives the just-in-time deadlines and retries.
void __not_in_flash_func(interrupt_loop)() {
#if ENABLE_VERBOSE
    log_input_pacer_stats();
#endif
    if (usb_xinput_mode()) {
        if (!usb_keyboard_only && !usb_reconfiguring) xinput_task();
        return;
    }
    native_input_service();
}

void __not_in_flash_func(on_bt_data)(CHANNEL_TYPE channel, uint8_t *data, uint16_t len) {
    // printf("[Main] BT data callback: channel=%u len=%u\n", channel, len);
    if (channel == INTERRUPT && len > 2 && data[1] == 0x31) {
        // Mic audio: controller signals mic payload via bit1 of data[2];
        // the opus-encoded mic frame starts at data+4.
        if ((data[2] >> 1) & 1) {
            if (len >= 4) {
                mic_add_queue(data + 4, len - 4);
            }
            return;
        }
        // Everything below reads up to data + 3 + sizeof(interrupt_in_data);
        // a shorter frame would read stale bytes past its end (e.g. a false
        // dock bit in data[56]).
        if (len < 3 + sizeof(interrupt_in_data)) {
            return;
        }
        // Prioritize the gamepad endpoint over mute-light writes, dock checks
        // and battery bookkeeping. Keep processing those for the next mode.
        const bool xinput = usb_xinput_mode();
        if (xinput) xinput_on_dualsense_report(data + 3, len - 3);
        if ((data[56] & 1) != interrupt_in_data.PluggedHeadphones) {
            set_headset(data[56] & 1);
        }
        // Keep MuteLight in sync with the controller's current mute state,
        // primarily for handling USB Audio mute commands.
        if (((data[56] >> 2) & 1) != interrupt_in_data.MicMuted) {
            const SetStateData state{
                .AllowMuteLight = 1,
                .MuteLightMode = ((data[56] >> 2) & 1) ? MuteLight::On : MuteLight::Off,
            };
            update_state(state);
        }
        /*if (((data[12] >> 2) & 1) != ((interrupt_in_data[9] >> 2) & 1)) {
            // 如果开启了扬声器静音，这时候再按下麦克风静音，会导致扬声器静音接触。实测有线连接 DS5 也会有这个 bug
            // 有 bug，会导致游戏设置与固件设置冲突。但是实测有线连接在游戏外也不支持开关静音，先不做了。
            const SetStateData state{
                .AllowAudioMute = 1,
                .MicMute = !((interrupt_in_data[56] >> 2) & 1),
            };
            update_state(state);
        }*/

        // Dock: USB power without USB data (a host cable sets both); require
        // sustained dock contact for 2 seconds before triggering sleep / disconnect.
        // This prevents accidental triggers if the controller is momentarily placed
        // or adjusted in the cradle.
        static bool dock_latched = false;
        static uint64_t dock_start_us = 0;
        const bool docked = (data[56] >> 6) & 1;
        const uint64_t now_us = time_us_64();
        if (!docked) {
            dock_latched = false;
            dock_start_us = 0;
        } else if (get_config().sleep_on_dock || get_config().disconnect_on_dock) {
            if (dock_start_us == 0) {
                dock_start_us = now_us;
            } else if (!dock_latched && (now_us - dock_start_us >= 2000000)) { // 2s continuous dock delay
                dock_latched = true;
                printf("[BT] Dock confirmed (status1=0x%02X)\n", data[56]);
                // System Control uses the native HID interfaces, absent in XInput mode.
                if (get_config().sleep_on_dock && !xinput) {
                    printf("[Dock] Triggering host sleep\n");
                    trigger_host_sleep();
                }
                if (get_config().disconnect_on_dock) {
                    printf("[Dock] Disconnecting BT\n");
                    bt_disconnect();
                }
            }
        }

        // Only the native USB identity advertises remote wake. Its edge
        // detector must observe every sample, even while USB is suspended.
        if (!xinput) wake_on_bt_input(data + 3, len - 3);
        memcpy(&interrupt_in_data, data + 3, sizeof(interrupt_in_data));
#if ENABLE_BATT_LED
        if (bt_is_connected()) battery_led_note_report();
#endif
        if (xinput) return;
        if (!bt_is_connected()) {
            player_lights = {};
            button_remap_reset();
        } else if (!usb_keyboard_only && !usb_reconfiguring) {
            player_lights.update(interrupt_in_data, get_config().player_light_battery, update_state);
            button_shortcut_tick(interrupt_in_data);
            touchpad_mouse_tick(interrupt_in_data);
        }
        report_dirty = true;
        // Arm right away if the pacer allows it, instead of waiting for the
        // rest of this main-loop pass (audio etc.) to reach interrupt_loop().
        native_input_service();
    }
}

// Invoked when received GET_REPORT control request
// Application must fill buffer report's content and return its length.
// Return zero will cause the stack to STALL request
uint16_t tud_hid_get_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t reqlen) {
#ifdef ENABLE_WAKE_HID
    if (itf == usb_keyboard_instance()) {
        if (reqlen >= 8) {
            memset(buffer, 0, 8);
            return 8;
        }
        return 0;
    }
    if (usb_keyboard_only) return 0;
#endif
    (void) itf;
    (void) report_id;
    (void) report_type;
    (void) buffer;
    (void) reqlen;

    if (is_pico_cmd(report_id)) {
        return pico_cmd_get(report_id, buffer, reqlen);
    }

    // Reports that must mirror the controller's live state: the DSE profile
    // slots (0x70-0x7B) and the test-command result (0x81). Hold the USB
    // control transfer while the BT GET is in flight; get_feature_data_live()
    // pumps the BT stack (not tud_task()) until the 0xA3 reply arrives or the
    // timeout expires, then falls back to the last cached body.
    if (report_id == 0x81 || (report_id >= 0x70 && report_id <= 0x7B)) {
        std::vector<uint8_t> live = get_feature_data_live(report_id, 250);
        if (live.empty()) return 0;
        const uint16_t n = live.size() < reqlen ? (uint16_t) live.size() : reqlen;
        memcpy(buffer, live.data(), n);
        return n;
    }

    std::vector<uint8_t> feature_data = get_feature_data(report_id, reqlen);
    if (feature_data.empty()) return 0;
    const uint16_t n = feature_data.size() < reqlen ? (uint16_t) feature_data.size() : reqlen;
    memcpy(buffer, feature_data.data(), n);
    return n;
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
    if (usb_xinput_mode() || usb_keyboard_only || usb_reconfiguring) return false;
    (void) rhport;
    uint8_t const itf = tu_u16_low(p_request->wIndex); // wInterface
    uint8_t const alt = tu_u16_low(p_request->wValue); // bAlternateSetting

    if (itf == 1) {
        printf("[AUDIO] Set interface Speaker to alternate setting %d\n", alt);
        spk_active = alt;
    }
    if (itf == 2) { // ITF_NUM_AUDIO_STREAMING_IN (microphone)
        printf("[AUDIO] Set interface Microphone to alternate setting %d\n", alt);
        set_mic_active(alt);
    }

    return true;
}

// Output report 0x02 (SetStateData, without the report id) from the host,
// sent to the controller as BT output report 0x31.
static void forward_output_report(uint8_t const *data, uint16_t len) {
    // An output report with no body has nothing to forward.
    if (len == 0) {
        return;
    }
    uint8_t outputData[78]{};
    outputData[0] = 0x31;
    outputData[1] = reportSeqCounter << 4;
    reportSeqCounter = (reportSeqCounter + 1) & 0x0F;
    outputData[2] = 0x10;
    SetStateData state{};
    // A short report fills only what it carries; the rest stays zero
    // instead of being read from past the end of the transfer.
    const uint16_t n = len < sizeof(SetStateData) ? len : (uint16_t) sizeof(SetStateData);
    memcpy(&state, data, n);

    const auto &config = get_config();
    filter_host_lightbar(state, config.lightbar);
    player_lights.filter_host(state, config.player_light_battery);
    if (config.trigger_reduce > 0) {
        state.AllowMotorPowerLevel = 1;
        state.TriggerMotorPowerReduction = config.trigger_reduce;
    }
    if (config.speaker_gain > 0) {
        state.AllowAudioControl2 = 1;
        state.SpeakerCompPreGain = config.speaker_gain;
    }
    if (config.mic_select != 0) {
        state.AllowAudioControl = 1;
        state.MicSelect = config.mic_select;
        state.NoiseCancelEnable = 1;
    }
    // Linux hid-playstation sends AudioControl 0 / 0x30 on every headset
    // plug/unplug; with NoiseCancelEnable cleared the speaker is attenuated
    // (#263), so keep it set here too.
    if (state.AllowAudioControl) {
        state.NoiseCancelEnable = 1;
    }
    if (config.lock_volume == 1) {
        state.AllowHeadphoneVolume = 0;
        state.AllowMicVolume = 0;
        state.AllowSpeakerVolume = 0;
        state.AllowAudioMute = 0;
        state.AllowMuteLight = 0;
    }

    memcpy(outputData + 3, &state, sizeof(SetStateData));
    bt_write(outputData, sizeof(outputData));
#if ENABLE_VERBOSE
    printf_hexdump(outputData,sizeof(outputData));
#endif
}

// Invoked when received SET_REPORT control request or
// received data on OUT endpoint ( Report ID = 0, Type = 0 )
void tud_hid_set_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t bufsize) {
    // A completed OUT can still be queued when BOOTSEL drops the USB pull-up.
    if (usb_xinput_mode() || usb_keyboard_only || usb_reconfiguring || !tud_ready()) return;
#ifdef ENABLE_WAKE_HID
    if (itf == usb_keyboard_instance()) {
        // Drop keyboard SET_REPORT (host LED state).
        return;
    }
#endif
    (void) itf;
    (void) report_id;
    (void) report_type;
    (void) buffer;
    (void) bufsize;

    if (is_pico_cmd(report_id)) {
        // TinyUSB owns this buffer. USB printf() may re-enter tud_task() and reuse it,
        // so copy the entire command before printing or processing it.
        uint8_t buf_copy[CFG_TUD_HID_EP_BUFSIZE];
        memcpy(buf_copy, buffer, bufsize);

#if ENABLE_VERBOSE
        printf("[HID] Receive 0x%02X setting config, funcid:0x%02X\n", report_id, buf_copy[0]);
#endif

        pico_cmd_set(report_id, buf_copy, bufsize);
        return;
    }

    // Feature reports written by the host must reach the controller: 0x80 is
    // the test command / DSE unlock, 0x60-0x62 are profile blocks.
    // set_feature_data() adds the 0x53 BT wrapper and recomputes the CRC that
    // the USB path leaves as zero (USB does not validate it, BT does).
    if (report_type == HID_REPORT_TYPE_FEATURE &&
        (report_id == 0x80 || (report_id >= 0x60 && report_id <= 0x62))) {
        // TinyUSB owns this buffer and the BT pump can re-enter USB printf,
        // so copy it before touching anything else.
        uint8_t buf_copy[CFG_TUD_HID_EP_BUFSIZE];
        const uint16_t n = bufsize < sizeof(buf_copy) ? bufsize : (uint16_t) sizeof(buf_copy);
        memcpy(buf_copy, buffer, n);
        set_feature_data(report_id, buf_copy, n);
        return;
    }

    // Output report 0x02 arrives on the interrupt OUT endpoint (report_id 0,
    // the id in buffer[0]) or, e.g. from HidD_SetOutputReport, as SET_REPORT
    // on the control pipe (report_id 2, TinyUSB has stripped the id).
    if (report_id == 0 && bufsize > 0 && buffer[0] == 0x02) {
        forward_output_report(buffer + 1, bufsize - 1);
    } else if (report_type == HID_REPORT_TYPE_OUTPUT && report_id == 0x02) {
        forward_output_report(buffer, bufsize);
    }
}

int main() {
#if SYS_CLOCK_KHZ != 150000
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(1000);
    set_sys_clock_khz(SYS_CLOCK_KHZ, true);
#else
    vreg_set_voltage(VREG_VOLTAGE_DEFAULT); // the VREG keeps 1.20 V from older firmware until a power cycle
#endif

    board_init();
    config_load();
#if !ENABLE_SERIAL
    usb_keyboard_only = get_config().enable_wake;
#endif
    tusb_rhport_init_t dev_init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL
    };
    tusb_init(BOARD_TUD_RHPORT, &dev_init);
#if !ENABLE_SERIAL
    if (!usb_keyboard_only) {
        sleep_ms(150);
        tud_disconnect();
    }
#endif
    board_init_after_tusb();
#if ENABLE_SERIAL
    stdio_usb_init();
    while (!stdio_usb_connected()) {
        tud_task();
    }
    sleep_ms(150);
#endif

    if (cyw43_arch_init()) {
        // Returning here hangs the board (the watchdog isn't armed yet) until
        // it is unplugged; reboot instead so the next boot retries.
        printf("Failed to initialize CYW43, rebooting\n");
        sleep_ms(500);
        watchdog_reboot(0, 0, 0);
        while (true) {
            tight_loop_contents();
        }
    }
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, false);

#ifdef CYW43_WL_GPIO_SMPS_PIN
    cyw43_arch_gpio_put(CYW43_WL_GPIO_SMPS_PIN, true);
#endif

#if ENABLE_BATT_LED
    battery_led_init();
#endif

#if !ENABLE_SERIAL
    if (watchdog_caused_reboot()) {
        printf("Rebooted by Watchdog!\n");
        // 当崩溃重启以后，闪三下灯
        for (int i = 0; i < 6; i++) {
            if (i % 2 == 0) {
                cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, true);
            } else {
                cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, false);
            }
            sleep_ms(500);
        }
    } else {
        printf("Clean boot\n");
    }
#endif

    xinput_init();
    wake_init();

    gpio_on_disconnect();

    bt_init();
    bt_register_data_callback(on_bt_data);

    audio_init();

#if !ENABLE_SERIAL
    watchdog_enable(1000, true);
#endif

    while (1) {
#if !ENABLE_SERIAL
        watchdog_update();
#endif
        cyw43_arch_poll();
        tud_task();
        wake_task();
        if (!usb_xinput_mode()) {
            button_shortcut_task();
            touchpad_mouse_task();
        }
        audio_loop();
#if ENABLE_DEBUG
        debug_log_core1_stack_usage();
#endif
        interrupt_loop();
#if ENABLE_BATT_LED
        battery_led_tick();
#endif
        button_check();
        bt_inquiring_led();
        button_feedback_tick();
    }
}
