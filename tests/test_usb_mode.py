"""Host regression: python tests/test_usb_mode.py (requires g++, or MSVC cl in a VS dev shell)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

PLATFORM = '''#pragma once
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "usb.h"
inline bool connected = false, attached = false;
inline unsigned connects = 0, disconnects = 0, resets = 0;
inline unsigned effects_cleared = 0, inputs_reset = 0;
inline bool spk_active = true, mic_active = true, pending_output = true, dock_sleep = false;
struct Config { bool enable_wake = false; unsigned lock_volume = 0; };
inline Config config;
inline Config& get_config() { return config; }
inline bool bt_is_connected() { return connected; }
inline void bt_discard_pending_output() {
    assert(!attached && usb_reconfiguring);
    pending_output = false;
}
inline void xinput_clear_controller_effects() {
    assert(!pending_output);
    ++effects_cleared;
}
inline void xinput_reset_input() { ++inputs_reset; }
inline void button_shortcut_reset() {}
inline void button_remap_reset() {}
inline void cancel_host_sleep() { dock_sleep = false; }
inline void native_input_reset() {}
inline void set_mic_active(bool active) { mic_active = active; }
inline void audio_reset_session() {
    assert(!spk_active && !mic_active && usb_reconfiguring);
    ++resets;
}
inline bool wake_defer_gamepad_switch() { return false; }
inline void wake_note_usb_reconnect() {}
inline bool tud_suspended() { return false; }
inline void tud_disconnect() { attached = false; ++disconnects; }
inline void tud_connect() { attached = true; ++connects; }
inline void sleep_ms(unsigned) {}
inline void watchdog_update() {}

// Minimal TinyUSB and controller types for the UAC callbacks in usb.cpp.
struct tusb_control_request_t { uint16_t wValue, wIndex, wLength; uint8_t bRequest; };
enum { AUDIO10_FU_CTRL_MUTE = 1, AUDIO10_FU_CTRL_VOLUME, AUDIO10_CS_REQ_SET_CUR,
       AUDIO10_CS_REQ_GET_CUR, AUDIO10_CS_REQ_GET_MIN, AUDIO10_CS_REQ_GET_MAX,
       AUDIO10_CS_REQ_GET_RES };
#define TU_U16_HIGH(x) ((x) >> 8)
#define TU_VERIFY(x) do { if (!(x)) return false; } while (false)
#define TU_LOG2(...) do { if (false) std::printf(__VA_ARGS__); } while (false)
#define TU_BREAKPOINT()
struct SetStateData {
    uint8_t AllowAudioMute, MicMute, SpeakerMute, HeadphoneMute;
    uint8_t AllowHeadphoneVolume, AllowSpeakerVolume, AllowMicVolume;
    uint8_t VolumeHeadphones, VolumeSpeaker, VolumeMic;
};
inline void update_state(const SetStateData&) {}
inline bool tud_audio_buffer_and_schedule_control_xfer(uint8_t, const tusb_control_request_t*,
                                                       const void*, unsigned) { return true; }
bool tud_audio_set_req_entity_cb(uint8_t, const tusb_control_request_t*, uint8_t*);
'''

TEST = '''#include <cassert>
#include "platform.h"
#include "usb_mode.h"
int main() {
#if ENABLE_SERIAL
    connected = attached = true;
    assert(!usb_gamepad_toggle_mode());
    assert(!usb_xinput_selected() && !usb_xinput_mode());
    usb_gamepad_on_controller_disconnect();
    assert(attached && disconnects == 0 && resets == 0);
    return 0;
#else
    // Preselection keeps the wake keyboard connected.
    config.enable_wake = true;
    usb_keyboard_only = attached = true;
    assert(usb_gamepad_toggle_mode());
    assert(usb_xinput_selected() && !usb_xinput_mode() && usb_keyboard_only && attached);
    assert(usb_gamepad_toggle_mode());
    assert(!usb_xinput_selected() && disconnects == 0);

    // The actual USB reconnect must gate callbacks before discarding output.
    connected = true;
    usb_sleep_mode = dock_sleep = true;
    assert(usb_gamepad_toggle_mode());
    assert(usb_xinput_mode() && !usb_keyboard_only && attached && usb_reconfiguring);
    assert(!dock_sleep && !usb_sleep_mode && resets == 1 && effects_cleared == 1);
    usb_reconfiguring = false;
    tusb_control_request_t set_mute{0x0100, 0x0200, 1, AUDIO10_CS_REQ_SET_CUR};
    uint8_t value = 1;
    assert(!tud_audio_set_req_entity_cb(0, &set_mute, &value));
    pending_output = true;
    assert(usb_gamepad_toggle_mode());
    assert(!usb_xinput_mode() && attached && connects == 2 && effects_cleared == 2);
    assert(!tud_audio_set_req_entity_cb(0, &set_mute, &value));
    usb_reconfiguring = false;
    assert(tud_audio_set_req_entity_cb(0, &set_mute, &value));

    // Losing the controller clears the selection, preserving the identity on
    // the bus until the upstream wake task switches to keyboard-only mode.
    assert(usb_gamepad_toggle_mode());
    connected = false;
    usb_reconfiguring = false;
    const unsigned resets_before = inputs_reset;
    usb_gamepad_on_controller_disconnect();
    assert(!usb_xinput_selected() && usb_xinput_mode() && !usb_reconfiguring);
    assert(inputs_reset == resets_before + 1 && connects == 3 && disconnects == 3);
    usb_reconnect(true);
    assert(!usb_xinput_mode() && usb_keyboard_only);

    // Without wake the preselection stays invisible until controller init.
    config.enable_wake = false;
    usb_keyboard_only = attached = false;
    assert(usb_gamepad_toggle_mode());
    assert(usb_xinput_selected() && !usb_xinput_mode() && !attached);
    connected = true;
    usb_reconnect(false);
    assert(usb_xinput_mode() && attached && !usb_keyboard_only);
    assert(resets == connects);
    return 0;
#endif
}
'''


def build_and_run(tmp: Path, sources, defines, name):
    exe = tmp / f'{name}.exe'
    if shutil.which('g++'):
        cmd = ['g++', '-std=c++20', '-Wall', '-I', str(tmp)]
        cmd += [f'-D{d}' for d in defines]
        cmd += [str(s) for s in sources] + ['-o', str(exe)]
    elif shutil.which('cl'):
        obj = tmp / f'{name}_obj'
        obj.mkdir()
        cmd = ['cl', '/nologo', '/std:c++20', '/EHsc', '/W3', f'/I{tmp}']
        cmd += [f'/D{d}' for d in defines]
        cmd += [str(s) for s in sources] + [f'/Fo{obj}\\', f'/Fe{exe}']
    else:
        raise unittest.SkipTest('no C++ compiler (g++ or cl) on PATH')
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], check=True)


class UsbModeTests(unittest.TestCase):
    def test_mode_transitions(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            for name in ('usb_mode.cpp', 'usb_mode.h', 'usb.cpp', 'usb.h'):
                shutil.copyfile(ROOT / 'src' / name, tmp / name)
            for name in ('bt.h', 'config.h', 'tusb.h', 'wake.h', 'xinput.h', 'button_shortcut.h',
                         'button_remap.h', 'audio.h', 'utils.h', 'bsp/board_api.h',
                         'pico/time.h', 'hardware/watchdog.h'):
                (tmp / name).parent.mkdir(exist_ok=True)
                (tmp / name).write_text('#include "platform.h"\n')
            (tmp / 'platform.h').write_text(PLATFORM)
            (tmp / 'test.cpp').write_text(TEST)
            sources = [tmp / 'usb_mode.cpp', tmp / 'usb.cpp', tmp / 'test.cpp']
            build_and_run(tmp, sources, ['ENABLE_WAKE_HID'], 'native')
            build_and_run(tmp, sources, ['ENABLE_WAKE_HID', 'ENABLE_SERIAL=1'], 'serial')


if __name__ == '__main__':
    unittest.main()
