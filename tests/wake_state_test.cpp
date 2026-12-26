#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "platform.h"
#include "usb_mode.h"
#include "wake.h"

extern "C" void tud_suspend_cb(bool remote_wakeup_en);
extern "C" void tud_resume_cb();
extern "C" void tud_mount_cb();

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition); \
        std::exit(1); \
    } \
} while (false)

void usb_reconnect(bool keyboard_only) {
    wake_note_usb_reconnect();
    usb_keyboard_only = keyboard_only;
    usb_sleep_mode = false;
    usb_reconfiguring = true;
    usb_gamepad_prepare_enumeration(keyboard_only);
    reconnects.push_back(keyboard_only);
}

static void tick(uint64_t elapsed = 0) {
    now += elapsed;
    wake_task();
}

static void resume() {
    suspended = false;
    tud_resume_cb();
}

static void connect_controller() {
    bt_connected = true;
    wake_on_bt_connect();
}

static void controller_initialized() {
    if (!wake_defer_usb_reconnect()) usb_reconnect(false);
}

static void suspend_and_press_ps() {
    suspended = true;
    tud_suspend_cb(true);
    connect_controller();
    controller_initialized();
    tick();
    CHECK(reconnects.empty());
    resume();
}

static void ps_wake() {
    suspend_and_press_ps();
    tick(150000);
    tick(80000);
    tick(200000);
    tick(80000);
    tick(200000);
    CHECK((keys == std::vector<uint8_t>{0x68, 0, 0x68, 0}));
    CHECK(reconnects.empty());
    tick(1290000);
    CHECK((reconnects == std::vector<bool>{false}));
    tud_mount_cb();
    tick(4000000);
    CHECK(reconnects.size() == 1);
}

static void wake_report_rejected() {
    accept_reports = false;
    suspend_and_press_ps();
    tick(150000);
    tick(1850000);
    CHECK((reconnects == std::vector<bool>{false}));
}

static void ghost_controller() {
    // The full controller was enumerated when Windows entered standby. Bluetooth
    // disconnected during standby, while the dongle retained USB power.
    usb_keyboard_only = false;
    suspended = true;
    tud_suspend_cb(true);
    wake_on_bt_disconnect();
    tick();
    CHECK(reconnects.empty());
    resume();
    CHECK(reconnects.empty());
    tick(1999999);
    CHECK(reconnects.empty());
    tick(1);
    CHECK((reconnects == std::vector<bool>{true}));
    // The host misses the detach and resumes its old USB configuration.
    resume();
    CHECK(usb_reconfiguring);
    tick(2000000);
    CHECK((reconnects == std::vector<bool>{true, true}));
    tud_mount_cb();
    tick(4000000);
    CHECK(reconnects.size() == 2);
}

static void retry_wake_keyboard() {
    usb_keyboard_only = false;
    resume();
    tick(2000000);
    CHECK((reconnects == std::vector<bool>{true}));
    tick(2000000);
    CHECK((reconnects == std::vector<bool>{true, true}));
}

static void retry_full_controller() {
    connect_controller();
    controller_initialized();
    tick();
    CHECK((reconnects == std::vector<bool>{false}));
    resume();
    CHECK(usb_reconfiguring);
    tick(2000000);
    tick(2000000);
    tick(2000000);
    CHECK((reconnects == std::vector<bool>{false, false, false}));
}

static void wait_for_controller_type() {
    connect_controller();
    tick();
    CHECK(reconnects.empty());
    controller_initialized();
    tick();
    CHECK((reconnects == std::vector<bool>{false}));
}

static void missing_controller_type() {
    connect_controller();
    tick(1999999);
    CHECK(reconnects.empty());
    tick(1);
    CHECK((reconnects == std::vector<bool>{false}));
}

static void suspend_before_connect(bool enable_wake) {
    config.enable_wake = enable_wake;
    suspended = true;
    tud_suspend_cb(true);
    connect_controller();
    tick(4000000);
    CHECK(bt_connected);
}

static void connected_suspend(bool enable_wake) {
    config.enable_wake = enable_wake;
    tick(10000000);
    connect_controller();
    suspended = true;
    tud_suspend_cb(true);
    tick(6999999);
    CHECK(bt_connected);
    tick(1);
    CHECK(!bt_connected);
}

static void dock_sleep_mode() {
    usb_sleep_mode = true;
    dock_sleep = true;
    tud_mount_cb();
    tick(2000000);
    CHECK(reconnects.empty());
    dock_sleep = false;
    tick();
    CHECK((reconnects == std::vector<bool>{true}));
    CHECK(!usb_sleep_mode);
}

static void wake_disabled() {
    config.enable_wake = false;
    usb_keyboard_only = false;
    resume();
    CHECK(disconnects == 1);
    CHECK(reconnects.empty());
    connect_controller();
    controller_initialized();
    CHECK((reconnects == std::vector<bool>{false}));
}

static void xinput_preselect() {
    suspended = true;
    tud_suspend_cb(true);
    CHECK(usb_gamepad_toggle_mode());
    tick(3000000);
    CHECK(usb_xinput_selected() && !usb_xinput_mode() && usb_keyboard_only);
    CHECK(disconnects == 0 && reconnects.empty());
    // Wake is still supported by the keyboard. Let F15 finish on that
    // interface, then expose the preselected XUSB device exactly once.
    connect_controller();
    controller_initialized();
    CHECK(wake_requests == 1);
    resume();
    tick(150000);
    tick(80000);
    tick(200000);
    tick(80000);
    tick(200000);
    CHECK((keys == std::vector<uint8_t>{0x68, 0, 0x68, 0}));
    CHECK(reconnects.empty());
    tick(1290000);
    CHECK(usb_xinput_mode() && !usb_keyboard_only);
    tud_mount_cb();
    tick(3000000);
    CHECK((reconnects == std::vector<bool>{false}));
}

static void xinput_standby() {
    CHECK(usb_gamepad_toggle_mode());
    connect_controller();
    controller_initialized();
    tick();
    tud_mount_cb();
    CHECK(usb_xinput_mode());
    suspended = true;
    tud_suspend_cb(false);
    tick(7000000);
    CHECK(!bt_connected);
    usb_gamepad_on_controller_disconnect();
    wake_on_bt_disconnect();
    CHECK(!usb_xinput_selected() && usb_xinput_mode());
    connect_controller();
    controller_initialized();
    const uint8_t ps[10] = {0, 0, 0, 0, 0, 0, 0, 8, 0, 1};
    wake_on_bt_input(ps, sizeof(ps));
    tick(3000000);
    CHECK(wake_requests == 0 && forced_wakes == 0 && keys.empty());
    CHECK(reconnects.size() == 1 && usb_xinput_mode());
    resume();
    tick(2000000);
    CHECK(!usb_xinput_mode() && !usb_keyboard_only && keys.empty());
    CHECK((reconnects == std::vector<bool>{false, false}));
}

static void xinput_rapid_reconnect(bool reselect) {
    CHECK(usb_gamepad_toggle_mode());
    connect_controller();
    controller_initialized();
    tick();
    tud_mount_cb();
    CHECK(usb_xinput_mode() && !usb_reconfiguring);

    bt_connected = false;
    usb_gamepad_on_controller_disconnect();
    wake_on_bt_disconnect();
    tick(100000);
    // The old endpoint can still deliver the neutral state before detach.
    CHECK(usb_xinput_mode() && !usb_xinput_selected() && !usb_reconfiguring);
    CHECK(reconnects.size() == 1);
    if (reselect) CHECK(usb_gamepad_toggle_mode());
    connect_controller();
    CHECK(usb_reconfiguring);
    controller_initialized();
    tick(1899999);
    CHECK(usb_xinput_mode() && usb_xinput_selected() == reselect && usb_reconfiguring);
    CHECK(reconnects.size() == 1);
    tick(1);
    CHECK((reconnects == std::vector<bool>{false, false}));
    CHECK(usb_xinput_mode() == reselect && usb_reconfiguring);
    tud_mount_cb();
    tick(3000000);
    CHECK(!usb_reconfiguring && !usb_keyboard_only && reconnects.size() == 2);
}

static void xinput_reconnect_wake_off(bool standby, bool missing_type) {
    config.enable_wake = false;
    usb_keyboard_only = false;
    CHECK(usb_gamepad_toggle_mode());
    connect_controller();
    controller_initialized();
    tud_mount_cb();
    CHECK(usb_xinput_mode());
    if (standby) {
        suspended = true;
        tud_suspend_cb(false);
    }
    bt_connected = false;
    usb_gamepad_on_controller_disconnect();
    wake_on_bt_disconnect();
    if (!standby) {
        // The pull-up was removed while awake. A suspend from this detach
        // cannot be used to defer reconnection because no resume will arrive.
        tud_disconnect();
        suspended = true;
        tud_suspend_cb(false);
    }
    connect_controller();
    CHECK(usb_reconfiguring && usb_xinput_mode() && !usb_xinput_selected());
    if (!missing_type) controller_initialized();
    if (standby) {
        tick(3000000);
        CHECK(reconnects.size() == 1 && usb_reconfiguring);
        resume();
        tick();
    } else if (missing_type) {
        tick(1999999);
        CHECK(reconnects.size() == 1);
        tick(1);
    }
    CHECK((reconnects == std::vector<bool>{false, false}));
    CHECK(usb_reconfiguring && !usb_xinput_mode());
    suspended = false;
    tud_mount_cb();
    tick(3000000);
    CHECK(!usb_reconfiguring && reconnects.size() == 2);
}

static void xinput_deferred(bool enable_wake) {
    config.enable_wake = enable_wake;
    connect_controller();
    controller_initialized();
    tick();
    tud_mount_cb();
    suspended = true;
    tud_suspend_cb(enable_wake);
    CHECK(usb_gamepad_toggle_mode());
    tick(1000000);
    CHECK(usb_xinput_selected() && !usb_xinput_mode());
    CHECK(reconnects.size() == 1);
    resume();
    tick(2000000);
    CHECK(usb_xinput_mode() && reconnects.size() == 2);
}

static void xinput_dock_cancel() {
    connect_controller();
    controller_initialized();
    usb_sleep_mode = dock_sleep = true;
    CHECK(usb_gamepad_toggle_mode());
    CHECK(!dock_sleep && !usb_sleep_mode && usb_xinput_mode());
    tud_mount_cb();
    bt_connected = false;
    usb_gamepad_on_controller_disconnect();
    wake_on_bt_disconnect();
    tick(2000000);
    CHECK((reconnects == std::vector<bool>{false, true}));
    CHECK(!usb_xinput_mode() && usb_keyboard_only);
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    wake_init();
    const std::string_view scenario = argv[1];
    if (scenario == "ps_wake") ps_wake();
    else if (scenario == "wake_report_rejected") wake_report_rejected();
    else if (scenario == "ghost_controller") ghost_controller();
    else if (scenario == "retry_wake_keyboard") retry_wake_keyboard();
    else if (scenario == "retry_full_controller") retry_full_controller();
    else if (scenario == "wait_for_controller_type") wait_for_controller_type();
    else if (scenario == "missing_controller_type") missing_controller_type();
    else if (scenario == "preconnect_suspend_wake_off") suspend_before_connect(false);
    else if (scenario == "preconnect_suspend_wake_on") suspend_before_connect(true);
    else if (scenario == "connected_suspend_wake_off") connected_suspend(false);
    else if (scenario == "connected_suspend_wake_on") connected_suspend(true);
    else if (scenario == "dock_sleep") dock_sleep_mode();
    else if (scenario == "wake_disabled") wake_disabled();
    else if (scenario == "xinput_preselect") xinput_preselect();
    else if (scenario == "xinput_standby") xinput_standby();
    else if (scenario == "xinput_rapid_reconnect") xinput_rapid_reconnect(false);
    else if (scenario == "xinput_reselected") xinput_rapid_reconnect(true);
    else if (scenario == "xinput_detached") xinput_reconnect_wake_off(false, false);
    else if (scenario == "xinput_no_type") xinput_reconnect_wake_off(false, true);
    else if (scenario == "xinput_suspended_wake_off") xinput_reconnect_wake_off(true, false);
    else if (scenario == "xinput_deferred_wake_off") xinput_deferred(false);
    else if (scenario == "xinput_deferred_wake_on") xinput_deferred(true);
    else if (scenario == "xinput_dock_cancel") xinput_dock_cancel();
    else CHECK(false);
}
